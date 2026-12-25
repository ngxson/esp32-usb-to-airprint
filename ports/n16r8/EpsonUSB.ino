// App-only upgrade for ET-2400 USB 0.1.0 with a working XMC bootloader.
#include <WiFi.h>
#include <Preferences.h>
extern "C" {
#include "src/et_port.h"
#include "src/airprint_esp.h"
#include "src/print_job.h"
#include "src/status_led.h"
}

static char hostname[28];
static bool started, attempted;
extern "C" uint32_t last_usb_id(void);

extern "C" void status_led_identify(void) { Serial.println("[IPP] Server identification request received"); }

static void printerChanged(int slot, bool connected, const usb_printer_info_t *info)
{
    if (connected) {
        print_job_set_printer(slot, info);
        Serial.printf("[SCAN] Epson interface 0 OUT 01 IN 82: %s\n",usb_scanner_present()?"claimed":"unavailable");
        if (!info->supported) et_record("model",0,info->pid,0,0,0,0);
        Serial.printf("[USB] %04x:%04x %s %s | %s\n", info->vid, info->pid, info->manufacturer, info->product,
                      info->supported ? print_job_driver(slot)->id : "unsupported");
        Serial.printf("[USB] ID %s\n", info->device_id);
    } else {
        et_record("disconnect",0,0,0,0,0,0);
        Serial.println("[USB] disconnected");
    }
    airprint_esp_driver_changed();
}

static void jobChanged(bool busy) { Serial.println(busy ? "[IPP] active" : "[IPP] idle"); }

static void report()
{
    usb_printer_info_t info = {};
    Serial.printf("[WiFi] %s | AirPrint %s | heap %u\n", WiFi.localIP().toString().c_str(),
                  started ? "started" : "waiting", ESP.getFreeHeap());
    if (usb_printer_get_info(0, &info))
        Serial.printf("[USB] %04x:%04x %s %s\n", info.vid, info.pid, info.product,
                      info.supported ? print_job_driver(0)->id : "unsupported");
    else
        Serial.printf("[USB] No printer connection. Last USB ID %08lx (0 = no device since start).\n",
                      (unsigned long)last_usb_id());
}

void setup()
{
    Serial.begin(115200);
    delay(350);
    Serial.printf(
        "\nET-2400 USB / ngxson e81fdb9 / v3.2 Production | w = start recovery network | PSRAM %u | s = status, t = print a test page on Letter paper\n",
        ESP.getPsramSize());
    esp_err_t rc = usb_printer_start(printerChanged, print_job_accept);
    Serial.printf("[USB] host %s\n", esp_err_to_name(rc));
    if (rc != ESP_OK)
        return;
    snprintf(hostname, sizeof hostname, "et2400-%06x", (unsigned)((ESP.getEfuseMac() >> 24) & 0xffffff));
    et_init(hostname);
}

void loop()
{
    int command = Serial.available() ? Serial.read() : -1;
    bool online = et_poll(command);
    if (!attempted && online) {
        esp_err_t result = airprint_esp_start(hostname, jobChanged);
        attempted = true;
        started = result == ESP_OK;
        Serial.printf("[IPP] start %s | http://%s.local/\n", esp_err_to_name(result), hostname);
        report();
    }
    if (command == 's')
        report();
    if (command == 't' && !et_maintenance()) {
        usb_printer_info_t info = {};
        if (!usb_printer_get_info(0, &info) || !info.supported) {
            Serial.println("[USB] ET-2400 unavailable");
            report();
        } else {
            print_stats_t stats = {};
            esp_err_t result = print_job_test_page(0, false, et_dpi(), &stats);
            Serial.printf("[USB] test %s, %lu bytes\n", esp_err_to_name(result), (unsigned long)stats.bytes);
        }
    }
    delay(100);
}
