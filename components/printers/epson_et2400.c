// Epson EcoTank ET-2400, ESC/P-R, plain paper, normal quality, auto feed.
// The command templates are from the output of Epson ESC/P-R 1.8.10.
// One independent printer job per sheet. Keep just a row and its USB frame.
#include <stdlib.h>
#include <string.h>
#include "printer_driver.h"

static const printer_paper_t papers[] = {
    {"Letter", "na_letter_8.5x11in", 21590, 27940},
    {"A4", "iso_a4_210x297mm", 21000, 29700},
};

typedef struct {
    printer_io_t io;
    int dpi, paper, bpp, src_h, next, out_y, width, height;
    bool open, failed;
    uint8_t rgb[2976 * 3], frame[17 + 2976 * 3];
} et_job_t;

static int emit(et_job_t *j, const uint8_t *data, size_t n)
{
    if (j->failed || j->io.write(j->io.ctx, data, n) < 0) {
        j->failed = true;
        return -1;
    }
    return 0;
}

static void put16(uint8_t *p, unsigned n)
{
    p[0] = n >> 8;
    p[1] = n;
}

static int start_sheet(et_job_t *j)
{
    unsigned width = j->width, height = j->height;
    bool mono = j->bpp == 1;
    uint8_t start[] = {
        0x00, 0x00, 0x00, 0x1b, 0x01, 0x40, 0x45, 0x4a, 0x4c, 0x20, 0x31, 0x32, 0x38, 0x34, 0x2e, 0x34, 0x0a,
        0x40, 0x45, 0x4a, 0x4c, 0x20, 0x20, 0x20, 0x20, 0x20, 0x0a, 0x1b, 0x40, 0x1b, 0x28, 0x52, 0x08, 0x00,
        0x00, 0x52, 0x45, 0x4d, 0x4f, 0x54, 0x45, 0x31, 0x54, 0x49, 0x08, 0x00, 0x00, 0x07, 0x6c, 0x01, 0x01,
        0x01, 0x01, 0x01, 0x4a, 0x53, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x4a, 0x48, 0x0e, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x45, 0x53, 0x43, 0x50, 0x52, 0x4c, 0x69, 0x62, 0x48, 0x44, 0x03, 0x00, 0x00,
        0x03, 0x04, 0x50, 0x50, 0x03, 0x00, 0x00, 0x01, 0xff, 0x55, 0x53, 0x03, 0x00, 0x00, 0x05, 0x00, 0x55,
        0x53, 0x03, 0x00, 0x00, 0x08, 0x00, 0x1b, 0x00, 0x00, 0x00, 0x1b, 0x28, 0x52, 0x06, 0x00, 0x00, 0x45,
        0x53, 0x43, 0x50, 0x52, 0x1b, 0x71, 0x09, 0x00, 0x00, 0x00, 0x73, 0x65, 0x74, 0x71, 0x00, 0x01, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1b, 0x71, 0x0a, 0x00, 0x00, 0x00, 0x73, 0x65, 0x74, 0x69, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1b, 0x6a, 0x16, 0x00, 0x00, 0x00, 0x73, 0x65,
        0x74, 0x6a, 0x00, 0x00, 0x0b, 0xf4, 0x00, 0x00, 0x0f, 0x78, 0x00, 0x2a, 0x00, 0x2a, 0x00, 0x00, 0x0b,
        0xa0, 0x00, 0x00, 0x0f, 0x24, 0x00, 0x00, 0x1b, 0x70, 0x00, 0x00, 0x00, 0x00, 0x73, 0x74, 0x74, 0x70,
        0x1b, 0x70, 0x01, 0x00, 0x00, 0x00, 0x73, 0x65, 0x74, 0x6e, 0x01};
    start[135] = mono; // setq color mode
    put16(start + 174, width + 84);
    put16(start + 178, height + 84);
    put16(start + 186, width);
    put16(start + 190, height);
    return emit(j, start, sizeof start);
}

static int end_sheet(et_job_t *j)
{
    static const uint8_t stop[] = {0x1b, 0x70, 0x01, 0x00, 0x00, 0x00, 0x65, 0x6e, 0x64, 0x70, 0x00, 0x1b,
                                   0x6a, 0x00, 0x00, 0x00, 0x00, 0x65, 0x6e, 0x64, 0x6a, 0x1b, 0x40, 0x1b,
                                   0x28, 0x52, 0x08, 0x00, 0x00, 0x52, 0x45, 0x4d, 0x4f, 0x54, 0x45, 0x31,
                                   0x4a, 0x45, 0x01, 0x00, 0x00, 0x1b, 0x00, 0x00, 0x00};
    j->open = false;
    return emit(j, stop, sizeof stop);
}

static bool same(const uint8_t *pixels, unsigned x)
{
    return memcmp(pixels + 3 * x, pixels + 3 * x + 3, 3) == 0;
}

// Pack runs of RGB triples. For noisy rows use the raw form when shorter.
static int write_row(et_job_t *j, int y)
{
    const uint8_t *pixels = j->rgb;
    uint8_t *frame = j->frame;
    unsigned width = j->width;
    const size_t raw = width * 3;
    size_t white = 0;
    while (white < raw && pixels[white] == 255)
        ++white;
    if (white == raw)
        return 0;
    size_t n = 0;
    uint8_t *payload = frame + 17;
    for (unsigned x = 0; x < width;) {
        bool repeat = x + 1 < width && same(pixels, x);
        unsigned count = 1;
        if (repeat)
            while (count < 129 && x + count < width && same(pixels, x + count - 1))
                ++count;
        else
            while (count < 128 && x + count + 1 < width && !same(pixels, x + count))
                ++count;
        unsigned bytes = repeat ? 3 : 3 * count;
        if (n + 1 + bytes > raw) {
            n = raw + 1;
            break;
        }
        payload[n++] = (uint8_t)(repeat ? 257 - count : count - 1);
        memcpy(payload + n, pixels + x * 3, bytes);
        n += bytes;
        x += count;
    }
    const bool packed = n <= raw;
    if (!packed) {
        memcpy(payload, pixels, raw);
        n = raw;
    }
    frame[0] = 27;
    frame[1] = 'd';
    frame[2] = (uint8_t)(n + 7);
    frame[3] = (uint8_t)((n + 7) >> 8);
    frame[4] = frame[5] = 0;
    memcpy(frame + 6, "dsnd", 4);
    put16(frame + 10, 0);
    put16(frame + 12, y);
    frame[14] = packed;
    put16(frame + 15, n);
    return emit(j, frame, 17 + n);
}

static void *begin(const printer_driver_t *d, const printer_io_t *io, int dpi, int paper, int sides)
{
    if (!io || !io->write || !printer_driver_has_dpi(d, dpi) || paper < 0 || paper >= d->npapers ||
        sides != PRINTER_SIDES_ONE)
        return NULL;
    et_job_t *j = calloc(1, sizeof(*j));
    if (j) {
        j->io = *io;
        j->dpi = dpi;
        j->paper = paper;
        j->width = paper ? 2892 : 2976;
        j->height = paper ? 4125 : 3876;
    }
    return j;
}

static int page_begin(void *ctx, int w, int h, int bpp)
{
    et_job_t *j = ctx;
    const printer_paper_t *p = papers + j->paper;
    int ew = (p->width * j->dpi + 1270) / 2540, eh = (p->height * j->dpi + 1270) / 2540;
    if (j->open || j->failed || (bpp != 1 && bpp != 3) || w < ew - 2 || w > ew + 2 || h < eh - 2 || h > eh + 2)
        return -1;
    j->src_h = h;
    j->bpp = bpp;
    j->next = j->out_y = 0;
    j->open = true;
    return start_sheet(j);
}

// Sample at pixel centres within the printable area, 42 dots from each edge.
static int source(int pos, int dpi) { return ((2 * (pos + 42) + 1) * dpi) / 720; }

static int page_line(void *ctx, int y, const uint8_t *px)
{
    et_job_t *j = ctx;
    if (!j->open || j->failed || y != j->next || y >= j->src_h)
        return -1;
    j->next++;
    bool copied = false;
    while (j->out_y < j->height && source(j->out_y, j->dpi) == y) {
        if (px && !copied) {
            for (int x = 0; x < j->width; x++) {
                const uint8_t *s = px + source(x, j->dpi) * j->bpp;
                if (j->bpp == 3)
                    memcpy(j->rgb + 3 * x, s, 3);
                else
                    memset(j->rgb + 3 * x, *s, 3);
            }
            copied = true;
        }
        if (px && write_row(j, j->out_y) < 0)
            return -1;
        j->out_y++;
    }
    return 0;
}

static int page_end(void *ctx)
{
    et_job_t *j = ctx;
    if (!j->open || j->next != j->src_h || j->out_y != j->height)
        return -1;
    return end_sheet(j);
}

static int finish(void *ctx)
{
    et_job_t *j = ctx;
    int ret = j->open ? end_sheet(j) : (j->failed ? -1 : 0);
    free(j);
    return ret;
}

static int abort_job(void *ctx)
{
    et_job_t *j = ctx;
    int ret = j->open || j->failed ? -1 : 0; // request USB reset for partial frames
    free(j);
    return ret;
}

// A small USB-only diagnostic. Four bars near the top of one Letter sheet.
static int test_page(const printer_driver_t *d, const printer_io_t *io, int dpi, const char *label)
{
    (void)label;
    et_job_t *j = begin(d, io, dpi, 0, PRINTER_SIDES_ONE);
    if (!j)
        return -1;
    int w = dpi * 17 / 2, h = dpi * 11;
    uint8_t *line = malloc((size_t)w * 3);
    if (!line || page_begin(j, w, h, 3) < 0)
        goto fail;
    memset(line, 255, w * 3);
    static const uint8_t colors[4][3] = {{0, 0, 0}, {0, 255, 255}, {255, 0, 255}, {255, 255, 0}};
    for (int i = 0; i < 4; i++)
        for (int x = 0; x < dpi / 2; x++)
            memcpy(line + 3 * (dpi + i * dpi * 3 / 4 + x), colors[i], 3);
    for (int y = 0; y < h; y++) {
        if (io->progress && y % 64 == 0)
            io->progress(io->ctx, y, h);
        if (page_line(j, y, y >= dpi && y < dpi + dpi / 8 ? line : NULL) < 0)
            goto fail;
    }
    if (page_end(j) < 0)
        goto fail;
    free(line);
    return finish(j);
fail:
    free(line);
    abort_job(j);
    return -1;
}

const printer_driver_t epson_et2400_driver = {
    .id = "epson-et2400",
    .make_model = "Epson ET-2400 Series",
    .usb_mfg = "Epson",
    .usb_mdl = "ET-2400 Series",
    .color = true,
#ifdef ET2400_PORT
    .scanner = PRINTER_SCANNER_EPSON,
#else
    .scanner = PRINTER_SCANNER_NONE,
#endif
    .duplex = false,
    .resolutions = {300, 600},
    .nresolutions = 2,
    .papers = papers,
    .npapers = 2,
    .margin_left = 300,
    .margin_right = 300,
    .margin_top = 300,
    .margin_bottom = 300,
    .job_begin = begin,
    .page_begin = page_begin,
    .page_line = page_line,
    .page_end = page_end,
    .job_end = finish,
    .job_abort = abort_job,
    .test_page = test_page,
};
