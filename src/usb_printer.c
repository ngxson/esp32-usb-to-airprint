// USB printer class host driver: up to USB_PRINTER_SLOTS printers at once
// (behind a hub), each in its own slot.
//
// Tasks:
//   usb_lib     - runs usb_host_lib_handle_events()
//   usb_client  - runs usb_host_client_handle_events(); opens/claims/tears
//                 down the printers and executes all transfer callbacks
// A print job runs in its own task and talks to its printer through
// usb_printer_write()/flush()/wait_response(). A scan uses a Canon device's
// vendor interface through usb_scanner_*(); it holds that device like a job.
//
// Host channels: the ESP32-S3 has 8, one per open pipe: every attached
// device's EP0, every endpoint of a claimed interface, and 2 for a hub. A
// printer plugged in directly keeps its interfaces claimed (as it always
// did). Behind a hub ("lazy" slots) an interface is only claimed for the
// time of a job or a scan, so three idle printers hold 2 + 3 channels and a
// job 2 more (a Canon scan 3). A job that finds no channel left is told to
// try again (ESP_ERR_NOT_FINISHED): with three printers, one prints at a time.
#include "usb_printer.h"

#include <stdatomic.h>
#include <string.h>

#include "esp_check.h"
#include "esp_log.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "usb/usb_helpers.h"
#include "usb/usb_host.h"

static const char *TAG = "usb_printer";

#define CANON_VID 0x04a9
#define OUT_XFER_SIZE 4096      // two per printer: one filling while one is sent (internal DMA RAM)
#define OUT_XFER_COUNT 2
#define IN_XFER_SIZE 512        // multiple of the 64-byte full-speed MPS
#define CTRL_XFER_SIZE (sizeof(usb_setup_packet_t) + 1024)
#define RESP_BUF_SIZE 2048
#define MSG_BUF_SIZE 4096       // reassembly of one XML reply (status is ~1 KB)
#define IN_POLL_IDLE_MS 2000    // back-channel poll interval; every read returns
#define IN_POLL_JOB_MS 250      // a fresh ~1 KB status, so don't read back-to-back
#define OUT_STALL_LIMIT_MS 120000   // a printer taking no data this long, without reporting
                                    // paper out or an error, ends the job
#define CTRL_TIMEOUT_MS 5000    // behind a hub a busy printer can be slow on EP0
#define IDLE_STATUS_MS 3000     // behind a hub: how long a Canon stays claimed after it is
                                // plugged in, to read its status once

#define SCAN_OUT_SIZE 4224      // largest scanner command: gamma table, 16 + 2056 bytes
#define SCAN_IN_SIZE USB_SCAN_MAX_READ

#define USB_CLASS_PRINTER 0x07
#define USB_CLASS_VENDOR 0xff
#define PRN_REQ_GET_DEVICE_ID 0
#define PRN_REQ_GET_PORT_STATUS 1
#define PRN_REQ_SOFT_RESET 2

// shared by the slots
static struct {
    usb_host_client_handle_t client;
    TaskHandle_t client_task;
    usb_printer_conn_cb_t conn_cb;
    usb_printer_accept_cb_t accept_cb;
    // new devices not looked at yet: several devices behind a hub can arrive
    // between two looks, and they wait while every slot is taken
    uint8_t pending[16];
    uint8_t npending;
} s_host;

typedef struct {
    int slot;
    SemaphoreHandle_t lock;             // protects resp buffer and info

    // device (owned by the client task)
    volatile bool gone;
    bool teardown;                      // gone: waiting for the job and transfers to finish
    bool supported;                     // a driver takes it: interface claimed, transfers allocated
    volatile bool connected;
    usb_device_handle_t dev;
    uint8_t intf, alt, ep_out, ep_in;
    volatile bool claimed;              // the printer interface (its endpoints hold host channels)
    bool lazy;                          // behind a hub: claimed for a job or a scan only
    bool toggle_dirty;                  // released since the device was configured: its data
                                        // toggles are not where a new pipe starts (DATA0)
    TickType_t hold_until;              // lazy: an idle claim is kept until then (status read)
    SemaphoreHandle_t claim_mutex;      // claiming for a job against the idle release
    usb_printer_info_t info;

    // transfers
    usb_transfer_t *out[OUT_XFER_COUNT];
    usb_transfer_t *in;
    usb_transfer_t *ctrl;
    QueueHandle_t out_free;             // OUT transfers not in flight
    usb_transfer_t *fill;               // OUT transfer being filled by the job
    atomic_int out_inflight;            // OUT transfers submitted, not completed
    volatile bool in_inflight;
    bool in_stopped;                    // IN endpoint failed, stop polling
    bool no_port_status;                // GET_PORT_STATUS stalled: not asked again (TP732H)
    TickType_t in_last;                 // when the last IN read completed
    volatile bool ctrl_done;
    volatile bool ctrl_inflight;        // submitted, callback not seen yet (also after a timeout)
    SemaphoreHandle_t ctrl_sem;
    SemaphoreHandle_t ctrl_mutex;

    // scanner interface
    uint8_t scan_intf, scan_ep_out, scan_ep_in;
    uint16_t scan_mps;                  // bulk IN max packet size: reads are multiples of it
    bool scan_avail;                    // the device has a usable scanner interface
    bool scan_claimed;
    bool scan_toggle_dirty;
    volatile bool scan_active;
    bool scan_stuck;                    // a transfer never came back: no more scanning
    usb_transfer_t *scan_out, *scan_in;
    SemaphoreHandle_t scan_out_sem, scan_in_sem;

    // job state
    volatile bool job_active;           // a print job or a scan holds the device
    volatile bool cancel;
    volatile bool stalled;              // the printer took no data for OUT_STALL_LIMIT_MS: the job gave up
    volatile usb_transfer_status_t out_status;  // first failed OUT status in the job
    volatile usb_transfer_status_t out_failed;  // a failed OUT status not yet recovered (pipe halted)
    volatile TickType_t out_progress;   // when an OUT transfer last completed
    bool back_channel;                  // the printer answers on bulk IN (Canon IVEC)

    char resp[RESP_BUF_SIZE];           // non-status replies, one line each
    size_t resp_len;
    char msg[MSG_BUF_SIZE];             // XML reply being reassembled (client task)
    size_t msg_len;
    char last_status[320];              // last logged status summary
    usb_printer_status_t status;        // parsed GetStatusResponse (under lock)
} printer_t;

static printer_t s_slot[USB_PRINTER_SLOTS];

static printer_t *slot_of(int slot)
{
    return (slot >= 0 && slot < USB_PRINTER_SLOTS) ? &s_slot[slot] : NULL;
}

// ---------------------------------------------------------------------------
// transfer callbacks (run in the client task)

static void out_cb(usb_transfer_t *xfer)
{
    printer_t *p = xfer->context;
    if (xfer->status == USB_TRANSFER_STATUS_COMPLETED) {
        p->out_progress = xTaskGetTickCount();
    } else {
        // ESP-IDF halts the pipe on an error: recovered at the end of the job
        if (xfer->status != USB_TRANSFER_STATUS_CANCELED)
            p->out_failed = xfer->status;
        if (p->out_status == USB_TRANSFER_STATUS_COMPLETED) {
            p->out_status = xfer->status;
            ESP_LOGW(TAG, "[%d] bulk OUT failed, status %d (%d bytes in this transfer)", p->slot, xfer->status,
                     xfer->num_bytes);
        }
    }
    atomic_fetch_sub(&p->out_inflight, 1);
    xQueueSend(p->out_free, &xfer, 0);
}

static void in_submit(printer_t *p)
{
    if (p->gone || !p->ep_in || !p->in || !p->back_channel || p->in_inflight || p->in_stopped || !p->claimed)
        return;
    // behind a hub the interface is given back once idle: no new read then
    if (p->lazy && !p->job_active && (int32_t)(xTaskGetTickCount() - p->hold_until) >= 0)
        return;
    p->in->num_bytes = IN_XFER_SIZE;
    p->in_inflight = true;
    if (usb_host_transfer_submit(p->in) != ESP_OK)
        p->in_inflight = false;
}

// copies the text of <tag>...</tag> (first occurrence) into out
static void xml_value(const char *msg, const char *tag, char *out, size_t n)
{
    out[0] = 0;
    const char *p = strstr(msg, tag);
    if (!p)
        return;
    p += strlen(tag);
    size_t i = 0;
    while (p[i] && p[i] != '<' && p[i] != ']' && i < n - 1) {
        out[i] = p[i];
        i++;
    }
    out[i] = 0;
}

static void resp_append(printer_t *p, const char *line)
{
    size_t n = strlen(line);
    xSemaphoreTake(p->lock, portMAX_DELAY);
    if (p->resp_len + n + 1 >= RESP_BUF_SIZE)     // full: drop the history
        p->resp_len = 0;
    memcpy(p->resp + p->resp_len, line, n);
    p->resp_len += n;
    p->resp[p->resp_len++] = '\n';
    p->resp[p->resp_len] = 0;
    xSemaphoreGive(p->lock);
}

// One complete IVEC reply. Status replies are only logged when they change;
// everything else (StartJobResponse, ...) is logged and kept for
// usb_printer_wait_response().
static void handle_reply(printer_t *p, const char *msg)
{
    char op[48], resp[24], detail[64];
    xml_value(msg, "<ivec:operation>", op, sizeof(op));
    xml_value(msg, "<ivec:response>", resp, sizeof(resp));
    xml_value(msg, "<ivec:response_detail>", detail, sizeof(detail));
    if (strcmp(op, "GetStatusResponse") == 0) {
        char status[24], sdetail[48], data[240], summary[sizeof(p->last_status)];
        xml_value(msg, "<ivec:status>", status, sizeof(status));
        xml_value(msg, "<ivec:status_detail>", sdetail, sizeof(sdetail));
        xml_value(msg, "<![CDATA[", data, sizeof(data));
        snprintf(summary, sizeof(summary), "%s (%s) %s", status, sdetail[0] ? sdetail : "-", data);
        xSemaphoreTake(p->lock, portMAX_DELAY);
        p->status.valid = true;
        snprintf(p->status.state, sizeof(p->status.state), "%s", status);
        snprintf(p->status.detail, sizeof(p->status.detail), "%s", sdetail);
        snprintf(p->status.data, sizeof(p->status.data), "%s", data);
        xSemaphoreGive(p->lock);
        if (strcmp(summary, p->last_status) != 0) {
            strcpy(p->last_status, summary);
            ESP_LOGI(TAG, "[%d] printer status: %s", p->slot, summary);
        }
        return;
    }
    char line[160];
    snprintf(line, sizeof(line), "%s %s %s", op[0] ? op : "?", resp, detail);
    ESP_LOGI(TAG, "[%d] printer reply: %s", p->slot, line);
    resp_append(p, line);
}

static void in_cb(usb_transfer_t *xfer)
{
    printer_t *p = xfer->context;
    p->in_inflight = false;
    p->in_last = xTaskGetTickCount();
    if (xfer->status == USB_TRANSFER_STATUS_COMPLETED && xfer->actual_num_bytes > 0) {
        size_t n = xfer->actual_num_bytes;
        if (p->msg_len + n >= MSG_BUF_SIZE) {
            ESP_LOGW(TAG, "back-channel message too long, dropped");
            p->msg_len = 0;
        }
        memcpy(p->msg + p->msg_len, xfer->data_buffer, n);
        p->msg_len += n;
        p->msg[p->msg_len] = 0;
        char *end;
        while ((end = strstr(p->msg, "</cmd>")) != NULL) {
            end += strlen("</cmd>");
            char saved = *end;
            *end = 0;
            handle_reply(p, p->msg);
            *end = saved;
            size_t used = end - p->msg;
            memmove(p->msg, end, p->msg_len - used + 1);
            p->msg_len -= used;
        }
        // skip whitespace between replies
        while (p->msg_len && (p->msg[0] == '\r' || p->msg[0] == '\n' || p->msg[0] == ' ')) {
            memmove(p->msg, p->msg + 1, p->msg_len--);
        }
        if (p->msg_len)
            in_submit(p);        // rest of a reply is still pending
    } else if (xfer->status != USB_TRANSFER_STATUS_COMPLETED && xfer->status != USB_TRANSFER_STATUS_CANCELED &&
               xfer->status != USB_TRANSFER_STATUS_NO_DEVICE) {
        ESP_LOGW(TAG, "bulk IN failed (status %d), back channel disabled", xfer->status);
        p->in_stopped = true;
    }
}

static void ctrl_cb(usb_transfer_t *xfer)
{
    printer_t *p = xfer->context;
    p->ctrl_done = true;
    p->ctrl_inflight = false;
    xSemaphoreGive(p->ctrl_sem);
}

// Synchronous control transfer. Callable from any task: from the client task
// it pumps client events itself, since that is where the callback runs.
static esp_err_t ctrl_request(printer_t *p, uint8_t bmRequestType, uint8_t bRequest, uint16_t wValue, uint16_t wIndex,
                              uint16_t wLength, uint8_t *data, size_t *actual)
{
    if (!p->dev || p->gone || !p->ctrl)
        return ESP_ERR_INVALID_STATE;
    if (wLength > CTRL_XFER_SIZE - sizeof(usb_setup_packet_t))
        return ESP_ERR_INVALID_SIZE;
    xSemaphoreTake(p->ctrl_mutex, portMAX_DELAY);
    // the slot may have been torn down while this task waited; and a request
    // that timed out may still be on EP0: its late completion must not be
    // taken for this one's
    if (!p->dev || p->gone || !p->ctrl || p->ctrl_inflight) {
        xSemaphoreGive(p->ctrl_mutex);
        return p->ctrl_inflight ? ESP_ERR_TIMEOUT : ESP_ERR_INVALID_STATE;
    }
    usb_setup_packet_t *setup = (usb_setup_packet_t *)p->ctrl->data_buffer;
    setup->bmRequestType = bmRequestType;
    setup->bRequest = bRequest;
    setup->wValue = wValue;
    setup->wIndex = wIndex;
    setup->wLength = wLength;
    if (!(bmRequestType & USB_BM_REQUEST_TYPE_DIR_IN) && wLength && data)
        memcpy(p->ctrl->data_buffer + sizeof(usb_setup_packet_t), data, wLength);
    p->ctrl->num_bytes = sizeof(usb_setup_packet_t) + wLength;
    p->ctrl->device_handle = p->dev;
    p->ctrl->bEndpointAddress = 0;
    p->ctrl_done = false;
    xSemaphoreTake(p->ctrl_sem, 0);

    p->ctrl_inflight = true;
    esp_err_t err = usb_host_transfer_submit_control(s_host.client, p->ctrl);
    if (err != ESP_OK)
        p->ctrl_inflight = false;
    if (err == ESP_OK) {
        bool in_client = xTaskGetCurrentTaskHandle() == s_host.client_task;
        TickType_t start = xTaskGetTickCount();
        while (!p->ctrl_done && xTaskGetTickCount() - start < pdMS_TO_TICKS(CTRL_TIMEOUT_MS)) {
            if (in_client)
                usb_host_client_handle_events(s_host.client, pdMS_TO_TICKS(10));
            else
                xSemaphoreTake(p->ctrl_sem, pdMS_TO_TICKS(100));
        }
        if (!p->ctrl_done)
            err = ESP_ERR_TIMEOUT;
        else if (p->ctrl->status == USB_TRANSFER_STATUS_STALL)
            err = ESP_ERR_NOT_SUPPORTED;    // the device refuses this request
        else if (p->ctrl->status != USB_TRANSFER_STATUS_COMPLETED)
            err = ESP_FAIL;
    }
    if (err == ESP_OK && (bmRequestType & USB_BM_REQUEST_TYPE_DIR_IN) && data) {
        size_t n = p->ctrl->actual_num_bytes - sizeof(usb_setup_packet_t);
        if (n > wLength)
            n = wLength;
        memcpy(data, p->ctrl->data_buffer + sizeof(usb_setup_packet_t), n);
        if (actual)
            *actual = n;
    }
    xSemaphoreGive(p->ctrl_mutex);
    return err;
}

// ---------------------------------------------------------------------------
// attach / detach (client task)

static void str_desc_ascii(const usb_str_desc_t *d, char *out, size_t out_len)
{
    size_t j = 0;
    if (d && d->bLength >= 2) {
        for (size_t i = 0; i < (size_t)(d->bLength - 2) / 2 && j < out_len - 1; i++) {
            uint16_t ch = d->wData[i];
            out[j++] = (ch >= 0x20 && ch < 0x7f) ? (char)ch : '?';
        }
    }
    out[j] = 0;
}

static void free_scan_transfers(printer_t *p)
{
    if (p->scan_out)
        usb_host_transfer_free(p->scan_out);
    if (p->scan_in)
        usb_host_transfer_free(p->scan_in);
    p->scan_out = p->scan_in = NULL;
}

static void release_device(printer_t *p)
{
    if (p->claimed)
        usb_host_interface_release(s_host.client, p->dev, p->intf);
    p->claimed = false;
    if (!p->scan_stuck)
        free_scan_transfers(p);
    if (p->scan_claimed)
        usb_host_interface_release(s_host.client, p->dev, p->scan_intf);
    p->scan_claimed = false;
    p->scan_avail = false;
    p->scan_ep_in = p->scan_ep_out = 0;
    for (int i = 0; i < OUT_XFER_COUNT; i++) {
        if (p->out[i])
            usb_host_transfer_free(p->out[i]);
        p->out[i] = NULL;
    }
    if (p->in)
        usb_host_transfer_free(p->in);
    if (p->ctrl)
        usb_host_transfer_free(p->ctrl);
    p->in = p->ctrl = NULL;
    xQueueReset(p->out_free);
    if (p->dev)
        usb_host_device_close(s_host.client, p->dev);
    p->dev = NULL;
    p->ep_in = p->ep_out = 0;
}

// Ranks printer-class protocols: 2 = bidirectional (preferred), 1 =
// unidirectional, 3 = IEEE 1284.4 (packetized, we only use it as a plain
// OUT pipe).
static int proto_rank(int proto)
{
    return proto == 2 ? 3 : proto == 1 ? 2 : proto == 3 ? 1 : 0;
}

// Finds the printer-class interface, preferring the bidirectional protocol.
static bool find_printer_interface(printer_t *p, const usb_config_desc_t *cfg)
{
    int offset = 0, best_rank = -1;
    uint8_t cur_intf = 0, cur_alt = 0, cur_out = 0, cur_in = 0;
    bool in_printer = false;
    const usb_standard_desc_t *d = (const usb_standard_desc_t *)cfg;

    // commits the interface collected so far if it beats the current best
    #define COMMIT()                                                                        \
        do {                                                                                \
            if (in_printer && cur_out && proto_rank(cur_proto) > best_rank) {               \
                best_rank = proto_rank(cur_proto);                                          \
                p->intf = cur_intf;                                                        \
                p->alt = cur_alt;                                                          \
                p->ep_out = cur_out;                                                       \
                p->ep_in = cur_proto == 2 ? cur_in : 0;                                    \
            }                                                                               \
        } while (0)

    int cur_proto = 0;
    while ((d = usb_parse_next_descriptor(d, cfg->wTotalLength, &offset)) != NULL) {
        if (d->bDescriptorType == USB_B_DESCRIPTOR_TYPE_INTERFACE) {
            COMMIT();
            const usb_intf_desc_t *intf = (const usb_intf_desc_t *)d;
            in_printer = intf->bInterfaceClass == USB_CLASS_PRINTER && intf->bInterfaceSubClass == 1;
            cur_intf = intf->bInterfaceNumber;
            cur_alt = intf->bAlternateSetting;
            cur_proto = intf->bInterfaceProtocol;
            cur_out = cur_in = 0;
        } else if (in_printer && d->bDescriptorType == USB_B_DESCRIPTOR_TYPE_ENDPOINT) {
            const usb_ep_desc_t *ep = (const usb_ep_desc_t *)d;
            if ((ep->bmAttributes & USB_BM_ATTRIBUTES_XFERTYPE_MASK) == USB_BM_ATTRIBUTES_XFER_BULK) {
                if (ep->bEndpointAddress & USB_B_ENDPOINT_ADDRESS_EP_DIR_MASK)
                    cur_in = ep->bEndpointAddress;
                else
                    cur_out = ep->bEndpointAddress;
            }
        }
    }
    COMMIT();
    #undef COMMIT
    return best_rank >= 0;
}

// Logs every interface and endpoint (useful when a new device shows up).
static void log_interfaces(const usb_config_desc_t *cfg)
{
    int offset = 0;
    const usb_standard_desc_t *d = (const usb_standard_desc_t *)cfg;
    while ((d = usb_parse_next_descriptor(d, cfg->wTotalLength, &offset)) != NULL) {
        if (d->bDescriptorType == USB_B_DESCRIPTOR_TYPE_INTERFACE) {
            const usb_intf_desc_t *i = (const usb_intf_desc_t *)d;
            ESP_LOGI(TAG, "  interface %d alt %d: class %02x/%02x/%02x", i->bInterfaceNumber, i->bAlternateSetting,
                     i->bInterfaceClass, i->bInterfaceSubClass, i->bInterfaceProtocol);
        } else if (d->bDescriptorType == USB_B_DESCRIPTOR_TYPE_ENDPOINT) {
            const usb_ep_desc_t *ep = (const usb_ep_desc_t *)d;
            static const char *const types[] = {"control", "isoc", "bulk", "interrupt"};
            ESP_LOGI(TAG, "    endpoint 0x%02x %s, max packet %d", ep->bEndpointAddress,
                     types[ep->bmAttributes & USB_BM_ATTRIBUTES_XFERTYPE_MASK], ep->wMaxPacketSize & 0x7ff);
        }
    }
}

// The scanner function: a vendor-specific interface with a bulk IN and a
// bulk OUT endpoint (SANE's pixma backend uses interface 0 of the MG2500).
static bool find_scanner_interface(printer_t *p, const usb_config_desc_t *cfg)
{
    int offset = 0;
    const usb_standard_desc_t *d = (const usb_standard_desc_t *)cfg;
    bool cand = false, found = false;
    uint8_t intf = 0, in = 0, out = 0;
    uint16_t mps = 0;
    for (;;) {
        d = usb_parse_next_descriptor(d, cfg->wTotalLength, &offset);
        if (!d || d->bDescriptorType == USB_B_DESCRIPTOR_TYPE_INTERFACE) {
            if (cand && in && out && !found) {
                found = true;
                p->scan_intf = intf;
                p->scan_ep_in = in;
                p->scan_ep_out = out;
                p->scan_mps = mps;
            }
            if (!d)
                break;
            const usb_intf_desc_t *i = (const usb_intf_desc_t *)d;
            cand = i->bInterfaceClass == USB_CLASS_VENDOR && i->bAlternateSetting == 0 &&
                   i->bInterfaceNumber != p->intf;
            intf = i->bInterfaceNumber;
            in = out = 0;
        } else if (cand && d->bDescriptorType == USB_B_DESCRIPTOR_TYPE_ENDPOINT) {
            const usb_ep_desc_t *ep = (const usb_ep_desc_t *)d;
            if ((ep->bmAttributes & USB_BM_ATTRIBUTES_XFERTYPE_MASK) != USB_BM_ATTRIBUTES_XFER_BULK)
                continue;
            if (ep->bEndpointAddress & USB_B_ENDPOINT_ADDRESS_EP_DIR_MASK) {
                in = ep->bEndpointAddress;
                mps = ep->wMaxPacketSize & 0x7ff;
            } else {
                out = ep->bEndpointAddress;
            }
        }
    }
    return found && p->scan_mps > 0;
}

// Looks at a new device in a free slot. Returns false when it is not a
// printer (the slot stays free). A printer no driver takes keeps its slot
// (it is shown as unsupported) but nothing beyond EP0 is claimed.
static bool open_device(printer_t *p, uint8_t addr)
{
    ESP_LOGI(TAG, "[%d] new USB device at address %d", p->slot, addr);
    if (usb_host_device_open(s_host.client, addr, &p->dev) != ESP_OK) {
        p->dev = NULL;
        return false;
    }
    const usb_device_desc_t *dd;
    const usb_config_desc_t *cfg;
    usb_device_info_t di;
    usb_host_get_device_descriptor(p->dev, &dd);
    usb_host_get_active_config_descriptor(p->dev, &cfg);
    usb_host_device_info(p->dev, &di);

    usb_printer_info_t info = {.vid = dd->idVendor, .pid = dd->idProduct};
    str_desc_ascii(di.str_desc_manufacturer, info.manufacturer, sizeof(info.manufacturer));
    str_desc_ascii(di.str_desc_product, info.product, sizeof(info.product));
    str_desc_ascii(di.str_desc_serial_num, info.serial, sizeof(info.serial));
    ESP_LOGI(TAG, "%04x:%04x \"%s\" \"%s\" serial \"%s\"", info.vid, info.pid, info.manufacturer, info.product,
             info.serial);

    if (!find_printer_interface(p, cfg)) {
        ESP_LOGW(TAG, "not a printer (no printer-class interface with a bulk OUT endpoint), ignoring");
        usb_host_device_close(s_host.client, p->dev);
        p->dev = NULL;
        return false;
    }
    info.bidirectional = p->ep_in != 0;
    // behind a hub the host channels are shared with the hub and the other
    // printers: interfaces are claimed for a job only
    p->lazy = di.parent.dev_hdl != NULL;
    p->hold_until = xTaskGetTickCount();
    p->claimed = p->scan_claimed = p->scan_avail = false;
    p->toggle_dirty = p->scan_toggle_dirty = false;
    log_interfaces(cfg);
    ESP_LOGI(TAG, "printer interface %d alt %d, bulk OUT 0x%02x, bulk IN 0x%02x", p->intf, p->alt, p->ep_out,
             p->ep_in);

    esp_err_t err = usb_host_transfer_alloc(CTRL_XFER_SIZE, 0, &p->ctrl);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "setup failed: %s", esp_err_to_name(err));
        release_device(p);
        return false;
    }
    p->ctrl->callback = ctrl_cb;
    p->ctrl->context = p;

    p->no_port_status = false;
    // IEEE 1284 Device ID: 2-byte big-endian length (including itself) + text.
    // EP0 needs no claim, so this comes before deciding to take the printer.
    static uint8_t idbuf[1024];
    size_t got = 0;
    uint8_t req = USB_BM_REQUEST_TYPE_DIR_IN | USB_BM_REQUEST_TYPE_TYPE_CLASS | USB_BM_REQUEST_TYPE_RECIP_INTERFACE;
    if (ctrl_request(p, req, PRN_REQ_GET_DEVICE_ID, cfg->bConfigurationValue - 1, (p->intf << 8) | p->alt,
                     sizeof(idbuf) - 1, idbuf, &got) == ESP_OK && got > 2) {
        size_t len = ((size_t)idbuf[0] << 8 | idbuf[1]);
        if (len < 2 || len > got)
            len = got;
        len -= 2;
        if (len >= sizeof(info.device_id))
            len = sizeof(info.device_id) - 1;
        memcpy(info.device_id, idbuf + 2, len);
        info.device_id[len] = 0;
        ESP_LOGI(TAG, "IEEE 1284 ID: %s", info.device_id);
    } else {
        ESP_LOGW(TAG, "GET_DEVICE_ID failed");
    }

    info.supported = !s_host.accept_cb || s_host.accept_cb(&info);
    if (info.supported) {
        for (int i = 0; i < OUT_XFER_COUNT && err == ESP_OK; i++)
            err = usb_host_transfer_alloc(OUT_XFER_SIZE, 0, &p->out[i]);
        // only Canon's printers answer on the back channel (IVEC status); a
        // read posted to another maker's printer (Brother, HP) never
        // completes and keeps polling the bus that the page data shares
        p->back_channel = info.vid == CANON_VID && p->ep_in;
        if (err == ESP_OK && p->back_channel)
            err = usb_host_transfer_alloc(IN_XFER_SIZE, 0, &p->in);
        if (err == ESP_OK && !p->lazy) {
            err = usb_host_interface_claim(s_host.client, p->dev, p->intf, p->alt);
            p->claimed = err == ESP_OK;
        } else if (err == ESP_OK && p->back_channel) {
            // behind a hub: claimed now only to read the printer's status once
            // (ink levels), given back a moment later; no channel free: no status
            p->claimed = usb_host_interface_claim(s_host.client, p->dev, p->intf, p->alt) == ESP_OK;
            p->hold_until = xTaskGetTickCount() + pdMS_TO_TICKS(IDLE_STATUS_MS);
        }
        if (err != ESP_OK) {
            // out of memory or of host channels: shown, not printed to
            ESP_LOGE(TAG, "[%d] cannot take the printer: %s", p->slot, esp_err_to_name(err));
            for (int i = 0; i < OUT_XFER_COUNT; i++) {
                if (p->out[i])
                    usb_host_transfer_free(p->out[i]);
                p->out[i] = NULL;
            }
            if (p->in)
                usb_host_transfer_free(p->in);
            p->in = NULL;
            info.supported = false;
        }
    } else {
        ESP_LOGW(TAG, "[%d] no driver for this printer: interface not claimed", p->slot);
    }

    if (info.supported) {
        p->scan_stuck = false;
        p->out_failed = USB_TRANSFER_STATUS_COMPLETED;
        if (p->lazy)
            ESP_LOGI(TAG, "[%d] behind a hub: its interfaces are claimed for a job only", p->slot);
        // only Canon's vendor interface speaks the pixma protocol: claiming another
        // maker's (HP's ff/cc/00 scan interface) would cost USB host channels (8 in all)
        if (info.vid == CANON_VID && find_scanner_interface(p, cfg)) {
            err = p->lazy ? ESP_OK : usb_host_interface_claim(s_host.client, p->dev, p->scan_intf, 0);
            p->scan_claimed = !p->lazy && err == ESP_OK;
            p->scan_avail = err == ESP_OK;
            if (p->scan_avail)
                ESP_LOGI(TAG, "scanner interface %d, bulk OUT 0x%02x, bulk IN 0x%02x (max packet %d)", p->scan_intf,
                         p->scan_ep_out, p->scan_ep_in, p->scan_mps);
            else
                ESP_LOGW(TAG, "cannot claim scanner interface %d: %s", p->scan_intf, esp_err_to_name(err));
        } else {
            ESP_LOGI(TAG, "no scanner interface");
        }
        for (int i = 0; i < OUT_XFER_COUNT; i++) {
            p->out[i]->device_handle = p->dev;
            p->out[i]->bEndpointAddress = p->ep_out;
            p->out[i]->callback = out_cb;
            p->out[i]->context = p;
            xQueueSend(p->out_free, &p->out[i], 0);
        }
        if (p->in) {
            p->in->device_handle = p->dev;
            p->in->bEndpointAddress = p->ep_in;
            p->in->callback = in_cb;
            p->in->context = p;
        }
        if (p->alt != 0) {
            uint8_t sreq = USB_BM_REQUEST_TYPE_DIR_OUT | USB_BM_REQUEST_TYPE_TYPE_STANDARD |
                           USB_BM_REQUEST_TYPE_RECIP_INTERFACE;
            if (ctrl_request(p, sreq, USB_B_REQUEST_SET_INTERFACE, p->alt, p->intf, 0, NULL, NULL) != ESP_OK)
                ESP_LOGW(TAG, "SET_INTERFACE alt %d failed", p->alt);
        }
        uint8_t st;
        if (usb_printer_port_status(p->slot, &st) == ESP_OK)
            ESP_LOGI(TAG, "port status 0x%02x (%s%s%s)", st, (st & 0x20) ? "paper empty " : "",
                     (st & 0x10) ? "selected " : "", (st & 0x08) ? "no error" : "ERROR");
    }
    p->supported = info.supported;

    xSemaphoreTake(p->lock, portMAX_DELAY);
    p->info = info;
    p->resp_len = 0;
    p->resp[0] = 0;
    xSemaphoreGive(p->lock);
    p->msg_len = 0;
    p->last_status[0] = 0;
    memset(&p->status, 0, sizeof(p->status));
    p->in_stopped = false;
    p->connected = true;
    in_submit(p);
    if (s_host.conn_cb)
        s_host.conn_cb(p->slot, true, &info);
    return true;
}

static void abort_endpoint(printer_t *p, uint8_t ep)
{
    if (!ep || !p->dev)
        return;
    usb_host_endpoint_halt(p->dev, ep);
    usb_host_endpoint_flush(p->dev, ep);
    usb_host_endpoint_clear(p->dev, ep);
}

// After a failed OUT transfer ESP-IDF leaves the pipe halted and refuses
// every later transfer: clear it (and the printer's side after a STALL), or
// the printer stays unusable until it is unplugged.
// Returns false while the printer's side is still halted (CLEAR_FEATURE
// failed, e.g. EP0 busy): the error stays pending and is retried.
static bool recover_out(printer_t *p)
{
    usb_transfer_status_t st = p->out_failed;
    if (p->gone || !p->dev || !p->ep_out) {
        p->out_failed = USB_TRANSFER_STATUS_COMPLETED;
        return true;
    }
    ESP_LOGW(TAG, "[%d] clearing the OUT endpoint after status %d", p->slot, st);
    abort_endpoint(p, p->ep_out);
    if (st == USB_TRANSFER_STATUS_STALL) {
        uint8_t req = USB_BM_REQUEST_TYPE_DIR_OUT | USB_BM_REQUEST_TYPE_TYPE_STANDARD | USB_BM_REQUEST_TYPE_RECIP_ENDPOINT;
        if (ctrl_request(p, req, USB_B_REQUEST_CLEAR_FEATURE, 0 /* ENDPOINT_HALT */, p->ep_out, 0, NULL, NULL) !=
            ESP_OK) {
            ESP_LOGW(TAG, "[%d] CLEAR_FEATURE(ENDPOINT_HALT) failed", p->slot);
            return false;
        }
    }
    p->out_failed = USB_TRANSFER_STATUS_COMPLETED;
    return true;
}

// A pipe allocated by a claim starts at DATA0, the device's endpoint is
// wherever the pipe before left it: CLEAR_FEATURE(ENDPOINT_HALT) puts the
// device's toggle back to DATA0 whether or not the endpoint was halted (USB
// 2.0, 9.4.5). Without it the device drops the first packet as a repeat.
// SET_INTERFACE does the same for a device that refuses the first.
static void reset_toggles(printer_t *p, uint8_t intf, uint8_t alt, uint8_t ep_a, uint8_t ep_b)
{
    uint8_t req = USB_BM_REQUEST_TYPE_DIR_OUT | USB_BM_REQUEST_TYPE_TYPE_STANDARD | USB_BM_REQUEST_TYPE_RECIP_ENDPOINT;
    bool ok = true;
    if (ep_a)
        ok = ctrl_request(p, req, USB_B_REQUEST_CLEAR_FEATURE, 0 /* ENDPOINT_HALT */, ep_a, 0, NULL, NULL) == ESP_OK;
    if (ok && ep_b)
        ok = ctrl_request(p, req, USB_B_REQUEST_CLEAR_FEATURE, 0, ep_b, 0, NULL, NULL) == ESP_OK;
    if (ok)
        return;
    req = USB_BM_REQUEST_TYPE_DIR_OUT | USB_BM_REQUEST_TYPE_TYPE_STANDARD | USB_BM_REQUEST_TYPE_RECIP_INTERFACE;
    if (ctrl_request(p, req, USB_B_REQUEST_SET_INTERFACE, alt, intf, 0, NULL, NULL) != ESP_OK)
        ESP_LOGW(TAG, "[%d] could not reset the data toggles of interface %d: the start of the job may be lost",
                 p->slot, intf);
}

// The printer interface for a job (a slot behind a hub gave it back when it
// went idle). ESP_ERR_NOT_FINISHED: no host channel free now (another
// printer's job holds them).
static esp_err_t claim_printer(printer_t *p)
{
    if (p->claimed)
        return ESP_OK;
    esp_err_t err = usb_host_interface_claim(s_host.client, p->dev, p->intf, p->alt);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "[%d] cannot claim the printer interface now: %s", p->slot, esp_err_to_name(err));
        return ESP_ERR_NOT_FINISHED;
    }
    p->claimed = true;
    if (p->toggle_dirty)
        reset_toggles(p, p->intf, p->alt, p->ep_out, p->back_channel ? p->ep_in : 0);
    p->toggle_dirty = false;
    return ESP_OK;
}

// Behind a hub an idle printer gives its interface back (client task). A
// transfer still in flight is stopped first; the release comes a poll later.
static void idle_release(printer_t *p)
{
    if (xSemaphoreTake(p->claim_mutex, 0) != pdTRUE)
        return;     // a job is taking the printer
    if (!p->job_active) {
        if (atomic_load(&p->out_inflight) > 0) {
            abort_endpoint(p, p->ep_out);
        } else if (p->in_inflight) {
            abort_endpoint(p, p->ep_in);
        } else if (usb_host_interface_release(s_host.client, p->dev, p->intf) == ESP_OK) {
            p->claimed = false;
            p->toggle_dirty = true;
            p->out_failed = USB_TRANSFER_STATUS_COMPLETED;      // the halted pipe is gone with the claim
            p->msg_len = 0;         // half a reply read before the release
            ESP_LOGD(TAG, "[%d] idle: printer interface released", p->slot);
        }
    }
    xSemaphoreGive(p->claim_mutex);
}

static void client_event_cb(const usb_host_client_event_msg_t *msg, void *arg)
{
    if (msg->event == USB_HOST_CLIENT_EVENT_NEW_DEV) {
        if (s_host.npending < sizeof(s_host.pending))
            s_host.pending[s_host.npending++] = msg->new_dev.address;
        else
            ESP_LOGW(TAG, "too many new devices, ignoring device %d", msg->new_dev.address);
    } else if (msg->event == USB_HOST_CLIENT_EVENT_DEV_GONE) {
        for (int i = 0; i < USB_PRINTER_SLOTS; i++)
            if (s_slot[i].dev && msg->dev_gone.dev_hdl == s_slot[i].dev)
                s_slot[i].gone = true;
    }
}

// a slot that holds no device and is not being torn down
static printer_t *free_slot(void)
{
    for (int i = 0; i < USB_PRINTER_SLOTS; i++)
        if (!s_slot[i].dev && !s_slot[i].teardown && !s_slot[i].gone)
            return &s_slot[i];
    return NULL;
}

static void slot_poll(printer_t *p)
{
    if (p->connected && !p->gone && !p->in_inflight && !p->scan_active &&
        xTaskGetTickCount() - p->in_last >= pdMS_TO_TICKS(p->job_active ? IN_POLL_JOB_MS : IN_POLL_IDLE_MS))
        in_submit(p);
    if (p->lazy && p->claimed && p->connected && !p->gone && !p->job_active &&
        (int32_t)(xTaskGetTickCount() - p->hold_until) >= 0)
        idle_release(p);
    if (p->gone && !p->teardown) {
        ESP_LOGW(TAG, "[%d] printer disconnected", p->slot);
        p->teardown = true;
        p->connected = false;
        p->cancel = true;
        if (s_host.conn_cb)
            s_host.conn_cb(p->slot, false, NULL);
    }
    // free everything once the job and all transfers are finished
    if (p->teardown && !p->job_active) {
        if (atomic_load(&p->out_inflight) > 0)
            abort_endpoint(p, p->ep_out);
        if (p->in_inflight)
            abort_endpoint(p, p->ep_in);
        // nobody may be in a control transfer while the device is closed
        if (atomic_load(&p->out_inflight) == 0 && !p->in_inflight && !p->ctrl_inflight &&
            xSemaphoreTake(p->ctrl_mutex, 0) == pdTRUE) {
            release_device(p);
            xSemaphoreGive(p->ctrl_mutex);
            p->supported = false;
            p->gone = false;
            p->cancel = false;
            p->teardown = false;
            ESP_LOGI(TAG, "[%d] printer resources released", p->slot);
        }
    }
}

static void client_task(void *arg)
{
    while (1) {
        usb_host_client_handle_events(s_host.client, pdMS_TO_TICKS(50));
        // a device that arrives while every slot is taken (or being torn
        // down) stays queued until one is free
        printer_t *p;
        while (s_host.npending && (p = free_slot()) != NULL) {
            uint8_t addr = s_host.pending[0];
            memmove(s_host.pending, s_host.pending + 1, --s_host.npending);
            open_device(p, addr);
        }
        for (int i = 0; i < USB_PRINTER_SLOTS; i++)
            slot_poll(&s_slot[i]);
    }
}

static void lib_task(void *arg)
{
    while (1) {
        uint32_t flags;
        usb_host_lib_handle_events(portMAX_DELAY, &flags);
        if (flags & USB_HOST_LIB_EVENT_FLAGS_NO_CLIENTS)
            usb_host_device_free_all();
    }
}

// ---------------------------------------------------------------------------
// public API

esp_err_t usb_printer_start(usb_printer_conn_cb_t cb, usb_printer_accept_cb_t accept)
{
    s_host.conn_cb = cb;
    s_host.accept_cb = accept;
    for (int i = 0; i < USB_PRINTER_SLOTS; i++) {
        printer_t *p = &s_slot[i];
        p->slot = i;
        p->lock = xSemaphoreCreateMutex();
        p->ctrl_mutex = xSemaphoreCreateMutex();
        p->claim_mutex = xSemaphoreCreateMutex();
        p->ctrl_sem = xSemaphoreCreateBinary();
        p->out_free = xQueueCreate(OUT_XFER_COUNT, sizeof(usb_transfer_t *));
        p->scan_out_sem = xSemaphoreCreateBinary();
        p->scan_in_sem = xSemaphoreCreateBinary();
        if (!p->lock || !p->ctrl_mutex || !p->claim_mutex || !p->ctrl_sem || !p->out_free || !p->scan_out_sem || !p->scan_in_sem)
            return ESP_ERR_NO_MEM;
    }

    const usb_host_config_t host_cfg = {.skip_phy_setup = false, .intr_flags = ESP_INTR_FLAG_LEVEL1};
    ESP_RETURN_ON_ERROR(usb_host_install(&host_cfg), TAG, "usb_host_install");
    if (xTaskCreate(lib_task, "usb_lib", 4096, NULL, 6, NULL) != pdPASS)
        return ESP_ERR_NO_MEM;

    const usb_host_client_config_t client_cfg = {
        .is_synchronous = false,
        .max_num_event_msg = 16,     // ESP-IDF drops events beyond this
        .async = {.client_event_callback = client_event_cb, .callback_arg = NULL},
    };
    ESP_RETURN_ON_ERROR(usb_host_client_register(&client_cfg, &s_host.client), TAG, "client register");
    if (xTaskCreate(client_task, "usb_client", 6144, NULL, 5, &s_host.client_task) != pdPASS)
        return ESP_ERR_NO_MEM;
    ESP_LOGI(TAG, "USB host started, waiting for printers (%d slots)", USB_PRINTER_SLOTS);
    return ESP_OK;
}

bool usb_printer_connected(int slot)
{
    printer_t *p = slot_of(slot);
    return p && p->connected && !p->gone;
}

bool usb_printer_job_active(int slot)
{
    printer_t *p = slot_of(slot);
    return p && p->job_active;
}

bool usb_printer_get_status(int slot, usb_printer_status_t *out)
{
    printer_t *p = slot_of(slot);
    if (!usb_printer_connected(slot))
        return false;
    xSemaphoreTake(p->lock, portMAX_DELAY);
    *out = p->status;
    xSemaphoreGive(p->lock);
    return out->valid;
}

bool usb_printer_get_info(int slot, usb_printer_info_t *out)
{
    printer_t *p = slot_of(slot);
    if (!usb_printer_connected(slot))
        return false;
    xSemaphoreTake(p->lock, portMAX_DELAY);
    *out = p->info;
    xSemaphoreGive(p->lock);
    return true;
}

// Claims the device for a print job or a scan.
static bool claim_device(printer_t *p)
{
    xSemaphoreTake(p->lock, portMAX_DELAY);
    bool ok = !p->job_active;
    p->job_active = true;
    xSemaphoreGive(p->lock);
    return ok;
}

esp_err_t usb_printer_job_begin(int slot)
{
    printer_t *p = slot_of(slot);
    if (!usb_printer_connected(slot) || !p->supported)
        return ESP_ERR_INVALID_STATE;
    // the device and its interface, against the idle release (client task)
    xSemaphoreTake(p->claim_mutex, portMAX_DELAY);
    if (!claim_device(p)) {
        xSemaphoreGive(p->claim_mutex);
        return ESP_ERR_INVALID_STATE;
    }
    xSemaphoreGive(p->claim_mutex);
    esp_err_t err = claim_printer(p);
    if (err != ESP_OK) {
        p->job_active = false;
        return err;
    }
    if (p->out_failed != USB_TRANSFER_STATUS_COMPLETED && !recover_out(p)) {
        p->job_active = false;  // the previous job's error left the pipe halted, still not cleared
        return ESP_ERR_INVALID_STATE;
    }
    // transfers cancelled by a previous job may still be returning
    for (int i = 0; i < 100 && uxQueueMessagesWaiting(p->out_free) < OUT_XFER_COUNT; i++)
        vTaskDelay(pdMS_TO_TICKS(10));
    if (uxQueueMessagesWaiting(p->out_free) < OUT_XFER_COUNT) {
        p->job_active = false;
        return ESP_ERR_INVALID_STATE;
    }
    p->cancel = false;
    p->stalled = false;
    p->out_status = USB_TRANSFER_STATUS_COMPLETED;
    p->out_progress = xTaskGetTickCount();
    p->fill = NULL;
    xSemaphoreTake(p->lock, portMAX_DELAY);
    p->resp_len = 0;
    p->resp[0] = 0;
    xSemaphoreGive(p->lock);
    p->job_active = true;
    return ESP_OK;
}

static esp_err_t job_check(printer_t *p)
{
    if (p->gone || !p->connected)
        return ESP_ERR_INVALID_STATE;
    if (p->cancel)
        return ESP_ERR_INVALID_STATE;
    if (p->stalled)
        return ESP_ERR_TIMEOUT;
    if (p->out_status != USB_TRANSFER_STATUS_COMPLETED)
        return ESP_FAIL;
    return ESP_OK;
}

// Logs a printer that is not taking data. Returns true when it has taken
// nothing for OUT_STALL_LIMIT_MS without reporting a reason to wait (paper
// out, an error): the job gives up instead of holding its thread, memory and
// connection for good.
static bool log_stall(printer_t *p, TickType_t since)
{
    uint32_t secs = (xTaskGetTickCount() - since) / configTICK_RATE_HZ;
    uint8_t st = 0;
    bool waiting_ok = false;
    esp_err_t perr = usb_printer_port_status(p->slot, &st);
    // sampled after the status request (up to 5 s): a transfer may have completed meanwhile
    TickType_t progress = p->out_progress;
    TickType_t last = progress - since < 0x80000000u ? progress : since;
    if (perr == ESP_OK)
        waiting_ok = (st & 0x20) || !(st & 0x08);       // paper empty, or the printer reports an error
    bool give_up = !waiting_ok && xTaskGetTickCount() - last > pdMS_TO_TICKS(OUT_STALL_LIMIT_MS);
    if (give_up)
        ESP_LOGE(TAG, "[%d] printer took no data for %lus: giving up the job", p->slot,
                 (unsigned long)((xTaskGetTickCount() - last) / configTICK_RATE_HZ));
    if (perr == ESP_OK)
        ESP_LOGW(TAG, "[%d] printer not accepting data for %lus, port status 0x%02x%s", p->slot, (unsigned long)secs, st,
                 (st & 0x20) ? " (PAPER EMPTY?)" : "");
    else
        ESP_LOGW(TAG, "[%d] printer not accepting data for %lus", p->slot, (unsigned long)secs);
    return give_up;
}

// Waits for a free OUT transfer. The printer NAKs while its buffer is full,
// which can last as long as it takes to print (or until paper is loaded).
static esp_err_t get_fill_buffer(printer_t *p)
{
    TickType_t since = xTaskGetTickCount(), last_log = since;
    while (!p->fill) {
        ESP_RETURN_ON_ERROR(job_check(p), TAG, "job aborted");
        if (xQueueReceive(p->out_free, &p->fill, pdMS_TO_TICKS(200)) == pdTRUE) {
            p->fill->num_bytes = 0;
            break;
        }
        if (xTaskGetTickCount() - last_log > pdMS_TO_TICKS(15000)) {
            last_log = xTaskGetTickCount();
            if (log_stall(p, since)) {
                if (xQueueReceive(p->out_free, &p->fill, 0) == pdTRUE) {   // freed during the status request
                    p->fill->num_bytes = 0;
                    break;
                }
                p->stalled = true;      // the job ends: its transfers are aborted
                return ESP_ERR_TIMEOUT;
            }
        }
    }
    return ESP_OK;
}

static esp_err_t submit_fill(printer_t *p)
{
    usb_transfer_t *x = p->fill;
    p->fill = NULL;
    if (x->num_bytes == 0) {
        xQueueSend(p->out_free, &x, 0);
        return ESP_OK;
    }
    atomic_fetch_add(&p->out_inflight, 1);
    esp_err_t err = usb_host_transfer_submit(x);
    if (err != ESP_OK) {
        atomic_fetch_sub(&p->out_inflight, 1);
        xQueueSend(p->out_free, &x, 0);
    }
    return err;
}

esp_err_t usb_printer_write(int slot, const uint8_t *data, size_t len)
{
    printer_t *p = slot_of(slot);
    if (!p || !p->supported)
        return ESP_ERR_INVALID_STATE;
    while (len > 0) {
        ESP_RETURN_ON_ERROR(get_fill_buffer(p), TAG, "no buffer");
        size_t room = OUT_XFER_SIZE - p->fill->num_bytes;
        size_t n = len < room ? len : room;
        memcpy(p->fill->data_buffer + p->fill->num_bytes, data, n);
        p->fill->num_bytes += n;
        data += n;
        len -= n;
        if (p->fill->num_bytes == OUT_XFER_SIZE)
            ESP_RETURN_ON_ERROR(submit_fill(p), TAG, "submit");
    }
    return ESP_OK;
}

esp_err_t usb_printer_flush(int slot)
{
    printer_t *p = slot_of(slot);
    if (!p || !p->supported)
        return ESP_ERR_INVALID_STATE;
    if (p->fill)
        ESP_RETURN_ON_ERROR(submit_fill(p), TAG, "submit");
    TickType_t since = xTaskGetTickCount(), last_log = since;
    while (uxQueueMessagesWaiting(p->out_free) < OUT_XFER_COUNT) {
        ESP_RETURN_ON_ERROR(job_check(p), TAG, "job aborted");
        vTaskDelay(pdMS_TO_TICKS(10));
        if (xTaskGetTickCount() - last_log > pdMS_TO_TICKS(15000)) {
            last_log = xTaskGetTickCount();
            if (log_stall(p, since) && uxQueueMessagesWaiting(p->out_free) < OUT_XFER_COUNT) {
                p->stalled = true;      // the job ends: its transfers are aborted
                return ESP_ERR_TIMEOUT;
            }
        }
    }
    return job_check(p);
}

esp_err_t usb_printer_wait_response(int slot, const char *needle, uint32_t timeout_ms)
{
    printer_t *p = slot_of(slot);
    if (!p)
        return ESP_ERR_INVALID_STATE;
    if (!p->ep_in || !p->in)
        return ESP_ERR_NOT_SUPPORTED;   // unidirectional printer: nothing to wait for
    TickType_t start = xTaskGetTickCount();
    do {
        xSemaphoreTake(p->lock, portMAX_DELAY);
        bool found = strstr(p->resp, needle) != NULL;
        xSemaphoreGive(p->lock);
        if (found)
            return ESP_OK;
        ESP_RETURN_ON_ERROR(job_check(p), TAG, "job aborted");
        vTaskDelay(pdMS_TO_TICKS(50));
    } while (xTaskGetTickCount() - start < pdMS_TO_TICKS(timeout_ms));
    return ESP_ERR_TIMEOUT;
}

esp_err_t usb_printer_job_end(int slot, bool failed)
{
    printer_t *p = slot_of(slot);
    if (!p)
        return ESP_ERR_INVALID_STATE;
    // the job's last bytes (end of page, end of job) are still in the
    // transfer being filled, or in flight, unless the driver synced at the
    // end: send them and wait for them, so the job only ends once the
    // printer has everything. Not after a cancel or a failed transfer
    // (job_check stops the flush).
    esp_err_t flushed = ESP_OK;
    if (((p->fill && p->fill->num_bytes) || atomic_load(&p->out_inflight) > 0) && job_check(p) == ESP_OK &&
        (flushed = usb_printer_flush(slot)) != ESP_OK)
        ESP_LOGW(TAG, "[%d] the end of the job did not reach the printer", slot);
    // bytes a cancel left behind: in the transfer being filled, or in flight
    // (aborted below)
    bool unsent = (p->fill && p->fill->num_bytes) || atomic_load(&p->out_inflight) > 0;
    // not everything reached the printer: a disconnect, a stall, a failed
    // transfer or submit, even if a cancel came after it; after a cancel
    // (the user's, not a failure), bytes cut off
    bool out_error = p->out_status != USB_TRANSFER_STATUS_COMPLETED && p->out_status != USB_TRANSFER_STATUS_CANCELED;
    esp_err_t ret = ESP_OK;
    if (p->gone || !p->connected || p->stalled || out_error)
        ret = ESP_FAIL;
    else if (p->cancel)
        ret = unsent ? ESP_ERR_NOT_FINISHED : ESP_OK;
    else if (flushed != ESP_OK || p->out_status != USB_TRANSFER_STATUS_COMPLETED)
        ret = ESP_FAIL;
    if (p->fill) {
        usb_transfer_t *x = p->fill;
        p->fill = NULL;
        xQueueSend(p->out_free, &x, 0);
    }
    // transfers still in flight after a cancel or a stall are reaped by abort_endpoint
    if ((p->cancel || p->stalled) && atomic_load(&p->out_inflight) > 0 && !p->gone)
        abort_endpoint(p, p->ep_out);
    if (p->out_failed != USB_TRANSFER_STATUS_COMPLETED)
        recover_out(p);
    // a job cut short leaves the printer mid-stream: reset it while the
    // device is still this job's (a scan could take it once released)
    if ((failed || ret != ESP_OK) && !p->gone && p->connected) {
        ESP_LOGW(TAG, "[%d] job failed, resetting printer", slot);
        usb_printer_soft_reset(slot);
    }
    p->job_active = false;
    return ret;
}

void usb_printer_cancel(int slot)
{
    printer_t *p = slot_of(slot);
    if (!p || !p->job_active)
        return;
    ESP_LOGW(TAG, "[%d] cancelling job", slot);
    p->cancel = true;
}

esp_err_t usb_printer_soft_reset(int slot)
{
    printer_t *p = slot_of(slot);
    if (!p)
        return ESP_ERR_INVALID_STATE;
    uint8_t req = USB_BM_REQUEST_TYPE_DIR_OUT | USB_BM_REQUEST_TYPE_TYPE_CLASS | USB_BM_REQUEST_TYPE_RECIP_INTERFACE;
    return ctrl_request(p, req, PRN_REQ_SOFT_RESET, 0, p->intf, 0, NULL, NULL);
}

esp_err_t usb_printer_port_status(int slot, uint8_t *status)
{
    printer_t *p = slot_of(slot);
    if (!p)
        return ESP_ERR_INVALID_STATE;
    if (p->no_port_status)
        return ESP_ERR_NOT_SUPPORTED;
    uint8_t req = USB_BM_REQUEST_TYPE_DIR_IN | USB_BM_REQUEST_TYPE_TYPE_CLASS | USB_BM_REQUEST_TYPE_RECIP_INTERFACE;
    size_t got = 0;
    esp_err_t err = ctrl_request(p, req, PRN_REQ_GET_PORT_STATUS, 0, p->intf, 1, status, &got);
    if (err == ESP_ERR_NOT_SUPPORTED) {
        p->no_port_status = true;
        ESP_LOGW(TAG, "GET_PORT_STATUS not supported: no paper status from this printer");
    }
    return (err == ESP_OK && got != 1) ? ESP_FAIL : err;
}

// ---------------------------------------------------------------------------
// scanner

static void scan_cb(usb_transfer_t *xfer)
{
    xSemaphoreGive((SemaphoreHandle_t)xfer->context);
}

// the slot whose device has a usable scanner interface
static printer_t *scanner_slot(void)
{
    for (int i = 0; i < USB_PRINTER_SLOTS; i++) {
        printer_t *p = &s_slot[i];
        if (usb_printer_connected(i) && p->scan_avail && !p->scan_stuck)
            return p;
    }
    return NULL;
}

static printer_t *s_scan;       // the slot scanning, set by usb_scanner_begin

// Behind a hub the scanner interface goes back after a scan (its transfers
// are synchronous: none is in flight, unless one got stuck).
static void release_scanner(printer_t *p)
{
    if (!p->lazy || !p->scan_claimed || p->scan_stuck || p->gone)
        return;
    if (usb_host_interface_release(s_host.client, p->dev, p->scan_intf) == ESP_OK) {
        p->scan_claimed = false;
        p->scan_toggle_dirty = true;
    } else {
        ESP_LOGW(TAG, "[%d] scanner interface not released", p->slot);
    }
}

bool usb_scanner_present(void)
{
    return scanner_slot() != NULL;
}

int usb_scanner_slot(void)
{
    printer_t *p = scanner_slot();
    return p ? p->slot : -1;
}

bool usb_scanner_active(void)
{
    for (int i = 0; i < USB_PRINTER_SLOTS; i++)
        if (s_slot[i].scan_active)
            return true;
    return false;
}

esp_err_t usb_scanner_begin(void)
{
    printer_t *p = scanner_slot();
    if (!p)
        return ESP_ERR_NOT_FOUND;
    // behind a hub: the printer interface goes back first (its channels may
    // be the ones the scanner needs); the client task releases it
    if (p->lazy && p->claimed && !p->job_active) {
        p->hold_until = xTaskGetTickCount();
        for (int i = 0; i < 50 && p->claimed; i++)
            vTaskDelay(pdMS_TO_TICKS(10));
    }
    xSemaphoreTake(p->claim_mutex, portMAX_DELAY);
    bool mine = claim_device(p);
    xSemaphoreGive(p->claim_mutex);
    if (!mine)
        return ESP_ERR_INVALID_STATE;
    esp_err_t err = ESP_OK;
    if (!p->scan_claimed) {
        // behind a hub: the scanner interface for this scan only
        err = usb_host_interface_claim(s_host.client, p->dev, p->scan_intf, 0);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "[%d] cannot claim the scanner interface now: %s", p->slot, esp_err_to_name(err));
            p->job_active = false;
            return ESP_ERR_NOT_FINISHED;
        }
        p->scan_claimed = true;
        if (p->scan_toggle_dirty)
            reset_toggles(p, p->scan_intf, 0, p->scan_ep_out, p->scan_ep_in);
        p->scan_toggle_dirty = false;
    }
    err = usb_host_transfer_alloc(SCAN_OUT_SIZE, 0, &p->scan_out);
    if (err == ESP_OK)
        err = usb_host_transfer_alloc(SCAN_IN_SIZE, 0, &p->scan_in);
    if (err != ESP_OK) {
        free_scan_transfers(p);
        release_scanner(p);
        p->job_active = false;
        return err;
    }
    p->scan_out->device_handle = p->scan_in->device_handle = p->dev;
    p->scan_out->bEndpointAddress = p->scan_ep_out;
    p->scan_in->bEndpointAddress = p->scan_ep_in;
    p->scan_out->callback = p->scan_in->callback = scan_cb;
    p->scan_out->context = p->scan_out_sem;
    p->scan_in->context = p->scan_in_sem;
    s_scan = p;
    p->scan_active = true;
    return ESP_OK;
}

// Runs one transfer; bytes transferred or USB_SCAN_TIMEOUT / USB_SCAN_ERROR.
static int scan_xfer(usb_transfer_t *x, size_t num_bytes, uint32_t timeout_ms)
{
    printer_t *p = s_scan;
    if (!p)
        return USB_SCAN_ERROR;
    if (!p->scan_active || p->gone || p->scan_stuck)
        return USB_SCAN_ERROR;
    SemaphoreHandle_t sem = x->context;
    xSemaphoreTake(sem, 0);
    x->num_bytes = (int)num_bytes;
    if (usb_host_transfer_submit(x) != ESP_OK)
        return USB_SCAN_ERROR;
    bool timed_out = xSemaphoreTake(sem, pdMS_TO_TICKS(timeout_ms)) != pdTRUE;
    if (timed_out) {
        // stop it: the callback still comes, with a cancelled status
        abort_endpoint(p, x->bEndpointAddress);
        if (xSemaphoreTake(sem, pdMS_TO_TICKS(1000)) != pdTRUE) {
            ESP_LOGE(TAG, "scanner transfer on 0x%02x did not come back", x->bEndpointAddress);
            p->scan_stuck = true;
            return USB_SCAN_ERROR;
        }
    }
    if (x->status == USB_TRANSFER_STATUS_COMPLETED)
        return x->actual_num_bytes;     // also when it completed just as it timed out
    if (timed_out)
        return USB_SCAN_TIMEOUT;
    ESP_LOGW(TAG, "scanner transfer on 0x%02x failed, status %d", x->bEndpointAddress, x->status);
    return USB_SCAN_ERROR;
}

int usb_scanner_write(const uint8_t *data, size_t len, uint32_t timeout_ms)
{
    printer_t *p = s_scan;
    if (!p)
        return USB_SCAN_ERROR;
    if (len > SCAN_OUT_SIZE || !p->scan_out)
        return USB_SCAN_ERROR;
    memcpy(p->scan_out->data_buffer, data, len);
    return scan_xfer(p->scan_out, len, timeout_ms);
}

int usb_scanner_read(uint8_t *buf, size_t len, uint32_t timeout_ms)
{
    printer_t *p = s_scan;
    if (!p)
        return USB_SCAN_ERROR;
    if (!p->scan_in)
        return USB_SCAN_ERROR;
    if (len > SCAN_IN_SIZE)
        len = SCAN_IN_SIZE;
    // IN transfers must be a multiple of the max packet size
    size_t n = (len + p->scan_mps - 1) / p->scan_mps * p->scan_mps;
    if (n > SCAN_IN_SIZE)
        n = SCAN_IN_SIZE / p->scan_mps * p->scan_mps;
    int r = scan_xfer(p->scan_in, n, timeout_ms);
    if (r > (int)len) {
        ESP_LOGW(TAG, "scanner sent %d bytes, %u expected: rest dropped", r, (unsigned)len);
        r = (int)len;
    }
    if (r > 0)
        memcpy(buf, p->scan_in->data_buffer, (size_t)r);
    return r;
}

void usb_scanner_end(void)
{
    printer_t *p = s_scan;
    if (!p || !p->scan_active)
        return;
    p->scan_active = false;
    if (!p->scan_stuck)
        free_scan_transfers(p);
    release_scanner(p);
    p->in_last = xTaskGetTickCount();     // resume the printer's status polling later
    p->job_active = false;
}
