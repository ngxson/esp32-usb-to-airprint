// The printer driver (the one of the attached printer, else the one the
// firmware is built for: CONFIG_PRINTER_DRIVER), its handshake with the
// printer, and the button's test page job: the driver
// renders the page line by line and it goes to the printer (or, for a dry
// run, into a CRC so the output can be compared with the host harness:
// `host/bjl_host testpage <dpi> out.prn`).
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "printer_driver.h"
#include "usb_printer.h"

typedef struct {
    uint32_t bytes;     // stream size
    uint32_t crc32;     // stream CRC-32 (dry run only)
    uint32_t ms;        // wall time
} print_stats_t;

// Everything is per USB printer slot (usb_printer.h).
// The driver of the last printer plugged in to the slot, else the one chosen
// in menuconfig ("Printer server" menu).
const printer_driver_t *print_job_driver(int slot);
// The driver the firmware is built for (menuconfig), whatever is attached.
const printer_driver_t *print_job_default_driver(void);
// usb_printer's accept callback: a driver takes this printer.
bool print_job_accept(const usb_printer_info_t *info);
// A printer was plugged in: picks its driver (printer_driver_match). True if
// print_job_driver(slot) changed.
bool print_job_set_printer(int slot, const usb_printer_info_t *info);
// The printer in the slot when no driver matched it ("Canon iP110"), else "".
const char *print_job_unknown_printer(int slot);
// A driver's handshake point (printer_io_t.sync): sends what is buffered and
// waits a while for the printer's reply to `what`; 0, or -1 if the printer is gone.
int print_job_sync(int slot, const char *what);
// Test page resolution chosen in menuconfig (or the driver's own)
int print_job_default_dpi(int slot);
esp_err_t print_job_test_page(int slot, bool dry_run, int dpi, print_stats_t *stats);
