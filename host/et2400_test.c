// Standalone driver and transport error tests. No USB hardware required.
#include "printer_driver.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    int calls, fail_on;
    size_t bytes;
} capture_t;

static int write_frame(void *ctx, const uint8_t *data, size_t len)
{
    capture_t *c = ctx;
    assert(data && len);
    if (++c->calls == c->fail_on)
        return -1;
    c->bytes += len;
    return 0;
}

int main(void)
{
    const printer_driver_t *d = printer_driver_find("epson-et2400");
    assert(d && d == printer_driver_match(0x04b8, 0, "MFG:Epson;MDL:ET-2400 Series;"));
    assert(d == printer_driver_match(0x04b8, 0, "MANUFACTURER:EPSON;MODEL:ET-2400;"));
    assert(!printer_driver_match(0x04b8, 0, "MFG:Epson;MDL:ET-2800 Series;"));
    assert(!printer_driver_match(0, 0, "MFG:Other;MDL:ET-2400 Series;"));
    assert(!d->duplex && !d->scanner && d->color);
    capture_t c = {0};
    printer_io_t io = {.write = write_frame, .ctx = &c};
    assert(!d->job_begin(d, &io, 360, 0, 0));
    assert(!d->job_begin(d, &io, 300, -1, 0));
    assert(!d->job_begin(d, &io, 300, 0, PRINTER_SIDES_LONG_EDGE));
    void *j = d->job_begin(d, &io, 300, 0, 0);
    assert(j && d->page_begin(j, 1, 3300, 1) < 0);
    assert(d->page_begin(j, 2550, 3300, 4) < 0);
    assert(d->page_begin(j, 2550, 3300, 1) == 0);
    assert(d->page_line(j, 1, NULL) < 0);
    assert(d->page_end(j) < 0);
    assert(d->job_abort(j) < 0 && c.calls == 1);
    for (int dpi = 300; dpi <= 600; dpi *= 2) {
        c = (capture_t){0};
        assert(d->test_page(d, &io, dpi, "") == 0);
        assert(c.bytes == (dpi == 300 ? 5760 : 5885));
        int total = c.calls;
        int failures[] = {1, 2, total};
        for (int k = 0; k < 3; k++) {
            c = (capture_t){.fail_on = failures[k]};
            assert(d->test_page(d, &io, dpi, "") < 0 && c.calls == c.fail_on);
        }
    }
    puts("PASS ET-2400 matching, capabilities, invalid inputs, abort, test sheets, write failures");
}
