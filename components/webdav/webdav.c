#include "webdav.h"
#include "events.h"
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#include "esp_http_client.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_crt_bundle.h"
#include "nvs.h"
#else
#include <curl/curl.h>
#endif

#ifdef CONFIG_ESPTOOLPY_FLASHSIZE_4MB
void webdav_init(const char *url, const char *user, const char *password, const char *folder, const char *automatic) {}
void webdav_kept(const char *id, const uint8_t *jpeg, size_t len) {}
bool webdav_busy(void) { return false; }
bool webdav_http(airprint_http_t *h, const char *method, const char *path) { return false; }
#else

typedef struct {
    char url[384], user[128], password[256], folder[256];
    unsigned char automatic;
} settings_t;

typedef struct {
    airprint_http_t *http;
    const uint8_t *jpeg;
    size_t left;
    const char *url;
    const settings_t *save;
    int status;
} request_t;

static settings_t cfg;
static bool locked;
static bool configure(settings_t *next, const char *url, const char *user, const char *password,
                      const char *folder, const char *flag);
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t state_lock = PTHREAD_MUTEX_INITIALIZER;
static bool enabled, automatic, busy;
static int last;

bool webdav_busy(void)
{
    pthread_mutex_lock(&state_lock);
    bool uploading = busy;
    pthread_mutex_unlock(&state_lock);
    return uploading;
}

static int state(void *ctx, char *buf, size_t n)
{
    pthread_mutex_lock(&state_lock);
    int k = snprintf(buf, n, "{\"enabled\":%d,\"auto\":%d,\"busy\":%d,\"last\":%d}",
                     enabled, automatic, busy, last);
    pthread_mutex_unlock(&state_lock);
    return k;
}

static void publish(bool uploading, int result)
{
    pthread_mutex_lock(&state_lock);
    enabled = cfg.url[0] != 0;
    automatic = cfg.automatic;
    busy = uploading;
    last = result;
    pthread_mutex_unlock(&state_lock);
    events_poke();
}

void webdav_init(const char *url, const char *user, const char *password, const char *folder, const char *flag)
{
    if (!url) url = "";
    if (!user) user = "";
    if (!password) password = "";
    if (!folder) folder = "";
    if (!flag) flag = "";
    locked = *url || *user || *password || *folder || *flag;
    if (locked && !configure(&cfg, url, user, password, folder, *flag ? flag : "0"))
        memset(&cfg, 0, sizeof(cfg));
#ifdef ESP_PLATFORM
    nvs_handle_t h;
    if (!locked && nvs_open("webdav", NVS_READONLY, &h) == ESP_OK) {
        size_t n = sizeof(cfg);
        if (nvs_get_blob(h, "v1", &cfg, &n) != ESP_OK || n != sizeof(cfg))
            memset(&cfg, 0, sizeof(cfg));
        nvs_close(h);
    }
#else
    curl_global_init(CURL_GLOBAL_DEFAULT);
#endif
    enabled = cfg.url[0] != 0;
    automatic = cfg.automatic;
    events_add_source("webdav", state, NULL);
}

static size_t read_data(char *buf, size_t size, size_t count, void *arg)
{
    request_t *r = arg;
    size_t n = size * count;
    if (n > r->left)
        n = r->left;
    if (r->jpeg) {
        memcpy(buf, r->jpeg, n);
        r->jpeg += n;
    } else if (airprint_http_read_body(r->http, buf, n) != (int)n) {
        return 0;
    }
    r->left -= n;
    return n;
}

#ifdef ESP_PLATFORM
static void log_memory(size_t remaining)
{
    ESP_LOGI("webdav", "%u bytes left, internal %u free (min %u, largest %u), PSRAM %u free",
             (unsigned)remaining, (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
}

static void *worker(void *arg)
{
    request_t *r = arg;
    if (r->save) {
        settings_t data = *r->save;
        nvs_handle_t h;
        if (nvs_open("webdav", NVS_READWRITE, &h) == ESP_OK) {
            if (nvs_set_blob(h, "v1", &data, sizeof(data)) == ESP_OK && nvs_commit(h) == ESP_OK)
                r->status = 200;
            nvs_close(h);
        }
        return NULL;
    }
    log_memory(r->left);
    esp_http_client_config_t options = {
        .url = r->url, .method = HTTP_METHOD_PUT, .timeout_ms = 20000,
        .username = cfg.user, .password = cfg.password, .auth_type = HTTP_AUTH_TYPE_BASIC,
        .crt_bundle_attach = esp_crt_bundle_attach, .disable_auto_redirect = true,
        .buffer_size_tx = 3072,
    };
    esp_http_client_handle_t c = esp_http_client_init(&options);
    if (!c)
        return NULL;
    char *buf = heap_caps_malloc_prefer(4096, 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, MALLOC_CAP_8BIT);
    if (buf && esp_http_client_set_header(c, "If-None-Match", "*") == ESP_OK &&
        esp_http_client_set_header(c, "Content-Type", "application/octet-stream") == ESP_OK &&
        esp_http_client_open(c, r->left) == ESP_OK) {
        size_t since_log = 0;
        while (r->left) {
            int n = read_data(buf, 1, 4096, r);
            if (!n || esp_http_client_write(c, buf, n) != n)
                goto done;
            since_log += n;
            if (since_log >= 4 * 1024 * 1024) {
                log_memory(r->left);
                since_log = 0;
            }
        }
        if (esp_http_client_fetch_headers(c) >= 0)
            r->status = esp_http_client_get_status_code(c);
    }
done:
    esp_http_client_cleanup(c);
    free(buf);
    log_memory(r->left);
    return NULL;
}

static int execute(request_t *r)
{
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, r->save ? 8192 : 12288);
    pthread_t t;
    int err = pthread_create(&t, &attr, worker, r);
    pthread_attr_destroy(&attr);
    if (!err)
        pthread_join(t, NULL);
    return r->status;
}
#else
static size_t discard(char *data, size_t size, size_t n, void *ctx)
{
    return size * n;
}

static int execute(request_t *r)
{
    if (r->save)
        return 200;
    CURL *c = curl_easy_init();
    if (!c)
        return 0;
    struct curl_slist *headers = curl_slist_append(NULL, "If-None-Match: *");
    curl_easy_setopt(c, CURLOPT_URL, r->url);
    curl_easy_setopt(c, CURLOPT_USERNAME, cfg.user);
    curl_easy_setopt(c, CURLOPT_PASSWORD, cfg.password);
    curl_easy_setopt(c, CURLOPT_UPLOAD, 1L);
    curl_easy_setopt(c, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(c, CURLOPT_INFILESIZE_LARGE, (curl_off_t)r->left);
    curl_easy_setopt(c, CURLOPT_READFUNCTION, read_data);
    curl_easy_setopt(c, CURLOPT_READDATA, r);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, discard);
    curl_easy_setopt(c, CURLOPT_TIMEOUT, 120L);
    curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
    long status = 0;
    if (headers && curl_easy_perform(c) == CURLE_OK && !r->left)
        curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &status);
    curl_slist_free_all(headers);
    curl_easy_cleanup(c);
    return status;
}
#endif

static bool valid_path(const char *path)
{
    while (*path) {
        size_t n = strcspn(path, "/");
        if ((n == 1 && *path == '.') || (n == 2 && !strncmp(path, "..", 2)))
            return false;
        path += n;
        if (*path) path++;
    }
    return true;
}

static char *append(char *out, const char *s)
{
    static const char hex[] = "0123456789ABCDEF";
    if (out[-1] != '/') *out++ = '/';
    while (*s) {
        unsigned char c = *s++;
        if (c == '/' && out[-1] == '/') continue;
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || strchr("-._~/", c)) {
            *out++ = c;
        } else {
            *out++ = '%';
            *out++ = hex[c >> 4];
            *out++ = hex[c & 15];
        }
    }
    *out = 0;
    return out;
}

static int upload(request_t *r, const char *name)
{
    char *url = malloc(strlen(cfg.url) + 3 * (strlen(cfg.folder) + strlen(name)) + 3);
    publish(true, 0);
    int status = 0;
    if (url) {
        strcpy(url, cfg.url);
        append(append(url + strlen(url), cfg.folder), name);
        r->url = url;
        status = execute(r);
        free(url);
    }
    publish(false, status ? status : -1);
    return status;
}

void webdav_kept(const char *id, const uint8_t *jpeg, size_t len)
{
    pthread_mutex_lock(&state_lock);
    bool send = automatic;
    pthread_mutex_unlock(&state_lock);
    if (!send)
        return;
    pthread_mutex_lock(&lock);
    if (cfg.automatic) {
        char name[80];
        snprintf(name, sizeof(name), "scan-%s.jpg", id);
        upload(&(request_t){.jpeg = jpeg, .left = len}, name);
    }
    pthread_mutex_unlock(&lock);
}

static bool field(char *dst, size_t n, const char *s)
{
    if (!s || strlen(s) >= n || strpbrk(s, "\r\n\t"))
        return false;
    strcpy(dst, s);
    return true;
}

static bool configure(settings_t *next, const char *url, const char *user, const char *password,
                      const char *folder, const char *flag)
{
    if (!field(next->url, sizeof(next->url), url) ||
        !field(next->user, sizeof(next->user), user) ||
        !field(next->password, sizeof(next->password), password) ||
        !field(next->folder, sizeof(next->folder), folder) ||
        !flag || (strcmp(flag, "0") && strcmp(flag, "1")))
        return false;
    next->automatic = *flag == '1';
    bool https = !strncmp(next->url, "https://", 8) && next->url[8] && next->url[8] != '/';
#ifndef ESP_PLATFORM
    https |= !strncmp(next->url, "http://127.0.0.1:", 17);
#endif
    if (!https || strpbrk(next->url, " @?#\\") || !*next->user || strchr(next->user, ':') ||
        !valid_path(next->folder) || strchr(next->folder, '\\'))
        return false;
    if (!locked && !*next->password && !strcmp(cfg.url, next->url) && !strcmp(cfg.user, next->user))
        strcpy(next->password, cfg.password);
    return *next->password != 0;
}

static void reply(airprint_http_t *h, const char *status, const char *text)
{
    airprint_http_send_ex(h, status, "text/plain", "Cache-Control: no-store\r\n", text, strlen(text));
}

static void handle(airprint_http_t *h, bool file, bool get, int64_t n)
{
    if (file) {
        unsigned char size;
        char name[256];
        if (!enabled) {
            reply(h, "409 Conflict", "Set up WebDAV in Settings first.");
            return;
        }
        if (n < 3 || n > INT32_MAX || airprint_http_read_body(h, &size, 1) != 1 ||
            !size || n <= size + 1 || airprint_http_read_body(h, name, size) != size)
            goto invalid;
        name[size] = 0;
        if (strlen(name) != size || strpbrk(name, "/\\\r\n") || !valid_path(name))
            goto invalid;
        int code = upload(&(request_t){.http = h, .left = n - size - 1}, name);
        char msg[64];
        snprintf(msg, sizeof(msg), "WebDAV returned HTTP %d", code);
        if (code >= 200 && code < 300)
            reply(h, "200 OK", "Uploaded");
        else
            reply(h, "502 Bad Gateway", code == 412 ? "File already exists" : code ? msg : "WebDAV connection failed");
        return;
    }
    char buf[1100];
    if (get) {
        snprintf(buf, sizeof(buf), "%s\n%s\n%s\n%d\n%d", cfg.url, cfg.user, cfg.folder, cfg.automatic, locked);
        reply(h, "200 OK", buf);
        return;
    }
    settings_t next = {0};
    if (n <= 0 || n >= (int64_t)sizeof(buf) || airprint_http_read_body(h, buf, n) != n || memchr(buf, 0, n))
        goto invalid;
    buf[n] = 0;
    if (strcmp(buf, "clear")) {
        char *body = buf;
        const char *url = strsep(&body, "\n");
        const char *user = strsep(&body, "\n");
        const char *password = strsep(&body, "\n");
        const char *folder = strsep(&body, "\n");
        if (!configure(&next, url, user, password, folder, body))
            goto invalid;
    }
    if (execute(&(request_t){.save = &next}) != 200) {
        reply(h, "500 Internal Server Error", "Could not save WebDAV settings");
        return;
    }
    cfg = next;
    publish(false, 0);
    reply(h, "200 OK", "Saved");
    return;
invalid:
    reply(h, "400 Bad Request", "Check WebDAV URL, username, app password, folder and filename.");
}

bool webdav_http(airprint_http_t *h, const char *method, const char *path)
{
    bool scan = !strcmp(path, "/api/webdav/scan");
    bool file = scan || !strcmp(path, "/api/webdav/upload");
    if (!file && strcmp(path, "/api/webdav"))
        return false;
    int64_t n = airprint_http_webdav_length(h);
    bool get = !strcmp(method, "GET");
    if (n < 0 || (!(get && !file) && strcmp(method, "POST")))
        reply(h, "400 Bad Request", "Invalid WebDAV request");
    else if (locked && !file && !get)
        reply(h, "403 Forbidden", "WebDAV is configured by the environment");
    else if (pthread_mutex_trylock(&lock))
        reply(h, "409 Conflict", "WebDAV busy");
    else {
        if (scan && !cfg.automatic)
            reply(h, "403 Forbidden", "Automatic uploads are disabled");
        else
            handle(h, file, get, n);
        pthread_mutex_unlock(&lock);
    }
    return true;
}
#endif
