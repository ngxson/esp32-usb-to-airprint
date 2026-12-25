#include "print_job.h"

#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "canon_bjl.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "nvs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"
#include "usb_printer.h"

static const char *TAG = "print_job";

#define PRINTER_NVS_NAMESPACE "printer"
#define PRINTER_NVS_DRIVER "driver"

#if CONFIG_PRINTER_RES_300
#define TEST_PAGE_DPI 300
#else
#define TEST_PAGE_DPI 600
#endif

static const printer_driver_t *s_configured_driver;
static bool s_configured_loaded;

static const printer_driver_t *configured_driver(void)
{
    if (!s_configured_loaded) {
        nvs_handle_t nvs;
        esp_err_t err = nvs_open(PRINTER_NVS_NAMESPACE, NVS_READONLY, &nvs);
        if (err == ESP_OK) {
            char id[64];
            size_t len = sizeof(id);
            if (nvs_get_str(nvs, PRINTER_NVS_DRIVER, id, &len) == ESP_OK) {
                s_configured_driver = printer_driver_find(id);
                if (!s_configured_driver)
                    ESP_LOGW(TAG, "saved printer driver \"%s\" is unavailable", id);
                else
                    ESP_LOGI(TAG, "using saved printer driver: %s (%s)",
                             s_configured_driver->id, s_configured_driver->make_model);
            }
            nvs_close(nvs);
        } else if (err == ESP_ERR_NVS_NOT_INITIALIZED) {
            // USB enumeration may race WiFi's NVS initialization; retry next call.
            s_configured_driver = printer_driver_find(CONFIG_PRINTER_DRIVER);
            return s_configured_driver ? s_configured_driver : printer_drivers[0];
        }
        s_configured_loaded = true;
    }
    if (!s_configured_driver) {
        s_configured_driver = printer_driver_find(CONFIG_PRINTER_DRIVER);
        if (!s_configured_driver) {
            ESP_LOGE(TAG, "no printer driver \"%s\", using \"%s\"", CONFIG_PRINTER_DRIVER, printer_drivers[0]->id);
            s_configured_driver = printer_drivers[0];
        }
    }
    return s_configured_driver;
}

static bool remember_driver(const printer_driver_t *d)
{
    nvs_handle_t nvs;
    esp_err_t err = nvs_open(PRINTER_NVS_NAMESPACE, NVS_READWRITE, &nvs);
    if (err == ESP_OK) {
        err = nvs_set_str(nvs, PRINTER_NVS_DRIVER, d->id);
        if (err == ESP_OK)
            err = nvs_commit(nvs);
        nvs_close(nvs);
    }
    if (err == ESP_ERR_NVS_NOT_INITIALIZED)
        return false;
    if (err != ESP_OK)
        ESP_LOGW(TAG, "cannot save printer driver %s: %s", d->id, esp_err_to_name(err));
    if (err == ESP_OK) {
        s_configured_driver = d;
        s_configured_loaded = true;
    }
    return err == ESP_OK;
}

const printer_driver_t *print_job_default_driver(void)
{
    const printer_driver_t *d = printer_driver_find(CONFIG_PRINTER_DRIVER);
    return d ? d : printer_drivers[0];
}

static bool slot_ok(int slot)
{
    return slot >= 0 && slot < USB_PRINTER_SLOTS;
}

// per slot: the driver of the last printer plugged in there, NULL if it had none
static const printer_driver_t *volatile s_attached[USB_PRINTER_SLOTS];
// that printer's name when no driver matched it, else ""
static char s_unknown[USB_PRINTER_SLOTS][100];

const printer_driver_t *print_job_driver(int slot)
{
    const printer_driver_t *d = slot_ok(slot) ? s_attached[slot] : NULL;
    return d ? d : slot == 0 ? configured_driver() : print_job_default_driver();
}

static const printer_driver_t *match_printer(const usb_printer_info_t *info)
{
    const printer_driver_t *d = printer_driver_match(info->vid, info->pid, info->device_id);
    // A failed class GET_DEVICE_ID can still leave us the standard iProduct.
    // Limit the fallback to an exact Epson model on Epson's USB vendor ID.
    if (!d && !info->device_id[0] && info->vid == 0x04b8) {
        const char *model = info->product;
        if (!strncasecmp(model, "EPSON ", 6))
            model += 6;
        if (!strcasecmp(model, "ET-2400 Series") || !strcasecmp(model, "ET-2400"))
            return printer_driver_find("epson-et2400");
    }
    return d;
}

bool print_job_accept(const usb_printer_info_t *info)
{
    return match_printer(info) != NULL;
}

bool print_job_set_printer(int slot, const usb_printer_info_t *info)
{
    if (!slot_ok(slot))
        return false;
    const printer_driver_t *before = print_job_driver(slot);
    const printer_driver_t *d = match_printer(info);
    // the status screen reads s_unknown while s_attached is NULL: fill it first
    if (d) {
        s_attached[slot] = d;
        if (slot == 0 && configured_driver() != d)
            remember_driver(d);
        s_unknown[slot][0] = 0;
    } else {
        snprintf(s_unknown[slot], sizeof(s_unknown[slot]), "%s%s%s", info->manufacturer,
                 info->manufacturer[0] ? " " : "", info->product[0] ? info->product : "USB printer");
        s_attached[slot] = NULL;
    }
    if (d)
        ESP_LOGI(TAG, "[%d] printer %04x:%04x: driver %s (%s)", slot, info->vid, info->pid, d->id, d->make_model);
    else
        ESP_LOGW(TAG, "[%d] printer %04x:%04x \"%s\" is not a model the firmware knows: not printed to", slot,
                 info->vid, info->pid, info->product);
    return print_job_driver(slot) != before;
}

const char *print_job_unknown_printer(int slot)
{
    if (!slot_ok(slot) || s_attached[slot] || !usb_printer_connected(slot))
        return "";
    return s_unknown[slot];
}

int print_job_default_dpi(int slot)
{
    const printer_driver_t *d = print_job_driver(slot);
    return printer_driver_has_dpi(d, TEST_PAGE_DPI) ? TEST_PAGE_DPI : d->resolutions[0];
}

// Canon's driver waits for each IVEC response; Gutenprint does not wait at
// all. Wait a bit, but carry on either way. The end of the job is answered
// once the page is out (which keeps the job "processing" until then), by a
// printer that answered the start of the job: one that did not (a model whose
// back channel we do not know) is not waited for for minutes. what NULL:
// only flush.
int print_job_sync(int slot, const char *what)
{
    static bool s_start_answered[USB_PRINTER_SLOTS];
    if (!slot_ok(slot) || usb_printer_flush(slot) != ESP_OK)
        return -1;
    if (!what)
        return 0;
    bool end = strcmp(what, "EndJob") == 0;
    uint32_t timeout = !end ? 5000 : s_start_answered[slot] ? 180000 : 5000;
    esp_err_t err = usb_printer_wait_response(slot, what, timeout);
    if (strcmp(what, "StartJob") == 0)
        s_start_answered[slot] = err == ESP_OK;
    if (err == ESP_OK)
        ESP_LOGI(TAG, "[%d] %s acknowledged", slot, what);
    else if (err == ESP_ERR_TIMEOUT)
        ESP_LOGW(TAG, "[%d] no %s reply within %lu ms, continuing", slot, what, (unsigned long)timeout);
    else if (err != ESP_ERR_NOT_SUPPORTED)
        return -1;
    return 0;
}

typedef struct {
    int slot;
    bool dry_run;
    uint32_t crc, bytes;
} test_out_t;

static int test_write(void *ctx, const uint8_t *data, size_t len)
{
    test_out_t *o = ctx;
    o->bytes += len;
    if (o->dry_run) {
        o->crc = bjl_crc32(o->crc, data, len);
        return 0;
    }
    return usb_printer_write(o->slot, data, len) == ESP_OK ? 0 : -1;
}

static int test_sync(void *ctx, const char *what)
{
    return print_job_sync(((test_out_t *)ctx)->slot, what);
}

static void test_progress(void *ctx, int line, int lines)
{
    vTaskDelay(1);      // let the idle task run (task watchdog)
    if (line % 1024 == 0)
        ESP_LOGI(TAG, "line %d/%d, %lu bytes", line, lines, (unsigned long)((test_out_t *)ctx)->bytes);
}

// "MDL:MG2500 series;" from the IEEE 1284 ID, else the USB product string
static void printer_label(int slot, char *out, size_t n)
{
    usb_printer_info_t info;
    if (!usb_printer_get_info(slot, &info)) {
        snprintf(out, n, "PRINTER: ?");
        return;
    }
    const char *mdl = strstr(info.device_id, "MDL:");
    char model[sizeof(info.product)] = "";
    if (mdl) {
        mdl += 4;
        size_t i = 0;
        while (mdl[i] && mdl[i] != ';' && i < sizeof(model) - 1) {
            model[i] = mdl[i];
            i++;
        }
        model[i] = 0;
    } else {
        snprintf(model, sizeof(model), "%s", info.product);
    }
    snprintf(out, n, "PRINTER: %s %04X:%04X", model, info.vid, info.pid);
}

esp_err_t print_job_test_page(int slot, bool dry_run, int dpi, print_stats_t *stats)
{
    const printer_driver_t *d = print_job_driver(slot);
    int64_t t0 = esp_timer_get_time();
    memset(stats, 0, sizeof(*stats));
    if (!d->test_page)
        return ESP_ERR_NOT_SUPPORTED;
    esp_err_t err;
    if (!dry_run && (err = usb_printer_job_begin(slot)) != ESP_OK) {
        ESP_LOGE(TAG, "printer not ready: %s", esp_err_to_name(err));
        return err;
    }
    char label[80];
    if (dry_run)
        snprintf(label, sizeof(label), "DRY RUN");      // = TESTPAGE_DRYRUN_INFO, as the host harness
    else
        printer_label(slot, label, sizeof(label));
    ESP_LOGI(TAG, "[%d] %s: %s test page at %d dpi, free heap %lu", slot, dry_run ? "dry run" : "printing", d->id, dpi,
             (unsigned long)esp_get_free_heap_size());
    test_out_t out = {.slot = slot, .dry_run = dry_run};
    printer_io_t io = {.write = test_write, .sync = dry_run ? NULL : test_sync, .progress = test_progress, .ctx = &out};
    err = d->test_page(d, &io, dpi, label) == 0 ? ESP_OK : ESP_FAIL;
    if (!dry_run) {
        // resets the printer after a failure, before releasing it
        esp_err_t end = usb_printer_job_end(slot, err != ESP_OK);
        if (end != ESP_OK && err == ESP_OK) {
            ESP_LOGW(TAG, "the end of the test page did not reach the printer: %s", esp_err_to_name(end));
            err = end;
        }
    }
    stats->bytes = out.bytes;
    stats->crc32 = out.crc;
    stats->ms = (uint32_t)((esp_timer_get_time() - t0) / 1000);
    return err;
}
