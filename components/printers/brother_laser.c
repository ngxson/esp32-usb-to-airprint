// Brother host-based monochrome lasers (brother_hbp.h): HL-2140 and HL-L2300D
// Pages are printed at 600 dpi: a 300 dpi page (the web UI's draft mode,
// AirPrint clients that pick the lowest resolution) has its pixels doubled,
// since 300 dpi mode is not reliable on these printers (brlaser lists it
// for a few models only). Gray and RGB become toner through a clustered-dot
// screen (45 degrees, 106 lines per inch at 600 dpi): lasers print isolated
// dots poorly, so dots grow from the centres of the cells.
//
// No back channel is read: these printers do not answer IVEC status
// requests; out of paper still comes from the USB port status.
//
// A page is spooled whole (PSRAM) and sent when it is complete: the engine
// starts once a page begins and does not wait for data, so a page that
// trickles in at the client's pace (iOS: 20 KB/s) printed with most of it
// missing (seen on the HL-2140, 2026-12-14). Without the memory for it the
// rest of the page is streamed as before.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "brother_hbp.h"
#include "printer_driver.h"

#define OUT_DPI 600
// Lines are at most A4's width (4960 dots, 620 bytes). On Letter (5100
// dots, 638 bytes) the HL-2140 printed only the start of each object, up to
// the next 64-line block: the first line of a block (sent whole) was lost,
// and the lines coded against it came out blank (seen 2026-12-14). A4 prints
// right; the 140 dots cut on Letter are its rightmost 6 mm, mostly margin.
#define MAX_LINE_DOTS 4960

#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#define SPOOL_REALLOC(p, n) heap_caps_realloc_prefer((p), (n), 2, MALLOC_CAP_SPIRAM, MALLOC_CAP_DEFAULT)
// what the spool leaves for everything else (WiFi and lwIP buffers may live there)
#define SPOOL_ROOM(n) (heap_caps_get_free_size(MALLOC_CAP_SPIRAM) >= (n) + 192 * 1024)
#else
#define SPOOL_REALLOC(p, n) realloc((p), (n))
#define SPOOL_ROOM(n) true
#endif
#define SPOOL_STEP (64 * 1024)

// toner where darkness > THRESH[y & 7][x & 7]; two dots per 8 x 8 cell
static const uint8_t CLUSTER[8][8] = {
    {24, 10, 12, 26, 35, 47, 49, 37}, {8, 0, 2, 14, 45, 59, 61, 51},  {22, 6, 4, 16, 43, 57, 63, 53},
    {30, 20, 18, 28, 33, 41, 55, 39}, {34, 46, 48, 36, 25, 11, 13, 27}, {44, 58, 60, 50, 9, 1, 3, 15},
    {42, 56, 62, 52, 23, 7, 5, 17},   {32, 40, 54, 38, 31, 21, 19, 29},
};

typedef struct {
    const char *paper[4];
    int origin, max_width;
    bool invert_screen;
} brother_model_t;

typedef struct {
    printer_io_t io;
    hbp_job_t hbp;
    uint8_t thresh[8][8];
    int scale;              // output pixels per source pixel (2 at 300 dpi)
    int shift;              // log2(scale)
    int origin, gray_bias;
    int ink_x0, ink_x1;     // the inked span of the source line in gray
    int width, height;      // paper at 600 dpi
    int bytes;
    int src_w, bytes_pp;
    int out_y;              // output lines sent on this page
    bool in_page;
    uint8_t *gray;          // a source line as darkness, 0 = white
    uint8_t *bits;          // an output line
    uint32_t inked_lines;
    uint8_t *spool;         // the page so far, sent at its end
    size_t spool_len, spool_cap;
    bool streaming;         // no memory to spool this page: written as it comes
    uint32_t streamed_pages;
} brother_job_t;

static const printer_paper_t PAPERS[] = {
    {"A4", "iso_a4_210x297mm", 21000, 29700},
    {"Letter", "na_letter_8.5x11in", 21590, 27940},
};
static const brother_model_t HL2140 = {.paper = {"A4", "LETTER"}, .max_width = MAX_LINE_DOTS};

static const printer_paper_t L2300D_PAPERS[] = {
    {"Letter", "na_letter_8.5x11in", 21590, 27940},
    {"A4", "iso_a4_210x297mm", 21000, 29700},
    {"Legal", "na_legal_8.5x14in", 21590, 35560},
    {"A5", "iso_a5_148x210mm", 14800, 21000},
};
// the HL-L2300D starts 5 mm from the left and top of the sheet
#define L2300D_ORIGIN 500
static const brother_model_t L2300D = {
    .paper = {"LETTER", "A4", "LEGAL", "A5"}, .origin = L2300D_ORIGIN, .invert_screen = true,
};

static int spool_flush(brother_job_t *j)
{
    int r = 0;
    if (j->spool_len)
        r = j->io.write(j->io.ctx, j->spool, j->spool_len) < 0 ? -1 : 0;
    j->spool_len = 0;
    if (r && !j->hbp.err)
        j->hbp.err = r;     // sticky, as the encoder's own errors: the job fails
    return r;
}

static int sink(void *user, const uint8_t *data, size_t len)
{
    brother_job_t *j = user;
    if (j->in_page && !j->streaming && j->spool_len + len > j->spool_cap) {
        size_t cap = j->spool_cap + (len > SPOOL_STEP ? len : SPOOL_STEP);
        uint8_t *p = SPOOL_ROOM(cap - j->spool_cap) ? SPOOL_REALLOC(j->spool, cap) : NULL;
        if (p) {
            j->spool = p;
            j->spool_cap = cap;
        } else {
            // out of memory: what is spooled goes now, the rest as it comes
            j->streaming = true;
            j->streamed_pages++;
            if (spool_flush(j))
                return -1;
        }
    }
    if (j->in_page && !j->streaming) {
        memcpy(j->spool + j->spool_len, data, len);
        j->spool_len += len;
        return 0;
    }
    return j->io.write(j->io.ctx, data, len) < 0 ? -1 : 0;
}

static void *job_begin(const printer_driver_t *d, const printer_io_t *io, int dpi, int paper, int sides)
{
    if (paper < 0 || paper >= d->npapers || (dpi != 300 && dpi != 600))
        return NULL;
    brother_job_t *j = calloc(1, sizeof(*j));
    if (!j)
        return NULL;
    j->io = *io;
    j->scale = OUT_DPI / dpi;
    j->shift = j->scale == 2;
    const brother_model_t *model = d->model;
    j->origin = model->origin * OUT_DPI / 2540;
    j->gray_bias = model->invert_screen ? 0 : 128;
    j->width = (int)((long)d->papers[paper].width * OUT_DPI / 2540) - j->origin;
    if (model->max_width && j->width > model->max_width)
        j->width = model->max_width;
    j->height = (int)((long)d->papers[paper].height * OUT_DPI / 2540) - j->origin;
    j->bytes = (j->width + 7) / 8;
    for (int y = 0; y < 8; y++)
        for (int x = 0; x < 8; x++)
            j->thresh[y][x] = model->invert_screen ? 253 - 4 * CLUSTER[y][x] : (2 * CLUSTER[y][x] + 1) * 255 / 128;
    j->bits = malloc(j->bytes);
    if (!j->bits || hbp_job_init(&j->hbp, sink, j, "AirPrint", OUT_DPI, model->paper[paper])) {
        free(j->bits);
        free(j);
        return NULL;
    }
    return j;
}

static int page_begin(void *job, int src_w, int src_h, int bytes_pp)
{
    brother_job_t *j = job;
    free(j->gray);
    j->gray = malloc(src_w > 0 ? src_w : 1);
    if (!j->gray)
        return -1;
    j->src_w = src_w;
    j->bytes_pp = bytes_pp;
    j->out_y = 0;
    j->in_page = true;
    j->streaming = false;
    j->spool_len = 0;
    return hbp_page_begin(&j->hbp, j->bytes) ? -1 : 0;
}

// output line y from the source line in j->gray (NULL: blank)
static int emit_line(brother_job_t *j, bool inked)
{
    if (!inked)
        return hbp_page_line(&j->hbp, NULL);
    const uint8_t *t = j->thresh[j->out_y & 7];
    // only the inked span of the line (white pixels never get toner)
    int x0 = (j->ink_x0 << j->shift) - j->origin, x1 = (j->ink_x1 << j->shift) - j->origin;
    if (x0 < 0)
        x0 = 0;
    if (x1 > j->width)
        x1 = j->width;
    memset(j->bits, 0, j->bytes);
    bool any = false;
    for (int x = x0; x < x1; x++) {
        uint8_t d = j->gray[(x + j->origin) >> j->shift];
        if (d > t[x & 7]) {     // thresholds are 1..253: d = 0 never inks
            j->bits[x >> 3] |= 0x80 >> (x & 7);
            any = true;
        }
    }
    j->inked_lines += any;
    return hbp_page_line(&j->hbp, any ? j->bits : NULL);
}

static int page_line(void *job, int y, const uint8_t *px)
{
    brother_job_t *j = job;
    int first = y * j->scale - j->origin;
    if (first + j->scale <= 0 || first >= j->height)
        return 0;
    bool inked = false;
    if (px) {
        int x0 = -1, x1 = 0;
        for (int x = 0; x < j->src_w; x++) {
            int g = j->bytes_pp == 3
                ? (77 * px[3 * x] + 150 * px[3 * x + 1] + 29 * px[3 * x + 2] + j->gray_bias) >> 8
                : px[x];
            j->gray[x] = (uint8_t)(255 - g);
            if (g != 255) {
                if (x0 < 0)
                    x0 = x;
                x1 = x + 1;
            }
        }
        inked = x0 >= 0;
        j->ink_x0 = inked ? x0 : 0;
        j->ink_x1 = x1;
    }
    // source lines arrive in order; a gap is white
    while (j->out_y < first) {
        if (emit_line(j, false))
            return -1;
        j->out_y++;
    }
    while (j->out_y < first + j->scale && j->out_y < j->height) {
        if (emit_line(j, inked))
            return -1;
        j->out_y++;
    }
    return 0;
}

static int page_end(void *job)
{
    brother_job_t *j = job;
    // the rest of the sheet is white
    while (j->out_y < j->height && !hbp_page_line(&j->hbp, NULL))
        j->out_y++;
    int r = hbp_page_end(&j->hbp) ? -1 : 0;
    j->in_page = false;
    // the whole page at once
    if (spool_flush(j))
        r = -1;
    return r;
}

static void job_free(brother_job_t *j)
{
    free(j->spool);
    free(j->gray);
    free(j->bits);
    free(j);
}

static int job_end(void *job)
{
    brother_job_t *j = job;
    // a cancel or an error mid-page: finish the page so the sheet comes out
    if (j->in_page && !j->hbp.err)
        page_end(j);
    int ret = hbp_job_end(&j->hbp) ? -1 : 0;
    job_free(j);
    return ret;
}

// An aborted job: the page in progress is not finished (no 1030M FF), only
// the PJL end of job follows, so the laser has no complete page to print.
static int job_abort(void *job)
{
    brother_job_t *j = job;
    // a spooled page never reached the printer: dropped. The job header
    // (spooled with the first page) is sent so the end of job matches it.
    if (j->in_page && !j->streaming && j->hbp.pages == 1 && j->spool_len) {
        // keep only the header: everything before the page's raster start
        static const char start[] = "\033*b1030m";
        size_t keep = 0;
        for (size_t i = 0; i + sizeof(start) - 1 <= j->spool_len; i++)
            if (!memcmp(j->spool + i, start, sizeof(start) - 1)) {
                keep = i;
                break;
            }
        j->spool_len = keep;
    } else if (j->in_page && !j->streaming) {
        j->spool_len = 0;
    }
    j->in_page = false;
    int ret = spool_flush(j);
    if (hbp_job_end(&j->hbp))
        ret = -1;
    job_free(j);
    return ret;
}

static void job_stats(void *job, char *buf, size_t n)
{
    brother_job_t *j = job;
    snprintf(buf, n, "%u inked lines, %llu bytes to the printer%s", (unsigned)j->inked_lines,
             (unsigned long long)j->hbp.bytes_out, j->streamed_pages ? " (a page streamed: no memory to spool it)" : "");
}

// The button's test page: a frame 1 mm inside the printable area (the
// driver's margins), a gray ramp in 11 steps (0 to 100 %), fine lines and a
// checkerboard. No text (the label is not drawn: there is no font here).
// A4, as the Canon test page.
static int test_page(const printer_driver_t *d, const printer_io_t *io, int dpi, const char *label)
{
    void *job = job_begin(d, io, dpi, 0, PRINTER_SIDES_ONE);
    if (!job)
        return -1;
    brother_job_t *j = job;
    int w = j->width / j->scale, h = j->height / j->scale;
    uint8_t *line = malloc(w);
    int ret = line ? page_begin(j, w, h, 1) : -1;
    int mm = dpi * 10 / 254;        // pixels in 1 mm (rounded down)
    for (int y = 0; y < h && !ret; y++) {
        memset(line, 255, w);
        int fx0 = d->margin_left * dpi / 2540 + mm, fx1 = w - d->margin_right * dpi / 2540 - mm;
        int fy0 = d->margin_top * dpi / 2540 + mm, fy1 = h - d->margin_bottom * dpi / 2540 - mm;
        if (y >= fy0 && y < fy1) {
            for (int x = fx0; x < fx1; x++)
                if (y < fy0 + mm / 2 || y >= fy1 - mm / 2 || x < fx0 + mm / 2 || x >= fx1 - mm / 2)
                    line[x] = 0;
        }
        int band = (y - 20 * mm) / (20 * mm);       // 20 mm rows from 20 mm down
        int in_band = (y - 20 * mm) % (20 * mm) < 15 * mm;
        if (y >= 20 * mm && in_band && band == 0) {         // gray ramp
            for (int s = 0; s < 11; s++)
                for (int x = 15 * mm + s * 16 * mm; x < 15 * mm + s * 16 * mm + 14 * mm && x < w; x++)
                    line[x] = (uint8_t)(255 - s * 255 / 10);
        } else if (y >= 20 * mm && in_band && band == 1) {  // lines 1, 2, 4 pixels wide, as far apart
            for (int x = 15 * mm; x < w - 15 * mm; x++) {
                int k = (x - 15 * mm) / (60 * mm), p = 1 << k;
                if (k < 3 && ((x - 15 * mm) / p) % 2 == 0)
                    line[x] = 0;
            }
        } else if (y >= 20 * mm && in_band && band == 2) {  // 2 mm checkerboard
            for (int x = 15 * mm; x < w - 15 * mm; x++)
                if (((x / (2 * mm)) + (y / (2 * mm))) % 2 == 0)
                    line[x] = 0;
        }
        ret = page_line(j, y, line);
        if ((y & 63) == 63 && io->progress)
            io->progress(io->ctx, y + 1, h);
    }
    free(line);
    int end = job_end(j);
    return ret ? -1 : end;
}

// HL-2140 series: 600 dpi (doubled from 300), A4 and Letter. Unprintable
// borders as brlaser's (8 pt, 16 pt at the top) in 1/100 mm.
const printer_driver_t brother_hl2140_driver = {
    .id = "brother-hl2140",
    .make_model = "Brother HL-2140 series",
    .usb_mfg = "Brother",
    .usb_mdl = "HL-2140 series",
    .usb_vid = 0x04f9,  // seen on an HL-2140 (2026-12-14)
    .usb_pid = 0x0033,
    .color = false,
    .scanner = false,
    .resolutions = {300, 600},
    .nresolutions = 2,
    .papers = PAPERS,
    .model = &HL2140,
    .npapers = 2,
    .margin_left = 282,
    .margin_right = 593,    // lines stop at 4960 dots: Letter loses 5.93 mm on the right (A4 0.3 mm)
    .margin_top = 564,
    .margin_bottom = 282,
    .job_begin = job_begin,
    .page_begin = page_begin,
    .page_line = page_line,
    .page_end = page_end,
    .job_end = job_end,
    .job_abort = job_abort,
    .job_stats = job_stats,
    .test_page = test_page,
};

static int l2300d_test_page(const printer_driver_t *d, const printer_io_t *io, int dpi, const char *label)
{
    brother_job_t *j = job_begin(d, io, dpi, 0, PRINTER_SIDES_ONE);
    if (!j)
        return -1;
    int w = (j->width + j->origin) / j->scale, h = (j->height + j->origin) / j->scale;
    int m = dpi * 100 / 254, t = dpi / 100 + 1;
    uint8_t *px = malloc(w);
    int ret = px ? page_begin(j, w, h, 1) : -1;
    for (int y = 0; y < h && !ret; y++) {
        memset(px, 255, w);
        if (y >= m && y < h - m) {
            bool frame_row = y < m + t || y >= h - m - t;
            for (int x = m; x < w - m; x++)
                if (frame_row || x < m + t || x >= w - m - t)
                    px[x] = 0;
        }
        int ry = y - 2 * m;
        if (ry >= 0 && ry < h / 8) {
            for (int x = 2 * m; x < w - 2 * m; x++)
                px[x] = (uint8_t)(255 * (x - 2 * m) / (w - 4 * m));
        } else if (ry >= h / 8 + m && ry < h / 4 + m) {
            for (int x = 2 * m; x < w / 2; x++)
                px[x] = (((x - 2 * m) / (m / 2) + (ry - h / 8 - m) / (m / 2)) & 1) ? 0 : 255;
            for (int x = w / 2 + m; x < w - 2 * m; x++) {
                int dx = x - w / 2 - m;
                px[x] = dx % (dpi / 10) < 1 + dx / (dpi / 2) % 4 ? 0 : 255;
            }
        }
        ret = page_line(j, y, px);
        if ((y & 63) == 63 && io->progress)
            io->progress(io->ctx, y + 1, h);
    }
    free(px);
    if (ret || page_end(j)) {
        job_abort(j);
        return -1;
    }
    return job_end(j);
}

const printer_driver_t brother_hl_l2300d_driver = {
    .id = "brother-hl-l2300d",
    .make_model = "Brother HL-L2300D series",
    .usb_mfg = "Brother",
    .usb_mdl = "HL-L2300D series",
    .usb_vid = 0x04f9,
    .usb_pid = 0x0061,
    .resolutions = {300, 600},
    .nresolutions = 2,
    .papers = L2300D_PAPERS,
    .npapers = 4,
    .model = &L2300D,
    .margin_left = L2300D_ORIGIN,
    .margin_top = L2300D_ORIGIN,
    .margin_right = 423,
    .margin_bottom = 423,
    .job_begin = job_begin,
    .page_begin = page_begin,
    .page_line = page_line,
    .page_end = page_end,
    .job_end = job_end,
    .job_abort = job_abort,
    .job_stats = job_stats,
    .test_page = l2300d_test_page,
};
