// Runs the AirPrint server on the development machine for testing with
// ipptool / CUPS. Each job's printer stream is written to out/job-<n>.prn.
// The web UI is at http://localhost:<port>/; scanning uses the emulated
// scanner. SIGUSR1 presses the device's button (a kept scan).
//
//   ./airprint_host [port]          (default 8631)
//   PRINTER_DRIVER=canon-mg2500     the printer's driver; two comma-separated ids
//                                   make two printers (the second at /ipp/print2);
//                                   "unsupported:<name>" as the second is an attached
//                                   device without a driver
//   FAKE_SCANNER_KBPS=800           emulated USB rate (0: no delays)
//   SCAN_BUF_KB=7680                size of the shared buffer (the ESP32's PSRAM)
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "airprint.h"
#include "events.h"
#include "printer_driver.h"
#include "fake_iclass.h"
#include "fake_scanner.h"
#include "webdav.h"
#include "oled_ui.h"
#include "names.h"
#include "scan_service.h"
#include "settings.h"
#include "shared_buf.h"
#include "webui.h"

// one emulated printer
typedef struct {
    int index;
    FILE *out;
    const char *unsupported;    // the attached device's name when it has no driver
    const char *model;          // its make and model (the status screen)
} host_printer_t;

static host_printer_t s_prn[AIRPRINT_MAX_PRINTERS];
static int s_job;

static void get_status(void *ctx, airprint_status_t *st)
{
    host_printer_t *hp = ctx;
    st->connected = true;
    if (hp->unsupported) {
        st->unsupported = true;
        snprintf(st->device, sizeof(st->device), "%s", hp->unsupported);
        snprintf(st->message, sizeof(st->message), "Printer not supported");
        return;
    }
    if (hp->index > 0)
        return;     // the second printer: no ink report (a laser)
    st->nsupplies = 2;
    st->supply[0].name = "Black";
    st->supply[0].color = "#000000";
    st->supply[0].level = 60;
    st->supply[1].name = "Color";
    st->supply[1].color = "#00FFFF#FF00FF#FFFF00";
    st->supply[1].level = 5;
    st->reasons[st->nreasons++] = "marker-supply-low-warning";
}

static int job_open(void *ctx)
{
    host_printer_t *hp = ctx;
    if (scan_service_active() && hp->index == 0)
        return -1;      // the device is scanning
    char path[64];
    snprintf(path, sizeof(path), "out/job-%d.prn", __atomic_add_fetch(&s_job, 1, __ATOMIC_SEQ_CST));
    hp->out = fopen(path, "wb");
    fprintf(stderr, "host: printer %d: job output -> %s\n", hp->index, path);
    return hp->out ? 0 : -1;
}

static int s_slow_us;    // AIRPRINT_HOST_SLOW_US: delay per write, emulates a slow printer

static int job_write(void *ctx, const uint8_t *data, size_t len)
{
    if (s_slow_us)
        usleep(s_slow_us);
    host_printer_t *hp = ctx;
    return fwrite(data, 1, len, hp->out) == len ? 0 : -1;
}

static int job_sync(void *ctx, const char *what)
{
    fprintf(stderr, "host: sync %s\n", what ? what : "flush");
    return fflush(((host_printer_t *)ctx)->out) == 0 ? 0 : -1;
}

static int job_close(void *ctx, bool ok)
{
    host_printer_t *hp = ctx;
    int r = fclose(hp->out);    // a buffered write that failed: the job did not all reach the "printer"
    hp->out = NULL;
    fprintf(stderr, "host: printer %d: job closed (%s%s)\n", hp->index, ok ? "ok" : "printer error",
            r ? ", output write failed" : "");
    return r ? -1 : 0;
}

static void identify(void *ctx)
{
    fprintf(stderr, "host: identify (LED would blink)\n");
}

// --- emulated scanner: the driver's kind (a PIXMA, or an imageCLASS for canon-mf220)
static fake_scanner_t s_scanner;
static fake_iclass_t s_iclass;
static const printer_driver_t *s_driver;

static bool scan_available(void *ctx)
{
    return s_driver->scanner != PRINTER_SCANNER_NONE;
}

static int scan_protocol(void *ctx)
{
    return s_driver->scanner;
}

static int scan_open(void *ctx)
{
    if (s_prn[0].out)
        return -1;      // printing (the scanner belongs to printer 0)
    fprintf(stderr, "host: scanner opened\n");
    return 0;
}

// the scanner is printer 0's (scan_open)
static bool owns_scanner(void *ctx)
{
    return ((host_printer_t *)ctx)->index == 0;
}

static void scan_close(void *ctx)
{
    bool ic = s_driver->scanner == PRINTER_SCANNER_ICLASS;
    int errors = ic ? s_iclass.errors : s_scanner.errors;
    fprintf(stderr, "host: %s scanner closed (%d protocol violations%s%s)\n", ic ? "imageCLASS" : "PIXMA", errors,
            errors ? ", first: " : "", ic ? s_iclass.error : s_scanner.error);
}

// GET /dev/oled.pbm: the device's status screen for the current state
static void send_oled(airprint_http_t *h)
{
    static oled_state_t st;
    memset(&st, 0, sizeof(st));
    st.name = "airprint-host";
    st.wifi_configured = true;
    strcpy(st.ip, "127.0.0.1");
    // as the board (src/oled.c): the printer printing, else the one that just
    // printed, else printer 0; with two printers, the list for the idle screen
    int nprn = airprint_printer_count(), shown = -1;
    airprint_activity_t a;
    for (int i = 0; i < nprn && shown < 0; i++)
        if (airprint_get_activity(i, &a) == 0 && a.job.id && a.job.ended_ago < 0)
            shown = i;
    for (int i = 0; i < nprn && shown < 0; i++)
        if (airprint_get_activity(i, &a) == 0 && a.job.id && a.job.ended_ago < 60)
            shown = i;
    st.started = airprint_get_activity(shown < 0 ? 0 : shown, &st.print) == 0;
    for (int i = 0; nprn >= 2 && i < nprn && st.nprinters < OLED_MAX_PRINTERS; i++) {
        oled_printer_t *p = &st.printers[st.nprinters++];
        p->supported = !s_prn[i].unsupported;
        snprintf(p->name, sizeof(p->name), "%s", s_prn[i].unsupported ? s_prn[i].unsupported : s_prn[i].model);
        if (airprint_get_activity(i, &a) == 0)
            p->status = a.status;
    }
    scan_service_get_info(&st.scan);
    uint8_t fb[OLED_FB_SIZE];
    oled_ui_render(&st, fb);
    char pbm[16 + OLED_FB_SIZE];
    int n = snprintf(pbm, sizeof(pbm), "P4\n%d %d\n", OLED_WIDTH, OLED_HEIGHT);
    for (int y = 0; y < OLED_HEIGHT; y++)
        for (int x = 0; x < OLED_WIDTH; x += 8) {
            uint8_t b = 0;
            for (int k = 0; k < 8; k++)
                b |= (uint8_t)((fb[(y >> 3) * OLED_WIDTH + x + k] >> (y & 7) & 1) << (7 - k));
            pbm[n++] = (char)b;
        }
    airprint_http_send(h, "200 OK", "image/x-portable-bitmap", pbm, (size_t)n);
}

static bool http_handler(void *ctx, airprint_http_t *h, const char *method, const char *path)
{
    fprintf(stderr, "host: %s %s (Host: %s)\n", method, path, airprint_http_host(h));
    if (!strcmp(method, "GET") && !strcmp(path, "/dev/oled.pbm")) {
        send_oled(h);
        return true;
    }
    return webdav_http(h, method, path) || scan_service_http(h, method, path) || events_http(h, method, path) ||
           settings_http(h, method, path) || webui_http(h, method, path);
}

static volatile sig_atomic_t s_button;

// The device's name (settings.h), in memory here: printer 0 has it as its
// name, a second printer is "<model> @ <name>" once one is set. Readers may
// hold the name before: two buffers, as on the board.
static airprint_config_t *s_cfg0, *s_cfg1;
static char s_names[2][2][96];
static char s_hosts[2][64];     // what the board's host name would be; nothing here resolves it
static int s_name_cur;

static const char *get_host(void *ctx)
{
    return s_hosts[s_name_cur];
}

static const char *get_name(void *ctx)
{
    return s_cfg0->name;
}

static int set_name(void *ctx, const char *name)
{
    // connections rename at once: one at a time, so both buffers are one rename's
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&lock);
    int n = s_name_cur ^ 1;
    snprintf(s_names[n][0], sizeof(s_names[n][0]), "%s", name);
    s_cfg0->name = s_names[n][0];
    if (s_cfg1 && s_cfg1->driver) {
        snprintf(s_names[n][1], sizeof(s_names[n][1]), "%s @ %s", s_cfg1->make_model, name);
        s_cfg1->name = s_names[n][1];
    }
    // as on the board: a name with no letter or digit keeps the host name in use
    if (!settings_hostname(name, s_hosts[n], sizeof(s_hosts[n])))
        snprintf(s_hosts[n], sizeof(s_hosts[n]), "%s", s_hosts[n ^ 1]);
    s_name_cur = n;
    pthread_mutex_unlock(&lock);
    fprintf(stderr, "host: name set to \"%s\"\n", name);
    return 0;
}

static const settings_hooks_t s_settings = {.get_name = get_name, .set_name = set_name, .get_host = get_host};

static void on_usr1(int sig)
{
    s_button = 1;
}

int main(int argc, char **argv)
{
    signal(SIGPIPE, SIG_IGN);
    static airprint_config_t cfg = {
        .name = "Canon MG2500 (host test)",
        .make_model = "Canon MG2500 series",
        .uuid = "a4d1e9b2-0b6f-4c3e-9d2a-5e8f7c6b1a00",
        .device_id = "MFG:Canon;MDL:MG2500 series;CMD:URF,PWG;",
        .port = 8631,
        .get_status = get_status,
        .job_open = job_open,
        .job_write = job_write,
        .job_sync = job_sync,
        .job_close = job_close,
        .identify = identify,
        .owns_scanner = owns_scanner,
        .http_handler = http_handler,
        .home_html = SCAN_HOME_HTML,
    };
    if (argc > 1)
        cfg.port = atoi(argv[1]);
    // PRINTER_DRIVER=<id>[,<id>] picks the drivers (components/printers/printers.c)
    char ids[128];
    snprintf(ids, sizeof(ids), "%s", getenv("PRINTER_DRIVER") ? getenv("PRINTER_DRIVER") : "canon-mg2500");
    char *second = strchr(ids, ',');
    if (second)
        *second++ = 0;
    cfg.driver = printer_driver_find(ids);
    if (!cfg.driver) {
        fprintf(stderr, "unknown PRINTER_DRIVER %s\n", ids);
        return 1;
    }
    if (strcmp(cfg.driver->id, "canon-mg2500"))    // another model: its own name
        cfg.make_model = cfg.driver->make_model;
    s_prn[0].index = 0;
    s_prn[0].model = cfg.make_model;
    cfg.ctx = &s_prn[0];
    static airprint_config_t cfg2;
    if (second) {
        cfg2 = cfg;
        cfg2.resource = "/ipp/print2";
        cfg2.uuid = "a4d1e9b2-0b6f-4c3e-9d2a-5e8f7c6b1a01";
        s_prn[1].index = 1;
        cfg2.ctx = &s_prn[1];
        if (!strncmp(second, "unsupported:", 12)) {
            s_prn[1].unsupported = second + 12;
            cfg2.name = "Second printer (host test)";
        } else {
            cfg2.driver = printer_driver_find(second);
            if (!cfg2.driver) {
                fprintf(stderr, "unknown PRINTER_DRIVER %s\n", second);
                return 1;
            }
            cfg2.make_model = cfg2.driver->make_model;
            s_prn[1].model = cfg2.make_model;
            static char name2[80];
            snprintf(name2, sizeof(name2), "%s (host test)", cfg2.driver->make_model);
            cfg2.name = name2;
        }
    }
    if (getenv("AIRPRINT_HOST_SLOW_US"))
        s_slow_us = atoi(getenv("AIRPRINT_HOST_SLOW_US"));
    unsigned kbps = getenv("FAKE_SCANNER_KBPS") ? (unsigned)atoi(getenv("FAKE_SCANNER_KBPS")) : 800;
    size_t buf_kb = getenv("SCAN_BUF_KB") ? (size_t)atoi(getenv("SCAN_BUF_KB")) : 7680;
    if (fake_scanner_init(&s_scanner, kbps * 1024) != 0)
        return 1;
    sbuf_init(malloc(buf_kb * 1024), buf_kb * 1024);
    s_driver = cfg.driver;
    webdav_init(getenv("WEBDAV_URL"), getenv("WEBDAV_USERNAME"), getenv("WEBDAV_PASSWORD"),
                getenv("WEBDAV_FOLDER"), getenv("WEBDAV_AUTO_UPLOAD"));
    fake_iclass_init(&s_iclass);
    static scan_config_t scfg = {.available = scan_available, .open = scan_open, .close = scan_close,
                                 .protocol = scan_protocol, .uuid = "a4d1e9b2-0b6f-4c3e-9d2a-5e8f7c6b1a00"};
    scfg.make_model = cfg.driver->make_model;
    scfg.kept = webdav_kept;
    scfg.io = cfg.driver->scanner == PRINTER_SCANNER_ICLASS ? fake_iclass_io(&s_iclass) : fake_scanner_io(&s_scanner);
    scan_service_init(&scfg);
    fprintf(stderr, "host: scanner emulated at %u KB/s, %u KB buffer\n", kbps, (unsigned)buf_kb);
    events_add_source("printers", airprint_printers_json, NULL);
    events_add_source("scan", scan_service_status_json, NULL);
    s_cfg0 = &cfg;
    s_cfg1 = second ? &cfg2 : NULL;
    settings_hostname(cfg.name, s_hosts[0], sizeof(s_hosts[0]));
    settings_init(&s_settings);
    events_add_source("device", settings_json, NULL);
    // NAMES_PORT=<n>: the plain-name responder (names.h) on UDP n (NetBIOS) and n + 1 (LLMNR), for the tests
    if (getenv("NAMES_PORT"))
        names_start(get_host, NULL, NULL, atoi(getenv("NAMES_PORT")), atoi(getenv("NAMES_PORT")) + 1);
    if (airprint_start(&cfg) != 0 || (second && airprint_add_printer(&cfg2) != 1) || events_start() != 0)
        return 1;
    signal(SIGUSR1, on_usr1);
    for (;;) {
        pause();
        if (s_button) {
            s_button = 0;
            const char *why;
            if (scan_service_start_button(&why))
                fprintf(stderr, "host: button: %s\n", why);
        }
    }
}
