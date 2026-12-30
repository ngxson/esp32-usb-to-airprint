// Settings changed from the web UI (settings.h): the device's name.
#include "settings.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "events.h"

static const settings_hooks_t *s_hooks;

void settings_init(const settings_hooks_t *hooks)
{
    s_hooks = hooks;
}

const char *settings_clean_name(const char *in, size_t len, char out[SETTINGS_NAME_MAX + 1])
{
    out[0] = 0;
    while (len && (*in == ' ' || *in == '\t' || *in == '\r' || *in == '\n')) {
        in++;
        len--;
    }
    while (len && (in[len - 1] == ' ' || in[len - 1] == '\t' || in[len - 1] == '\r' || in[len - 1] == '\n'))
        len--;
    if (!len)
        return "The name is empty";
    if (len > SETTINGS_NAME_MAX)
        return "The name is too long";
    const unsigned char *s = (const unsigned char *)in;
    for (size_t i = 0; i < len;) {
        unsigned char c = s[i];
        if (c < 0x20 || c == 0x7f)
            return "The name has a control character";
        // UTF-8: the lead byte's continuation bytes must follow, and the
        // character must be in its shortest form, no surrogate, up to U+10FFFF
        size_t k = c < 0x80 ? 0 : (c & 0xe0) == 0xc0 ? 1 : (c & 0xf0) == 0xe0 ? 2 : (c & 0xf8) == 0xf0 ? 3 : 4;
        if (k == 4 || i + k >= len + (k == 0))
            return "The name is not valid text";
        uint32_t cp = k == 0 ? c : k == 1 ? c & 0x1fu : k == 2 ? c & 0x0fu : c & 0x07u;
        for (size_t j = 1; j <= k; j++) {
            if ((s[i + j] & 0xc0) != 0x80)
                return "The name is not valid text";
            cp = (cp << 6) | (s[i + j] & 0x3fu);
        }
        static const uint32_t least[4] = {0, 0x80, 0x800, 0x10000};
        if (cp < least[k] || cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff))
            return "The name is not valid text";
        i += k + 1;
    }
    memcpy(out, in, len);
    out[len] = 0;
    return NULL;
}

bool settings_hostname(const char *name, char *out, size_t n)
{
    size_t len = 0, max = n < 64 ? n : 64;      // a DNS label: 63
    bool gap = false;
    for (; *name && len + 1 < max; name++) {
        unsigned char c = (unsigned char)*name;
        if (c >= 'A' && c <= 'Z')
            c = (unsigned char)(c + 32);
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) {
            if (gap && len && len + 2 < max)
                out[len++] = '-';
            gap = false;
            out[len++] = (char)c;
        } else {
            gap = true;
        }
    }
    if (n)
        out[len] = 0;
    return len > 0;
}

static const char *host(void)
{
    const char *h = s_hooks && s_hooks->get_host ? s_hooks->get_host(s_hooks->ctx) : NULL;
    return h ? h : "";
}

int settings_json(void *ctx, char *buf, size_t n)
{
    (void)ctx;
    if (!s_hooks || !s_hooks->get_name)
        return -1;
    size_t p = (size_t)snprintf(buf, n, "{\"name\":");
    p = events_json_str(buf, p, n, s_hooks->get_name(s_hooks->ctx));
    p += (size_t)snprintf(buf + p, p < n ? n - p : 0, ",\"name_max\":%d,\"host\":", SETTINGS_NAME_MAX);
    if (p >= n)
        return -1;
    p = events_json_str(buf, p, n, host());
    p += (size_t)snprintf(buf + p, p < n ? n - p : 0, "}");
    return p < n ? (int)p : -1;
}

static void reply(airprint_http_t *h, const char *status, bool ok, const char *key, const char *text)
{
    char body[320];
    size_t p = (size_t)snprintf(body, sizeof(body), "{\"ok\":%s,\"%s\":", ok ? "true" : "false", key);
    p = events_json_str(body, p, sizeof(body) - 80, text);
    if (ok) {
        p += (size_t)snprintf(body + p, sizeof(body) - p, ",\"host\":");
        p = events_json_str(body, p, sizeof(body) - 2, host());
    }
    p += (size_t)snprintf(body + p, sizeof(body) - p, "}");
    airprint_http_send_ex(h, status, "application/json", "Cache-Control: no-store\r\n", body, p);
}

bool settings_http(airprint_http_t *h, const char *method, const char *path)
{
    if (strcmp(path, "/api/name") != 0)
        return false;
    if (strcmp(method, "POST") != 0 || !s_hooks || !s_hooks->set_name) {
        airprint_http_send(h, "405 Method Not Allowed", "text/plain", "use POST", 8);
        return true;
    }
    // room for a name with spaces around it; a body that fills the buffer is
    // longer than that and refused whole (never cut down to a name): the
    // rest of it is drained by the server
    char raw[4 * SETTINGS_NAME_MAX + 1];
    size_t len = 0;
    int r;
    while (len < sizeof(raw) && (r = airprint_http_read_body(h, raw + len, sizeof(raw) - len)) > 0)
        len += (size_t)r;
    char name[SETTINGS_NAME_MAX + 1];
    const char *why = len == sizeof(raw) ? "The name is too long" : settings_clean_name(raw, len, name);
    if (why) {
        reply(h, "400 Bad Request", false, "error", why);
        return true;
    }
    if (s_hooks->set_name(s_hooks->ctx, name) != 0) {
        reply(h, "500 Internal Server Error", false, "error", "The name could not be saved");
        return true;
    }
    events_poke();
    reply(h, "200 OK", true, "name", name);
    return true;
}
