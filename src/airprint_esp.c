#include "airprint_esp.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "airprint.h"
#include "canon_bjl.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_timer.h"
#include "events.h"
#include "fake_scanner.h"
#include "webdav.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "local_config.h"
#include "esp_netif.h"
#include "mdns.h"
#include "names.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "oled.h"
#include "print_job.h"
#include "printer_driver.h"
#include "scan_service.h"
#include "settings.h"
#include "shared_buf.h"
#include "status_led.h"
#include "usb_printer.h"
#include "webui.h"

static const char *TAG = "airprint_esp";

#define IPP_PORT 631
#define WEB_PORT 80             // the web UI for browsers (also on 631)
#define CANCEL_FORCE_MS 8000    // graceful cancel didn't finish: abort the USB transfer

// one IPP printer per USB printer slot: printer 0 is /ipp/print (always
// there, as before), printer 1 /ipp/print2 (shown while a printer is in slot 1)
typedef struct {
    char name[96];                  // mDNS instance and printer-name
    char resource[48];              // IPP path
    char uuid[40];
} ident_t;

typedef struct {
    int slot;
    airprint_config_t cfg;
    ident_t id[2];                  // the current identity and the one before (still being read)
    int id_cur;
    const ident_t *id_live;
    char device_id[2][128];         // the current one and the one before (still being read)
    int device_id_cur;
    bool announced;                 // its _ipp service is in mDNS
    esp_timer_handle_t cancel_timer;
    volatile bool job_running;
    volatile uint32_t job_gen;      // counts jobs: a cancel timer only stops the job it was armed for
    volatile uint32_t cancel_gen;
} slot_t;

static slot_t s_slots[USB_PRINTER_SLOTS];
static int s_nslots;                // slots registered with the IPP server
// The device's name: PRINTER_NAME (.env) until one is set from the web UI
// (POST /api/name), which is kept in NVS. Other tasks read it while it
// changes: the name before stays valid until the next change.
#define NVS_NAMESPACE "printsrv"
#define NVS_NAME_KEY "name"
#define NVS_HOST_KEY "host"     // the host name in use with that name (absent in records of older builds)
static char s_name[2][SETTINGS_NAME_MAX + 1];
static int s_name_cur;
static const char *volatile s_name_live = PRINTER_NAME;

static const char *device_name(void)
{
    return s_name_live;
}

// The host name (<host>.local): HOSTNAME (.env) until a name is set from the
// web UI, then that name's settings_hostname(). Two buffers, as the name.
static char s_host[2][64];
static int s_host_cur;
static const char *volatile s_host_live = "";
static bool s_settings_loaded;
static bool s_name_stored;                  // the name in use is the one in NVS
static bool s_announce_again;               // the host name changed: every record is announced again
static SemaphoreHandle_t s_rename_lock;     // one rename at a time: store, swap in, announce
static uint8_t s_mac[6];
static SemaphoreHandle_t s_identity_lock;   // the announced models (airprint_esp_driver_changed)
static const printer_driver_t *s_scan_drv;  // the model eSCL names
static int s_scan_slot;                     // the printer the scanner belongs to (usb_scanner_slot(), else 0)
static void (*s_on_job_state)(bool);
static int s_active;                // jobs and scans running (the LED)
static pthread_mutex_t s_active_lock = PTHREAD_MUTEX_INITIALIZER;

// The shared buffer takes all the PSRAM but this much, left for everything
// else (encoder strips, raster buffers, ...)
#define PSRAM_RESERVE (512 * 1024)
#define SHARED_BUF_MIN (1024 * 1024)

// MODE=dev: no printer; jobs are converted, checksummed and kept in the
// shared buffer. Scans come from the emulated scanner.
#define DEV_SCANNER_RATE (800 * 1024)   // about what full-speed USB gives
static uint8_t *s_cap;
static size_t s_cap_size, s_cap_len;
static bool s_cap_truncated;
static volatile bool s_dev_scanning;
static fake_scanner_t s_fake_scanner;
static scan_config_t s_scan_cfg;
static uint32_t s_dev_crc;
static int64_t s_dev_t0;

// ---------------------------------------------------------------------------
// printer status

static void add_reason(airprint_status_t *st, const char *reason)
{
    if (st->nreasons < (int)(sizeof(st->reasons) / sizeof(st->reasons[0])))
        st->reasons[st->nreasons++] = reason;
}

static void get_status(void *ctx, airprint_status_t *st)
{
    slot_t *s = ctx;
    st->connected = usb_printer_connected(s->slot);
    // printer 1 only exists while a printer is plugged in there
    st->absent = s->slot > 0 && !st->connected;
    if (!st->connected)
        return;
    usb_printer_info_t info;
    if (usb_printer_get_info(s->slot, &info)) {
        // cut to the field: maker and product are 47 characters each at most
        snprintf(st->device, sizeof(st->device), "%.31s%s%.31s", info.manufacturer,
                 info.manufacturer[0] ? " " : "", info.product[0] ? info.product : "USB printer");
        st->unsupported = !info.supported;
    }
    if (st->unsupported) {
        snprintf(st->message, sizeof(st->message), "Printer not supported");
        return;
    }
    st->busy = usb_printer_job_active(s->slot) && !s->job_running;     // local test page or scan
    bool scanning = usb_scanner_active() && usb_scanner_slot() == s->slot;
    if (scanning)
        snprintf(st->message, sizeof(st->message), "Scanning");

    // the printer's own status (reasons, message, ink) as its driver reads it
    usb_printer_status_t cs;
    bool have = usb_printer_get_status(s->slot, &cs);
    const printer_driver_t *drv = print_job_driver(s->slot);
    if (drv->status)
        drv->status(have ? cs.state : NULL, have ? cs.detail : NULL, have ? cs.data : NULL, st);
    const char *d = have ? cs.detail : "";
    // USB printer class port status: paper empty
    uint8_t port = 0;
    if (!s->job_running && !scanning && usb_printer_port_status(s->slot, &port) == ESP_OK && (port & 0x20) &&
        !strstr(d, "MediaEmpty")) {
        add_reason(st, "media-empty-error");
        snprintf(st->message, sizeof(st->message), "Out of paper");
    }
}

// ---------------------------------------------------------------------------
// job hooks

static int job_open(void *ctx)
{
    slot_t *s = ctx;
    esp_err_t err = usb_printer_job_begin(s->slot);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "[%d] printer not available: %s", s->slot, esp_err_to_name(err));
        return -1;
    }
    s->job_gen++;
    s->job_running = true;
    return 0;
}

static int job_write(void *ctx, const uint8_t *data, size_t len)
{
    slot_t *s = ctx;
    return usb_printer_write(s->slot, data, len) == ESP_OK ? 0 : -1;
}

static int job_sync(void *ctx, const char *what)
{
    slot_t *s = ctx;
    return print_job_sync(s->slot, what);
}

static int job_close(void *ctx, bool ok)
{
    slot_t *s = ctx;
    // sends the job's last bytes (a cancel may still need the timer), and
    // resets the printer after a failure before releasing it
    bool sent = usb_printer_job_end(s->slot, !ok) == ESP_OK;
    esp_timer_stop(s->cancel_timer);
    s->job_running = false;
    return sent ? 0 : -1;
}

static void cancel_timeout(void *arg)
{
    slot_t *s = arg;
    if (s->job_running && s->cancel_gen == s->job_gen) {
        ESP_LOGW(TAG, "[%d] job did not stop, aborting the transfer", s->slot);
        usb_printer_cancel(s->slot);
    }
}

// The pipeline stops at the next raster line and ejects the sheet. If the
// printer is stuck (no paper), writes block: force-abort after a while.
static void job_cancel(void *ctx)
{
    slot_t *s = ctx;
    if (!s->job_running)
        return;     // a late Cancel-Job: the job has already closed
    s->cancel_gen = s->job_gen;
    esp_timer_stop(s->cancel_timer);
    esp_timer_start_once(s->cancel_timer, CANCEL_FORCE_MS * 1000ULL);
}

// jobs on both printers and a scan can run at once: the LED shows any. The
// callback runs under the lock, so the states arrive in the order the
// count changed (a job ending cannot overwrite the start of the next one)
static void job_state(void *ctx, bool printing)
{
    pthread_mutex_lock(&s_active_lock);
    int n = s_active + (printing ? 1 : -1);
    s_active = n < 0 ? 0 : n;
    if (s_on_job_state)
        s_on_job_state(s_active > 0);
    pthread_mutex_unlock(&s_active_lock);
}

static void identify(void *ctx)
{
    ESP_LOGI(TAG, "Identify-Printer");
    status_led_identify();
}

// ---------------------------------------------------------------------------
// MODE=dev backend: a printer that accepts everything and prints nothing

static void dev_get_status(void *ctx, airprint_status_t *st)
{
    st->connected = true;
    snprintf(st->message, sizeof(st->message), "Dev mode: jobs are not printed");
    st->nsupplies = 2;
    st->supply[0].name = "Black";
    st->supply[0].color = "#000000";
    st->supply[0].level = 80;
    st->supply[1].name = "Color";
    st->supply[1].color = "#00FFFF#FF00FF#FFFF00";
    st->supply[1].level = 30;
}

static int dev_job_open(void *ctx)
{
    if (s_slots[0].job_running || s_dev_scanning)
        return -1;
    s_cap = sbuf_acquire(SBUF_PRINT, &s_cap_size);     // NULL: CRC only
    s_cap_len = 0;
    s_cap_truncated = false;
    s_dev_crc = 0;
    s_dev_t0 = esp_timer_get_time();
    s_slots[0].job_running = true;
    if (s_cap)
        ESP_LOGI(TAG, "dev job started (capture buffer %u KB)", (unsigned)(s_cap_size / 1024));
    else
        ESP_LOGI(TAG, "dev job started (capture buffer in use or missing: CRC only)");
    return 0;
}

static int dev_job_write(void *ctx, const uint8_t *data, size_t len)
{
    s_dev_crc = bjl_crc32(s_dev_crc, data, len);
    if (s_cap && s_cap_len + len <= s_cap_size) {
        memcpy(s_cap + s_cap_len, data, len);
        s_cap_len += len;
    } else {
        s_cap_truncated = true;
        s_cap_len += s_cap ? 0 : len;
    }
    return 0;
}

static int dev_job_sync(void *ctx, const char *what)
{
    ESP_LOGI(TAG, "dev: %s (would wait for the printer here)", what ? what : "flush");
    return 0;
}

static int dev_job_close(void *ctx, bool ok)
{
    if (s_cap)
        sbuf_release(SBUF_PRINT, s_cap_truncated ? 0 : s_cap_len);
    s_slots[0].job_running = false;
    ESP_LOGI(TAG, "DEV job done: %u bytes of printer data, crc32 %08lx, %lld ms%s%s", (unsigned)s_cap_len,
             (unsigned long)s_dev_crc, (long long)((esp_timer_get_time() - s_dev_t0) / 1000),
             s_cap_truncated ? ", capture truncated" : "", ok ? "" : ", job failed");
    if (s_cap && !s_cap_truncated)
        ESP_LOGI(TAG, "download: curl -o last-job.prn http://<this IP>/dev/last-job.prn");
    ESP_LOGI(TAG, "internal RAM free %u (min %u), PSRAM free %u",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    return 0;
}

static bool web_http(airprint_http_t *h, const char *method, const char *path)
{
    return webdav_http(h, method, path) || scan_service_http(h, method, path) || events_http(h, method, path) ||
           settings_http(h, method, path) || webui_http(h, method, path);
}

static bool dev_http(void *ctx, airprint_http_t *h, const char *method, const char *path)
{
    if (strcmp(path, "/dev/last-job.prn") != 0)
        return web_http(h, method, path);
    size_t len;
    const uint8_t *data = sbuf_read_begin(SBUF_PRINT, &len);
    if (!data)
        return false;
    airprint_http_send(h, "200 OK", "application/octet-stream", data, len);
    sbuf_read_end();
    return true;
}

static bool dev_scan_available(void *ctx)
{
    return true;
}

static int dev_scan_open(void *ctx)
{
    if (s_slots[0].job_running)
        return -1;
    s_dev_scanning = true;
    return 0;
}

static void dev_scan_close(void *ctx)
{
    if (s_fake_scanner.errors)
        ESP_LOGW(TAG, "emulated scanner: %d protocol violations, first: %s", s_fake_scanner.errors,
                 s_fake_scanner.error);
    s_dev_scanning = false;
}

// ---------------------------------------------------------------------------
// scanner

static bool scan_available(void *ctx)
{
    int slot = usb_scanner_slot();
    return slot >= 0 && print_job_driver(slot)->scanner;
}

static int scan_protocol(void *ctx)
{
    return print_job_driver(usb_scanner_slot())->scanner;
}

static int scan_open(void *ctx)
{
    esp_err_t err = usb_scanner_begin();
    if (err != ESP_OK)
        ESP_LOGW(TAG, "scanner not available: %s", esp_err_to_name(err));
    return err == ESP_OK ? 0 : -1;
}

static void scan_close(void *ctx)
{
    usb_scanner_end();
}

static int scan_io_result(int r)
{
    return r >= 0 ? r : r == USB_SCAN_TIMEOUT ? PIXMA_ETIMEDOUT : PIXMA_EIO;
}

static int scan_write(void *ctx, const uint8_t *data, size_t len, int timeout_ms)
{
    return scan_io_result(usb_scanner_write(data, len, (uint32_t)timeout_ms));
}

static int scan_read(void *ctx, uint8_t *buf, size_t len, int timeout_ms)
{
    return scan_io_result(usb_scanner_read(buf, len, (uint32_t)timeout_ms));
}

static void scan_sleep(void *ctx, int ms)
{
    vTaskDelay(pdMS_TO_TICKS(ms));
}

static bool http_handler(void *ctx, airprint_http_t *h, const char *method, const char *path)
{
    return web_http(h, method, path);
}

// Most of the PSRAM, for scans (and the dev mode print capture)
static void alloc_shared_buf(void)
{
    size_t largest = heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM);
    size_t size = largest > PSRAM_RESERVE + SHARED_BUF_MIN ? largest - PSRAM_RESERVE : 0;
    uint8_t *buf = size ? heap_caps_malloc(size, MALLOC_CAP_SPIRAM) : NULL;
    sbuf_init(buf, buf ? size : 0);
    if (buf)
        ESP_LOGI(TAG, "shared buffer: %u KB of PSRAM (%u KB PSRAM left)", (unsigned)(size / 1024),
                 (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024));
    else
        ESP_LOGW(TAG, "no PSRAM for the shared buffer: scanning disabled");
}

// ---------------------------------------------------------------------------

static bool slot_visible(int slot);

// The printer the scanner belongs to: the slot holding the claimed scanner
// interface (else printer 0), when its model has one
static bool owns_scanner(const slot_t *s)
{
    return s->slot == s_scan_slot && s->cfg.driver && s->cfg.driver->scanner && slot_visible(s->slot);
}

static bool owns_scanner_hook(void *ctx)
{
    return owns_scanner(ctx);
}

// An mDNS instance name is one DNS label: at most 63 bytes. The name is cut
// there (on a UTF-8 character boundary), keeping room for a suffix.
#define MDNS_LABEL_MAX 63
static void fit_label(char *name, size_t reserve)
{
    size_t max = MDNS_LABEL_MAX - reserve, n = strlen(name);
    if (n <= max)
        return;
    n = max;
    while (n > 0 && ((unsigned char)name[n] & 0xc0) == 0x80)
        n--;            // name[n] is a continuation byte: cut before its character
    while (n > 0 && name[n - 1] == ' ')
        n--;
    name[n] = '\0';
}

// The printer service of a slot's driver
static esp_err_t announce_printer(slot_t *s, const char *hostname)
{
    const printer_driver_t *drv = s->cfg.driver;
    char adminurl[96], product[64], urf[64];
    snprintf(adminurl, sizeof(adminurl), "http://%s.local/", hostname);
    snprintf(product, sizeof(product), "(%s)", drv->usb_mdl);
    printer_driver_urf(drv, urf, sizeof(urf));
    // Bonjour Printing / AirPrint TXT record
    mdns_txt_item_t txt[] = {
        {"txtvers", "1"},
        {"qtotal", "1"},
        {"rp", s->cfg.resource + 1},       // "ipp/print", "ipp/print2"
        {"ty", s->cfg.make_model},
        {"product", product},
        {"note", ""},
        {"adminurl", adminurl},
        {"priority", "50"},
        {"pdl", AIRPRINT_PDL},
        {"URF", urf},
        {"UUID", s->cfg.uuid},
        {"Color", drv->color ? "T" : "F"},
        {"Duplex", drv->duplex ? "T" : "F"},
        {"Copies", "F"},
        {"kind", "document"},
        {"PaperMax", "<legal-A4"},     // up to A4
        {"usb_MFG", drv->usb_mfg},
        {"usb_MDL", drv->usb_mdl},
        {"air", "none"},
        {"Transparent", "T"},
        {"Binary", "T"},
        {"TBCP", "F"},
        {"Scan", owns_scanner(s) ? "T" : "F"},    // the eSCL scanner, same UUID
        {"Fax", "F"},
    };
    esp_err_t err = mdns_service_add(s->cfg.name, "_ipp", "_tcp", IPP_PORT, txt, sizeof(txt) / sizeof(txt[0]));
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "cannot announce \"%s\": %s", s->cfg.name, esp_err_to_name(err));
        return err;
    }
    // "_universal" is what iOS looks for; "_print" is IPP Everywhere
    err = mdns_service_subtype_add_for_host(s->cfg.name, "_ipp", "_tcp", NULL, "_universal");
    if (err == ESP_OK)
        err = mdns_service_subtype_add_for_host(s->cfg.name, "_ipp", "_tcp", NULL, "_print");
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "cannot announce \"%s\" to iOS: %s", s->cfg.name, esp_err_to_name(err));
        return err;
    }
    ESP_LOGI(TAG, "announced \"%s\" as %s.local:%d%s", s->cfg.name, hostname, IPP_PORT, s->cfg.resource);
    return ESP_OK;
}

// eSCL scanner (AirScan): macOS Image Capture / Preview, sane-airscan, Windows.
// Under the name and UUID of the printer it belongs to.
static esp_err_t announce_scanner(slot_t *s, const char *hostname)
{
    char adminurl[96], icon[96];
    snprintf(adminurl, sizeof(adminurl), "http://%s.local/", hostname);
    snprintf(icon, sizeof(icon), "http://%s.local/icon.png", hostname);
    mdns_txt_item_t scan_txt[] = {
        {"txtvers", "1"},
        {"vers", "2.0"},
        {"rs", "eSCL"},
        {"ty", s_scan_drv->make_model},
        {"note", ""},
        {"pdl", "image/jpeg"},
        {"cs", "color"},
        {"is", "platen"},
        {"duplex", "F"},
        {"UUID", s->cfg.uuid},
        {"adminurl", adminurl},
        {"representation", icon},
    };
    esp_err_t err = mdns_service_add(s->cfg.name, "_uscan", "_tcp", WEB_PORT, scan_txt, sizeof(scan_txt) / sizeof(scan_txt[0]));
    if (err != ESP_OK)
        ESP_LOGW(TAG, "cannot announce the scanner: %s", esp_err_to_name(err));
    return err;
}

// a supported printer is attached to the slot: it holds its model's queue
static bool slot_live(int slot)
{
    usb_printer_info_t info;
    return usb_printer_get_info(slot, &info) && info.supported;
}

// printer 0 always; printer 1 while a supported printer is in its slot
static bool slot_visible(int slot)
{
    return slot == 0 || slot_live(slot);
}

// a service could not be added (out of memory): the next refresh
// (airprint_esp_driver_changed) announces everything again
static bool s_mdns_incomplete;
static esp_timer_handle_t s_mdns_retry;
static uint32_t s_mdns_retry_ms;

// The services of every visible printer, and the scanner with the printer it belongs to
static esp_err_t announce(const char *hostname)
{
    esp_err_t err = ESP_OK;
    bool incomplete = false;
    slot_t *scanner_owner = NULL;
    for (int i = 0; i < s_nslots; i++) {
        slot_t *s = &s_slots[i];
        s->announced = slot_visible(i);     // what should be in mDNS
        if (!s->announced)
            continue;
        esp_err_t e = announce_printer(s, hostname);
        if (e != ESP_OK)
            incomplete = true;
        if (i == 0)
            err = e;
        if (owns_scanner(s))
            scanner_owner = s;
    }
    if (scanner_owner && announce_scanner(scanner_owner, hostname) != ESP_OK)
        incomplete = true;
    s_mdns_incomplete = incomplete;
    if (incomplete && s_mdns_retry) {
        // no USB event may come: retry on a timer, 5 s doubling up to 5 min
        uint32_t ms = s_mdns_retry_ms ? s_mdns_retry_ms * 2 : 5000;
        s_mdns_retry_ms = ms > 300000 ? 300000 : ms;
        esp_timer_stop(s_mdns_retry);
        esp_timer_start_once(s_mdns_retry, s_mdns_retry_ms * 1000ULL);
        ESP_LOGW(TAG, "mDNS incomplete, retrying in %lu s", (unsigned long)(s_mdns_retry_ms / 1000));
    } else if (!incomplete) {
        s_mdns_retry_ms = 0;
    }
    return err;
}

static void mdns_retry_cb(void *arg)
{
    (void)arg;
    airprint_esp_driver_changed();      // announces again while s_mdns_incomplete
}

static esp_err_t start_mdns(const char *hostname)
{
    esp_err_t err = mdns_init();
    if (err != ESP_OK)
        return err;
    mdns_hostname_set(hostname);
    char instance[MDNS_LABEL_MAX + 1];
    snprintf(instance, sizeof(instance), "%s", device_name());
    fit_label(instance, 0);
    mdns_instance_name_set(instance);
    return announce(hostname);
}

// A printer's identity follows its model, not its USB slot: which slot a
// printer gets depends on the order the hub reports them, and clients keep
// a queue by name and UUID (iOS) or path. The model the firmware is built
// for is the device's name at /ipp/print (as with one printer); any other model is
// "<model> @ <name>" at /ipp/<driver id>. A second attached printer
// of the same model gets " 2" / "-2".
static void model_identity(int slot, ident_t *id)
{
    const printer_driver_t *drv = print_job_driver(slot);
    if (drv == print_job_default_driver()) {
        snprintf(id->resource, sizeof(id->resource), "/ipp/print");
        snprintf(id->name, sizeof(id->name), "%s", device_name());
    } else {
        snprintf(id->resource, sizeof(id->resource), "/ipp/%s", drv->id);
        snprintf(id->name, sizeof(id->name), "%s @ %s", drv->make_model, device_name());
    }
    fit_label(id->name, 2);     // room for " 2": two printers never get the same name
    for (int j = 0; j < slot; j++) {
        if (!slot_live(j))
            continue;
        bool same = print_job_driver(j) == drv;
        if (!same) {
            ident_t o;      // another model: a long device name can cut both names alike
            model_identity(j, &o);
            if (strcmp(o.name, id->name) != 0)
                continue;
        }
        if (same)
            strncat(id->resource, "-2", sizeof(id->resource) - strlen(id->resource) - 1);
        strncat(id->name, " 2", sizeof(id->name) - strlen(id->name) - 1);
        break;
    }
}

// The name of a queue kept for a printer that is gone (its path stays): built
// again from its model and the device's name as it is now.
static void retained_name(int slot, ident_t *id)
{
    const printer_driver_t *drv = s_slots[slot].cfg.driver;
    if (!strcmp(id->resource, "/ipp/print")) {
        snprintf(id->name, sizeof(id->name), "%s", device_name());
        fit_label(id->name, 2);
        return;
    }
    if (!drv)
        return;
    char path[sizeof(id->resource)];
    snprintf(path, sizeof(path), "/ipp/%s", drv->id);
    size_t n = strlen(path);
    if (strncmp(id->resource, path, n) != 0)
        return;     // not this model's path: the name stays as it was
    snprintf(id->name, sizeof(id->name), "%s @ %s", drv->make_model, device_name());
    fit_label(id->name, 2);
    if (!strcmp(id->resource + n, "-2"))
        strncat(id->name, " 2", sizeof(id->name) - strlen(id->name) - 1);
}

// /ipp/print<n>: the path of a slot that holds no model's queue
static bool is_placeholder(const char *resource)
{
    return !strncmp(resource, "/ipp/print", 10) && resource[10] >= '0' && resource[10] <= '9';
}

// The model paths are reserved for the slots with a supported printer. A
// slot without one (empty, unsupported, being torn down) keeps its last path,
// so a queue held for it answers "not connected" rather than reaching another
// printer, unless an attached printer holds that path now; then (and for
// printer 1 before any printer) it gets a placeholder, /ipp/print<n>.
static void make_identity(int slot, ident_t *id, const uint8_t mac[6])
{
    if (slot_live(slot)) {
        model_identity(slot, id);
    } else {
        const ident_t *last = s_slots[slot].id_live;
        bool have = false;
        bool placeholder = last && is_placeholder(last->resource);
        if (last && !placeholder) {
            *id = *last;
            retained_name(slot, id);    // the device's name may have changed since
            have = true;
        } else if (slot == 0) {
            model_identity(slot, id);   // printer 0 with no printer yet: the built-in model's queue
            have = true;
        }
        for (int j = 0; j < s_nslots && have; j++) {
            ident_t o;
            if (j != slot && slot_live(j)) {
                model_identity(j, &o);
                if (!strcmp(o.resource, id->resource))
                    have = false;       // that printer is attached elsewhere now
            }
        }
        if (!have) {
            snprintf(id->resource, sizeof(id->resource), "/ipp/print%d", slot + 1);
            snprintf(id->name, sizeof(id->name), "%s @ %s", print_job_driver(slot)->make_model, device_name());
            fit_label(id->name, 4);
            size_t n = strlen(id->name);
            snprintf(id->name + n, sizeof(id->name) - n, " (%d)", slot + 1);
        }
    }
    // the built-in model keeps the board's UUID of before; others hash their path
    uint16_t tag = 0x9d2a;
    if (strcmp(id->resource, "/ipp/print") != 0) {
        // RFC 4122 variant (10xx): iOS ignores a printer whose UUID has another
        tag = (uint16_t)(0x8000 | (bjl_crc32(0, (const uint8_t *)id->resource, strlen(id->resource)) & 0x3fff));
        if (tag == 0x9d2a)
            tag ^= 1;
    }
    snprintf(id->uuid, sizeof(id->uuid), "a4d1e9b2-0b6f-4c3e-%04x-%02x%02x%02x%02x%02x%02x", tag, mac[0], mac[1],
             mac[2], mac[3], mac[4], mac[5]);
}

// Recomputes the slot's identity; true if it changed. Other tasks read the
// strings while they change: the old set stays valid until the next change.
static bool update_identity(slot_t *s)
{
    ident_t fresh;
    make_identity(s->slot, &fresh, s_mac);
    if (s->id_live && !strcmp(fresh.name, s->id_live->name) && !strcmp(fresh.resource, s->id_live->resource) &&
        !strcmp(fresh.uuid, s->id_live->uuid))
        return false;   // unchanged: the buffer before stays as readers last saw it
    ident_t *next = &s->id[s->id_cur ^ 1];
    *next = fresh;
    s->id_cur ^= 1;
    s->id_live = next;
    s->cfg.name = next->name;
    s->cfg.uuid = next->uuid;
    s->cfg.resource = next->resource;
    return true;
}

// What IPP, eSCL and mDNS say a printer's model is (same double buffering).
static void set_identity(slot_t *s, const printer_driver_t *drv)
{
    int i = s->device_id_cur ^ 1;
    snprintf(s->device_id[i], sizeof(s->device_id[i]), "MFG:%s;MDL:%s;CMD:URF,PWG;CLS:PRINTER;", drv->usb_mfg,
             drv->usb_mdl);
    s->device_id_cur = i;
    s->cfg.device_id = s->device_id[i];
    s->cfg.make_model = drv->make_model;
    s->cfg.driver = drv;
}

// The scanner is the scanner slot's model, else printer 0's
static void set_scan_identity(void)
{
    int slot = usb_scanner_slot();
    s_scan_slot = slot >= 0 ? slot : 0;
    const printer_driver_t *drv = print_job_driver(s_scan_slot);
    s_scan_drv = drv;
    s_scan_cfg.make_model = drv->make_model;
    s_scan_cfg.uuid = s_slots[s_scan_slot].cfg.uuid;
}

void airprint_esp_driver_changed(void)
{
    if (!s_identity_lock)
        return;     // not started: airprint_esp_start takes the drivers as they are then
    xSemaphoreTake(s_identity_lock, portMAX_DELAY);
    bool changed = false;
    for (int i = 0; i < s_nslots; i++) {
        slot_t *s = &s_slots[i];
        if (update_identity(s)) {
            ESP_LOGI(TAG, "[%d] printer is \"%s\" at %s", i, s->cfg.name, s->cfg.resource);
            changed = true;
        }
        // a slot without a supported printer that keeps its last queue keeps
        // that queue's model too (an unknown printer is refused, not described)
        const printer_driver_t *drv = print_job_driver(i);
        if (!slot_live(i) && !is_placeholder(s->cfg.resource) && s->cfg.driver)
            drv = s->cfg.driver;
        if (s->cfg.driver && drv != s->cfg.driver) {
            ESP_LOGI(TAG, "[%d] printer model changed: %s -> %s", i, s->cfg.driver->make_model, drv->make_model);
            set_identity(s, drv);
            changed = true;
        }
        if (slot_visible(i) != s->announced)
            changed = true;
    }
    if (s_mdns_incomplete || s_announce_again)
        changed = true;     // retry what failed (also from the retry timer); a new host name
    s_announce_again = false;
    const printer_driver_t *scan_before = s_scan_drv;
    int scan_slot_before = s_scan_slot;
    set_scan_identity();
    if (s_scan_drv != scan_before || s_scan_slot != scan_slot_before)
        changed = true;
    if (changed) {
        mdns_service_remove_all();
        announce(s_host_live);
    }
    xSemaphoreGive(s_identity_lock);
}

// --- the device's name (settings.h)

static void load_name(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &h) != ESP_OK)
        return;     // never set (or no NVS, as in QEMU): PRINTER_NAME
    char raw[SETTINGS_NAME_MAX + 1];
    size_t n = sizeof(raw);
    if (nvs_get_str(h, NVS_NAME_KEY, raw, &n) == ESP_OK && !settings_clean_name(raw, strlen(raw), s_name[0])) {
        s_name_cur = 0;
        s_name_live = s_name[0];
        s_name_stored = true;
        ESP_LOGI(TAG, "name \"%s\" (set from the web UI)", s_name[0]);
        // the host name that went with it: a name with no letter or digit has
        // none of its own and kept the one in use then
        char host[64], clean[64];
        n = sizeof(host);
        if (nvs_get_str(h, NVS_HOST_KEY, host, &n) == ESP_OK && settings_hostname(host, clean, sizeof(clean)) &&
            !strcmp(host, clean))
            snprintf(s_host[0], sizeof(s_host[0]), "%s", host);
    }
    nvs_close(h);
}

const char *airprint_esp_hostname(const char *fallback)
{
    if (!s_settings_loaded) {
        s_settings_loaded = true;
        nvs_flash_init();       // wifi_start does it again and handles a partition to erase
        s_host[0][0] = 0;
        load_name();        // may bring the stored host name
        if (!s_host[0][0] &&
            (s_name_live != s_name[0] || !settings_hostname(s_name_live, s_host[0], sizeof(s_host[0]))))
            snprintf(s_host[0], sizeof(s_host[0]), "%s", fallback);
        s_host_live = s_host[0];
    }
    return s_host_live;
}

static const char *get_host(void *ctx)
{
    return s_host_live;
}

// the WiFi station's address, for the plain-name answers (names.h)
static bool get_ip(void *ctx, uint8_t ip[4])
{
    esp_netif_ip_info_t info;
    esp_netif_t *sta = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    if (!sta || esp_netif_get_ip_info(sta, &info) != ESP_OK || info.ip.addr == 0)
        return false;
    memcpy(ip, &info.ip.addr, 4);
    return true;
}

static const char *get_name(void *ctx)
{
    return device_name();
}

// The name and its host name into NVS. Flash writes switch the cache off, so they must come
// from a task whose stack is in internal RAM: the HTTP connections' stacks
// are in PSRAM (a save from one asserts in
// spi_flash_disable_interrupts_caches_and_other_cpu). A task of its own
// does the write.
typedef struct {
    const char *name;
    const char *host;
    esp_err_t err;
    SemaphoreHandle_t done;
} name_save_t;

static void name_save_task(void *arg)
{
    name_save_t *w = arg;
    nvs_handle_t h;
    w->err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h);
    if (w->err == ESP_OK) {
        // the host first: a name without its host (power lost between the
        // two) is read as a record of an older build, never the other way
        w->err = nvs_set_str(h, NVS_HOST_KEY, w->host);
        if (w->err == ESP_OK)
            w->err = nvs_set_str(h, NVS_NAME_KEY, w->name);
        if (w->err == ESP_OK)
            w->err = nvs_commit(h);
        nvs_close(h);
    }
    xSemaphoreGive(w->done);
    vTaskDelete(NULL);
}

static esp_err_t save_name(const char *name, const char *host)
{
    name_save_t w = {.name = name, .host = host, .err = ESP_FAIL, .done = xSemaphoreCreateBinary()};
    if (!w.done)
        return ESP_ERR_NO_MEM;
    // xTaskCreate: the stack comes from internal RAM
    if (xTaskCreate(name_save_task, "name_save", 4096, &w, 5, NULL) != pdPASS) {
        vSemaphoreDelete(w.done);
        return ESP_ERR_NO_MEM;
    }
    xSemaphoreTake(w.done, portMAX_DELAY);
    vSemaphoreDelete(w.done);
    return w.err;
}

// From the web UI (an HTTP connection's thread): kept in NVS, then every
// queue is renamed and announced again. Clients that saved a printer find
// it by its name: they have to add it again. Two connections can ask at
// once: s_rename_lock makes what is stored, what is in use and what is
// announced the same rename's (s_identity_lock is only held for the swap,
// not across airprint_esp_driver_changed, which takes it).
static int rename_device(const char *name)
{
    if (s_name_stored && !strcmp(name, device_name()))
        return 0;       // (the default name is stored when it is first saved: it then outlives a new PRINTER_NAME)
    // the host name follows (a name without a letter or digit keeps the one in use)
    char host[64];
    bool moved = settings_hostname(name, host, sizeof(host)) && strcmp(host, s_host_live);
    if (!moved)
        snprintf(host, sizeof(host), "%s", s_host_live);
    esp_err_t err = save_name(name, host);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "cannot save the name: %s", esp_err_to_name(err));
        return -1;
    }
    s_name_stored = true;
    xSemaphoreTake(s_identity_lock, portMAX_DELAY);
    int next = s_name_cur ^ 1;
    snprintf(s_name[next], sizeof(s_name[next]), "%s", name);
    s_name_cur = next;
    s_name_live = s_name[next];
    if (moved) {
        int hn = s_host_cur ^ 1;
        snprintf(s_host[hn], sizeof(s_host[hn]), "%s", host);
        s_host_cur = hn;
        s_host_live = s_host[hn];
        s_announce_again = true;    // the records name the host
    }
    xSemaphoreGive(s_identity_lock);
    ESP_LOGI(TAG, "name set to \"%s\"", name);
    char instance[MDNS_LABEL_MAX + 1];
    snprintf(instance, sizeof(instance), "%s", name);
    fit_label(instance, 0);
    mdns_instance_name_set(instance);
    if (moved) {
        ESP_LOGI(TAG, "host name is now %s.local", host);
        mdns_hostname_set(host);
        esp_netif_t *sta = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
        if (sta)
            esp_netif_set_hostname(sta, host);      // DHCP: from the next lease
        oled_set_hostname(s_host_live);
    }
    airprint_esp_driver_changed();      // the names changed: everything is announced again
    return 0;
}

static int set_name(void *ctx, const char *name)
{
    if (!s_identity_lock || !s_rename_lock)
        return -1;
    xSemaphoreTake(s_rename_lock, portMAX_DELAY);
    int r = rename_device(name);
    xSemaphoreGive(s_rename_lock);
    return r;
}

static const settings_hooks_t s_settings = {.get_name = get_name, .set_name = set_name, .get_host = get_host};

static void slot_init(slot_t *s, int slot)
{
    s->slot = slot;
    const esp_timer_create_args_t targs = {.callback = cancel_timeout, .arg = s, .name = "ipp_cancel"};
    esp_timer_create(&targs, &s->cancel_timer);
    const printer_driver_t *drv = print_job_driver(slot);
    s->cfg = (airprint_config_t){
        .port = IPP_PORT,
        .web_port = WEB_PORT,
        .get_status = get_status,
        .job_open = job_open,
        .job_write = job_write,
        .owns_scanner = owns_scanner_hook,
        .job_sync = job_sync,
        .job_close = job_close,
        .job_cancel = job_cancel,
        .job_state = job_state,
        .identify = identify,
        .http_handler = http_handler,
        .home_html = SCAN_HOME_HTML,
        .ctx = s,
    };
    set_identity(s, drv);
    update_identity(s);
}

esp_err_t airprint_esp_start(const char *hostname, void (*on_job_state)(bool printing))
{
    s_on_job_state = on_job_state;
    esp_read_mac(s_mac, ESP_MAC_WIFI_STA);
    hostname = airprint_esp_hostname(hostname);
    settings_init(&s_settings);
    for (int i = 0; i < USB_PRINTER_SLOTS; i++)
        slot_init(&s_slots[i], i);
    ESP_LOGI(TAG, "printer driver: %s (%s)", s_slots[0].cfg.driver->id, s_slots[0].cfg.make_model);

    airprint_config_t *cfg = &s_slots[0].cfg;
    alloc_shared_buf();
    webdav_init(WEBDAV_URL, WEBDAV_USERNAME, WEBDAV_PASSWORD, WEBDAV_FOLDER, WEBDAV_AUTO_UPLOAD);
    s_scan_cfg = (scan_config_t){
        .kept = webdav_kept,
        .available = scan_available,
        .open = scan_open,
        .close = scan_close,
        .io = {.write = scan_write, .read = scan_read, .sleep_ms = scan_sleep},
        .protocol = scan_protocol,
        .state = job_state,
        .uuid = s_slots[0].cfg.uuid,
    };
    set_scan_identity();
    bool dev = strcmp(MODE, "dev") == 0;
    if (dev) {
        ESP_LOGW(TAG, "MODE=dev: AirPrint jobs are converted but NOT printed, scans come from an emulated scanner");
        cfg->get_status = dev_get_status;
        cfg->job_open = dev_job_open;
        cfg->job_write = dev_job_write;
        cfg->job_sync = dev_job_sync;
        cfg->job_close = dev_job_close;
        cfg->job_cancel = NULL;
        cfg->http_handler = dev_http;
        if (fake_scanner_init(&s_fake_scanner, DEV_SCANNER_RATE) == 0) {
            s_scan_cfg.available = dev_scan_available;
        s_scan_cfg.protocol = NULL;     // the emulated scanner is a PIXMA
            s_scan_cfg.open = dev_scan_open;
            s_scan_cfg.close = dev_scan_close;
            s_scan_cfg.io = fake_scanner_io(&s_fake_scanner);
        }
    }
    scan_service_init(&s_scan_cfg);
    // live state for the web UI (GET /events)
    events_add_source("printers", airprint_printers_json, NULL);
    events_add_source("scan", scan_service_status_json, NULL);
    events_add_source("device", settings_json, NULL);
    if (airprint_start(cfg) != 0)
        return ESP_FAIL;
    s_nslots = 1;
    // the second USB printer (dev mode has one fake printer only)
    for (int i = 1; i < USB_PRINTER_SLOTS && !dev; i++) {
        if (airprint_add_printer(&s_slots[i].cfg) < 0)
            break;
        s_nslots++;
    }
    // http://<host>/ for Windows PCs where <host>.local does not resolve
    names_start(get_host, get_ip, NULL, 0, 0);
    if (events_start() != 0)
        return ESP_FAIL;
    const esp_timer_create_args_t rargs = {.callback = mdns_retry_cb, .name = "mdns_retry"};
    esp_timer_create(&rargs, &s_mdns_retry);
    esp_err_t err = start_mdns(hostname);
    // from now on a printer of another model changes what is announced; one
    // plugged in while this started is caught up here
    s_rename_lock = xSemaphoreCreateMutex();
    s_identity_lock = xSemaphoreCreateMutex();
    for (int i = 0; i < s_nslots; i++)
        s_slots[i].announced = !slot_visible(i);       // forces a fresh announcement if it differs
    airprint_esp_driver_changed();
    return err;
}
