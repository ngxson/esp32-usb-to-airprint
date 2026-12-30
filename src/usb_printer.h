// USB host driver for up to USB_PRINTER_SLOTS printer-class devices
// (interface class 7) on the ESP32-S3 OTG port (several through a hub), plus
// the scanner function of a Canon device. Each printer has a slot (0, 1, 2):
// a device takes the first free slot and keeps it until it is unplugged.
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "freertos/FreeRTOS.h"

#define CANON_VID 0x04a9
#define USB_PRINTER_SLOTS 3

typedef struct {
    uint16_t vid, pid;
    char manufacturer[48];
    char product[48];
    char serial[48];
    char device_id[384];        // IEEE 1284 Device ID, e.g. "MFG:Canon;CMD:...;MDL:MG2500 series;..."
    bool bidirectional;         // has a bulk IN endpoint
    bool supported;             // a driver takes it (the accept callback): only then
                                // is its interface claimed and printed to
} usb_printer_info_t;

// Last status the printer reported on the back channel (IVEC GetStatusResponse)
typedef struct {
    bool valid;
    char state[24];             // "idle", "processing", ...
    char detail[48];            // e.g. "MarkerSupplyAttention"
    char data[240];             // Canon status fields, e.g. "BST:04;...;CIR:CL=000,BK=UK;..."
} usb_printer_status_t;

// Called from the USB client task on attach/detach of a printer-class device.
typedef void (*usb_printer_conn_cb_t)(int slot, bool connected, const usb_printer_info_t *info);
// Called from the USB client task before a new printer's interface is
// claimed (info has its ids, strings and IEEE 1284 ID): true = a driver takes it.
typedef bool (*usb_printer_accept_cb_t)(const usb_printer_info_t *info);

esp_err_t usb_printer_start(usb_printer_conn_cb_t cb, usb_printer_accept_cb_t accept);
bool usb_printer_connected(int slot);   // a printer (supported or not) is in the slot
bool usb_printer_get_info(int slot, usb_printer_info_t *out);
bool usb_printer_get_status(int slot, usb_printer_status_t *out);
bool usb_printer_job_active(int slot);  // a job (AirPrint or test page) holds the printer

// --- job I/O, one job at a time per slot, from a single task ----------------
// ESP_ERR_NOT_FINISHED: the printer is there but no USB host channel is free
// for it now (behind a hub, while another printer's job or a scan runs): try
// again later. Other errors: not connected, not supported, in use.
esp_err_t usb_printer_job_begin(int slot);
// Buffered write; blocks while the printer is busy (it NAKs until it has room).
// Fails if the device disappears or the job is cancelled.
esp_err_t usb_printer_write(int slot, const uint8_t *data, size_t len);
// Sends any buffered data and waits until the printer has accepted it.
esp_err_t usb_printer_flush(int slot);
// Waits until the back channel has delivered text containing `needle`.
// ESP_OK = found, ESP_ERR_TIMEOUT = not seen in time, ESP_ERR_NOT_SUPPORTED =
// the printer has no bulk IN endpoint.
esp_err_t usb_printer_wait_response(int slot, const char *needle, uint32_t timeout_ms);
// Ends the job and releases the device. failed: the caller's job failed.
// ESP_FAIL: the job's data did not all reach the printer; ESP_ERR_NOT_FINISHED:
// a cancel (usb_printer_cancel) cut it off. Either way, and when failed, the
// printer is reset (SOFT_RESET) before the device is released.
esp_err_t usb_printer_job_end(int slot, bool failed);

// Abort a running job from any task: stops pending transfers and makes the
// job's write/flush calls fail with ESP_ERR_INVALID_STATE.
void usb_printer_cancel(int slot);
// Printer class SOFT_RESET request (what Canon's driver sends on cancel).
esp_err_t usb_printer_soft_reset(int slot);
// Printer class GET_PORT_STATUS: bit 5 paper empty, bit 4 selected, bit 3 no error.
esp_err_t usb_printer_port_status(int slot, uint8_t *status);

// --- scanner: the device's vendor-specific interface (interface 0 on the
// MG2500), Canon's pixma protocol on its bulk endpoints. A scan holds the
// device like a print job: one or the other. The scanner is the first slot
// whose (Canon) device has one.
#define USB_SCAN_ERROR (-1)
#define USB_SCAN_TIMEOUT (-2)
#define USB_SCAN_MAX_READ 8192      // = PIXMA_READ_CHUNK

bool usb_scanner_present(void);
int usb_scanner_slot(void);             // its slot, -1 without a scanner
bool usb_scanner_active(void);
// ESP_ERR_NOT_FINISHED as usb_printer_job_begin
esp_err_t usb_scanner_begin(void);
// Synchronous bulk transfers: bytes transferred (0 = zero-length packet),
// USB_SCAN_TIMEOUT or USB_SCAN_ERROR. A read returns one USB transfer of up
// to len (<= USB_SCAN_MAX_READ) bytes.
int usb_scanner_write(const uint8_t *data, size_t len, uint32_t timeout_ms);
int usb_scanner_read(uint8_t *buf, size_t len, uint32_t timeout_ms);
void usb_scanner_end(void);
