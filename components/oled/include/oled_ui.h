// The device's status screen: a 128 x 64 monochrome OLED (SSD1306 / SH1106).
// Portable: the platform gathers the state and sends the frame buffer.
//
//   canon-mg2500       ▂▄▆█    host name, WiFi signal
//   192.168.2.173              IP address (or "Connecting to WiFi")
//   ────────────────────────
//   PRINTING                   headline, double size
//   Invoice.pdf                two lines of details
//   Page 2  ███████░░░░  62%   (or ink levels when idle)
//
// When idle it can show the web page's address as a QR code instead (qr.h):
// the code on the left, 2 pixels a module, dark on a lit square.
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "airprint.h"
#include "scan_service.h"

#ifdef __cplusplus
extern "C" {
#endif

#define OLED_WIDTH 128
#define OLED_HEIGHT 64
// SSD1306 layout: 8 pages of 8 rows; byte x of page p holds column x of rows
// 8p..8p+7, bit 0 at the top
#define OLED_FB_SIZE (OLED_WIDTH * OLED_HEIGHT / 8)

// how long a finished job or scan stays on the screen
#define OLED_RESULT_S 60
// printers listed on the idle screen
#define OLED_MAX_PRINTERS 2

typedef struct {
    char name[32];              // model, without " series"
    bool supported;             // a driver takes it
    airprint_status_t status;   // its status (connected, reasons)
} oled_printer_t;

typedef struct {
    const char *name;           // host name
    bool wifi_configured;       // false: no WiFi in .env, the printer works locally only
    char ip[16];                // "" while not connected
    int rssi;                   // dBm, 0 = unknown
    bool started;               // the print server runs (else only print.status.connected counts)
    const char *unknown_printer;    // the attached printer's name when no driver knows it, else NULL or ""
    airprint_activity_t print;
    // the attached printers: with two, the idle screen lists them instead of
    // one printer's message and ink levels
    int nprinters;
    oled_printer_t printers[OLED_MAX_PRINTERS];
    scan_info_t scan;           // state NULL = no scanner service
    // The address of the web page (http://<ip>/) to show as a QR code in
    // place of the idle screen, NULL or "" for the idle screen itself. A
    // job, a scan, a result or a missing printer comes first.
    const char *qr;
} oled_state_t;

// Draws the screen for this state into fb (OLED_FB_SIZE bytes). True when
// it is the QR code (st->qr given, nothing more important to show, and the
// text fits a code of this size).
bool oled_ui_render(const oled_state_t *st, uint8_t *fb);

// Drawing primitives (also for tests). Text is 5 x 7 in 6 x 8 cells; scale 2
// doubles it. Everything is clipped to the screen.
void oled_clear(uint8_t *fb);
void oled_pixel(uint8_t *fb, int x, int y, bool on);
void oled_fill(uint8_t *fb, int x, int y, int w, int h, bool on);
// Returns the x after the text.
int oled_text(uint8_t *fb, int x, int y, const char *s, int scale);
int oled_text_width(const char *s, int scale);

#ifdef __cplusplus
}
#endif
