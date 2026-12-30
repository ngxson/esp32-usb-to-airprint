// Plain host name lookups (names.h): LLMNR (RFC 4795) and the NetBIOS name
// service (RFC 1002, name query only).
#include "names.h"

#include <ctype.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>

#ifdef ESP_PLATFORM
#include "esp_log.h"
#define LOGI(...) ESP_LOGI("names", __VA_ARGS__)
#define LOGW(...) ESP_LOGW("names", __VA_ARGS__)
#else
#define LOGI(fmt, ...) fprintf(stderr, "I names: " fmt "\n", ##__VA_ARGS__)
#define LOGW(fmt, ...) fprintf(stderr, "W names: " fmt "\n", ##__VA_ARGS__)
#endif

#define NBNS_PORT 137
#define LLMNR_PORT 5355
#define LLMNR_GROUP "224.0.0.252"
#define STACK 4096
#define NBNS_TTL 300        // s
#define LLMNR_TTL 30

static const char *(*s_get_host)(void *ctx);
static bool (*s_get_ip)(void *ctx, uint8_t ip[4]);
static void *s_ctx;
static int s_nbns = -1, s_llmnr = -1;
static bool s_joined;

// our address as the asker reaches it: the source a socket to it would use
static bool local_addr(const struct sockaddr_in *peer, uint8_t ip[4])
{
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s < 0)
        return false;
    struct sockaddr_in me;
    socklen_t len = sizeof(me);
    bool ok = connect(s, (const struct sockaddr *)peer, sizeof(*peer)) == 0 &&
              getsockname(s, (struct sockaddr *)&me, &len) == 0 && me.sin_addr.s_addr != 0;
    close(s);
    if (ok)
        memcpy(ip, &me.sin_addr.s_addr, 4);
    return ok;
}

// NetBIOS name query: 12 bytes of header, 0x20, the 16-byte name as 32
// letters (a nibble each, + 'A'), 0, type NB (0x20), class IN.
static int nbns_answer(const uint8_t *q, int n, const char *host, const uint8_t ip[4], uint8_t *out)
{
    size_t hl = strlen(host);
    if (n < 50 || hl == 0 || hl > 15)
        return 0;
    if ((q[2] & 0xf8) != 0 || q[4] != 0 || q[5] != 1)   // a query, opcode 0, one question
        return 0;
    if (q[12] != 0x20 || q[45] != 0 || q[46] != 0 || q[47] != 0x20 || q[48] != 0 || q[49] != 1)
        return 0;
    char name[16];
    for (int i = 0; i < 16; i++) {
        unsigned hi = (unsigned)(q[13 + 2 * i] - 'A'), lo = (unsigned)(q[14 + 2 * i] - 'A');
        if (hi > 15 || lo > 15)
            return 0;
        name[i] = (char)(hi << 4 | lo);
    }
    // 15 characters padded with spaces, then the kind: workstation (0) or server (0x20)
    if (name[15] != 0 && name[15] != 0x20)
        return 0;
    for (size_t i = 0; i < 15; i++) {
        char want = i < hl ? (char)toupper((unsigned char)host[i]) : ' ';
        if ((char)toupper((unsigned char)name[i]) != want)
            return 0;
    }
    memset(out, 0, 12);
    out[0] = q[0];
    out[1] = q[1];
    out[2] = 0x85;      // response, authoritative, recursion desired
    out[7] = 1;         // one answer
    memcpy(out + 12, q + 12, 34);
    uint8_t rr[] = {0, 0x20, 0, 1, 0, 0, NBNS_TTL >> 8, NBNS_TTL & 0xff, 0, 6, 0, 0};   // NB, IN, ttl, 6 bytes, unique B node
    memcpy(out + 46, rr, sizeof(rr));
    memcpy(out + 58, ip, 4);
    return 62;
}

// LLMNR: a DNS message with one question of one label. A (and ANY) get our
// address; AAAA gets an answer without records (we are the name, without IPv6).
static int llmnr_answer(const uint8_t *q, int n, const char *host, const uint8_t ip[4], uint8_t *out)
{
    size_t hl = strlen(host);
    if (n < 12 + 1 + (int)hl + 1 + 4 || hl == 0 || hl > 63)
        return 0;
    if ((q[2] & 0xf8) != 0 || q[4] != 0 || q[5] != 1)   // a query, opcode 0, one question
        return 0;
    if (q[12] != hl || strncasecmp((const char *)q + 13, host, hl) != 0 || q[13 + hl] != 0)
        return 0;
    const uint8_t *t = q + 14 + hl;
    if (t[2] != 0 || t[3] != 1)     // class IN
        return 0;
    int type = t[0] << 8 | t[1];
    bool a = type == 1 || type == 255;
    if (!a && type != 28)
        return 0;
    int qlen = 14 + (int)hl + 4;
    memcpy(out, q, (size_t)qlen);
    out[2] = 0x80;      // response
    out[3] = 0;
    memset(out + 6, 0, 6);
    if (!a)
        return qlen;
    out[7] = 1;
    uint8_t rr[] = {0xc0, 12, 0, 1, 0, 1, 0, 0, 0, LLMNR_TTL, 0, 4};    // the question's name, A, IN, ttl, 4 bytes
    memcpy(out + qlen, rr, sizeof(rr));
    memcpy(out + qlen + 12, ip, 4);
    return qlen + 16;
}

static void serve(int fd, bool llmnr)
{
    uint8_t q[320], out[128 + 64];
    struct sockaddr_in peer;
    socklen_t plen = sizeof(peer);
    int n = (int)recvfrom(fd, q, sizeof(q), 0, (struct sockaddr *)&peer, &plen);
    const char *host = s_get_host(s_ctx);
    uint8_t ip[4];
    if (n <= 0 || !host || !host[0])
        return;
    // cheap checks first: most of what arrives here is for other names
    int len = llmnr ? llmnr_answer(q, n, host, (const uint8_t[4]){0}, out) : nbns_answer(q, n, host, (const uint8_t[4]){0}, out);
    if (!len || !(s_get_ip ? s_get_ip(s_ctx, ip) : local_addr(&peer, ip)))
        return;
    len = llmnr ? llmnr_answer(q, n, host, ip, out) : nbns_answer(q, n, host, ip, out);
    sendto(fd, out, (size_t)len, 0, (const struct sockaddr *)&peer, plen);
}

// The group is joined once the interface is there (on the board: after WiFi is up).
static void join(void)
{
    struct ip_mreq m = {0};
    m.imr_multiaddr.s_addr = inet_addr(LLMNR_GROUP);
    m.imr_interface.s_addr = htonl(INADDR_ANY);
    if (setsockopt(s_llmnr, IPPROTO_IP, IP_ADD_MEMBERSHIP, &m, sizeof(m)) == 0)
        s_joined = true;
}

static void *names_thread(void *arg)
{
    (void)arg;
    for (;;) {
        if (!s_joined && s_llmnr >= 0)
            join();
        fd_set r;
        FD_ZERO(&r);
        int max = -1;
        if (s_nbns >= 0) {
            FD_SET(s_nbns, &r);
            max = s_nbns;
        }
        if (s_llmnr >= 0) {
            FD_SET(s_llmnr, &r);
            if (s_llmnr > max)
                max = s_llmnr;
        }
        struct timeval tv = {.tv_sec = 5};
        if (select(max + 1, &r, NULL, NULL, &tv) <= 0)
            continue;
        if (s_nbns >= 0 && FD_ISSET(s_nbns, &r))
            serve(s_nbns, false);
        if (s_llmnr >= 0 && FD_ISSET(s_llmnr, &r))
            serve(s_llmnr, true);
    }
    return NULL;
}

static int open_udp(int port)
{
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s < 0)
        return -1;
    int on = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
    struct sockaddr_in a = {0};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    a.sin_port = htons((uint16_t)port);
    if (bind(s, (struct sockaddr *)&a, sizeof(a)) != 0) {
        close(s);
        return -1;
    }
    return s;
}

int names_start(const char *(*get_host)(void *ctx), bool (*get_ip)(void *ctx, uint8_t ip[4]), void *ctx,
                int nbns_port, int llmnr_port)
{
    s_get_host = get_host;
    s_get_ip = get_ip;
    s_ctx = ctx;
    s_nbns = open_udp(nbns_port ? nbns_port : NBNS_PORT);
    s_llmnr = open_udp(llmnr_port ? llmnr_port : LLMNR_PORT);
    if (s_nbns < 0 && s_llmnr < 0) {
        LOGW("no socket for LLMNR or NetBIOS");
        return -1;
    }
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, STACK);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    pthread_t th;
    int r = pthread_create(&th, &attr, names_thread, NULL);
    pthread_attr_destroy(&attr);
    if (r == 0)
        LOGI("answering LLMNR%s and NetBIOS%s lookups of the host name", s_llmnr < 0 ? " (off)" : "",
             s_nbns < 0 ? " (off)" : "");
    return r;
}
