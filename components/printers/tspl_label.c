// TSPL label printers (TSC's printer language, spoken by most 4 inch direct
// thermal shipping label printers): the Rongta RP425, 203 dpi.
//
// A label is text commands and 1-bit bitmaps:
//
//   SIZE 101.6 mm,152.4 mm      the label (what the client's page measures)
//   GAP 3 mm,0 mm               the gap between die-cut labels
//   DIRECTION 0,0
//   REFERENCE 0,0
//   CLS                         clears the printer's image buffer
//   BITMAP 0,<y>,<bytes per row>,<rows>,0,<rows x bytes>      (0 = overwrite)
//   PRINT 1,1                   one set, one copy
//
// each ending in CR LF (also the BITMAP data). In the bitmap data a 0 bit is
// a black dot and a 1 bit is white, most significant bit first.
//
// The page goes out in bands of BAND rows as it arrives, each trimmed to its
// inked rows; white bands send nothing. The printer keeps the image until
// PRINT, so a page that comes in slowly prints whole, and a page that ends
// early (cancel, client gone) is dropped with CLS: no half label.
//
// Gray becomes dots through an 8 x 8 ordered dither after a contrast
// stretch: anything lighter than 20 % stays white and darker than 80 %
// black, so text and bar edges stay solid and only pictures are screened.
//
// The RP425 also has a ZPL mode (Zebra's language), and reports the one it is
// in ("CMD:ZPL;MODEL:RP425(ZPL 203DPI);ACTIVE COMMAND:ZPL", seen 2026-12-30):
// each mode is a driver here. A ZPL label is one format:
//
//   ^XA^PW<dots wide>^LL<dots long>^LH0,0
//   ^FO0,<y>^GFA,<bytes>,<bytes>,<bytes per row>,<hex>^FS     (1 bit = black)
//   ^XZ
//
// ^XA .. ^XZ cannot be given up half way without commands that differ
// between makers, so a ZPL label is kept whole (1 bit per dot: 124 KB for
// 4 x 6 in) and sent when the page is complete; one cut short sends nothing.
//
// ZPL has printed on an RP425 (USB 0fe6:8800, the same ids in both modes, so
// the drivers are told apart by the model string). TSPL has not been tried
// on the printer: its gap, direction and bit polarity are from the
// language's description (see AGENTS.md).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "printer_driver.h"

#define TSPL_DPI 203
#define HEAD_DOTS 832       // 104 mm print head: wider pages are cropped on the right
#define HEAD_BYTES (HEAD_DOTS / 8)
#define MAX_ROWS 9600       // 1.2 m of label: the sanity limit for SIZE
#define ZPL_MAX_ROWS 3248   // 16 in: a ZPL label is buffered whole (422 KB at most)
#define BAND 32             // rows per BITMAP command (3.3 KB buffer)
#define GAP_MM 3

// ink where darkness (after the stretch) > BAYER, scaled to 1..253
static const uint8_t BAYER[8][8] = {
    {0, 32, 8, 40, 2, 34, 10, 42},  {48, 16, 56, 24, 50, 18, 58, 26}, {12, 44, 4, 36, 14, 46, 6, 38},
    {60, 28, 52, 20, 62, 30, 54, 22}, {3, 35, 11, 43, 1, 33, 9, 41},  {51, 19, 59, 27, 49, 17, 57, 25},
    {15, 47, 7, 39, 13, 45, 5, 37},   {63, 31, 55, 23, 61, 29, 53, 21},
};
#define STRETCH_LO 51       // darkness up to here is white (20 %)
#define STRETCH_HI 204      // from here black (80 %)

#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#define PAGE_MALLOC(n) heap_caps_malloc_prefer((n), 2, MALLOC_CAP_SPIRAM, MALLOC_CAP_DEFAULT)
#else
#define PAGE_MALLOC(n) malloc(n)
#endif

typedef enum { LANG_TSPL, LANG_ZPL } lang_t;

typedef struct {
    printer_io_t io;
    lang_t lang;
    uint8_t *page;              // ZPL: the label's rows so far (1 = white, as the bands)
    uint8_t thresh[8][8];
    uint8_t curve[256];         // darkness -> stretched darkness
    int src_w, bytes_pp;
    int width, bytes, height;   // the label in dots
    int y;                      // rows taken so far on this page
    bool in_page;
    int err;
    uint8_t band[BAND * HEAD_BYTES];
    int band_y;                 // the page row of the band's first row
    int band_rows;              // rows in the band
    int band_first, band_last;  // its inked rows, first > last: none
    uint32_t labels, bitmaps, inked_rows, bytes_out;
} tspl_job_t;

static const printer_paper_t PAPERS[] = {
    {"4 x 6 in", "na_index-4x6_4x6in", 10160, 15240},
    {"100 x 150 mm", "om_small-photo_100x150mm", 10000, 15000},
    {"4 x 4 in", "oe_label-4x4_4x4in", 10160, 10160},
    {"4 x 3 in", "oe_label-4x3_4x3in", 10160, 7620},
    {"4 x 2 in", "oe_label-4x2_4x2in", 10160, 5080},
};

static int out(tspl_job_t *j, const void *data, size_t len)
{
    if (!j->err && j->io.write(j->io.ctx, data, len) < 0)
        j->err = -1;
    j->bytes_out += (uint32_t)len;
    return j->err;
}

static int outs(tspl_job_t *j, const char *s)
{
    return out(j, s, strlen(s));
}

static void *job_begin(const printer_driver_t *d, const printer_io_t *io, int dpi, int paper, int sides)
{
    if (paper < 0 || paper >= d->npapers || dpi != TSPL_DPI)
        return NULL;
    tspl_job_t *j = calloc(1, sizeof(*j));
    if (!j)
        return NULL;
    j->io = *io;
    j->lang = (lang_t)(intptr_t)d->model;
    for (int y = 0; y < 8; y++)
        for (int x = 0; x < 8; x++)
            j->thresh[y][x] = (uint8_t)((2 * BAYER[y][x] + 1) * 255 / 128);    // 1..253
    for (int v = 0; v < 256; v++)
        j->curve[v] = v <= STRETCH_LO   ? 0
                      : v >= STRETCH_HI ? 255
                                        : (uint8_t)((v - STRETCH_LO) * 255 / (STRETCH_HI - STRETCH_LO));
    return j;
}

// the band's inked rows as one BITMAP command
static int band_flush(tspl_job_t *j)
{
    if (j->band_first <= j->band_last) {
        char cmd[48];
        int rows = j->band_last - j->band_first + 1;
        snprintf(cmd, sizeof(cmd), "BITMAP 0,%d,%d,%d,0,", j->band_y + j->band_first, j->bytes, rows);
        outs(j, cmd);
        out(j, j->band + (size_t)j->band_first * j->bytes, (size_t)rows * j->bytes);
        outs(j, "\r\n");
        j->bitmaps++;
    }
    j->band_y += j->band_rows;
    j->band_rows = 0;
    j->band_first = BAND;
    j->band_last = -1;
    return j->err;
}

static int page_begin(void *job, int src_w, int src_h, int bytes_pp)
{
    tspl_job_t *j = job;
    if (src_w <= 0 || src_h <= 0)
        return -1;
    j->src_w = src_w;
    j->bytes_pp = bytes_pp;
    j->width = src_w > HEAD_DOTS ? HEAD_DOTS : src_w;
    j->bytes = (j->width + 7) / 8;
    j->height = src_h > MAX_ROWS ? MAX_ROWS : src_h;
    if (j->lang == LANG_ZPL) {
        if (j->height > ZPL_MAX_ROWS)
            j->height = ZPL_MAX_ROWS;
        free(j->page);
        j->page = PAGE_MALLOC((size_t)j->bytes * j->height);
        if (!j->page)
            return -1;
        j->y = 0;
        j->in_page = true;
        return j->err;
    }
    j->y = 0;
    j->band_y = 0;
    j->band_rows = 0;
    j->band_first = BAND;
    j->band_last = -1;
    j->in_page = true;
    // the label's size in tenths of a mm
    int w10 = (j->width * 254 + TSPL_DPI / 2) / TSPL_DPI, h10 = (j->height * 254 + TSPL_DPI / 2) / TSPL_DPI;
    char cmd[128];
    snprintf(cmd, sizeof(cmd), "SIZE %d.%d mm,%d.%d mm\r\nGAP %d mm,0 mm\r\nDIRECTION 0,0\r\nREFERENCE 0,0\r\nCLS\r\n",
             w10 / 10, w10 % 10, h10 / 10, h10 % 10, GAP_MM);
    return outs(j, cmd);
}

// the next row of the page; px NULL = white
static int row(tspl_job_t *j, const uint8_t *px)
{
    uint8_t *bits = j->page ? j->page + (size_t)j->y * j->bytes : j->band + (size_t)j->band_rows * j->bytes;
    bool any = false;
    memset(bits, 0xff, j->bytes);
    if (px) {
        const uint8_t *t = j->thresh[j->y & 7];
        for (int x = 0; x < j->width; x++) {
            int g = j->bytes_pp == 3 ? (77 * px[3 * x] + 150 * px[3 * x + 1] + 29 * px[3 * x + 2] + 128) >> 8 : px[x];
            if (g != 255 && j->curve[255 - g] > t[x & 7]) {    // thresholds are 1..253
                bits[x >> 3] &= (uint8_t)~(0x80 >> (x & 7));
                any = true;
            }
        }
    }
    if (j->page) {
        j->inked_rows += any;
        j->y++;
        return j->err;
    }
    if (any) {
        if (j->band_first > j->band_rows)
            j->band_first = j->band_rows;
        j->band_last = j->band_rows;
        j->inked_rows++;
    }
    j->y++;
    if (++j->band_rows == BAND)
        return band_flush(j);
    return j->err;
}

static int page_line(void *job, int y, const uint8_t *px)
{
    tspl_job_t *j = job;
    // source lines arrive in order; a gap is white
    while (j->y < y && j->y < j->height)
        if (row(j, NULL))
            return -1;
    if (y == j->y && j->y < j->height)
        return row(j, px) ? -1 : 0;
    return 0;
}

// The buffered label as one ZPL format: a graphic field for the inked rows of
// every BAND rows.
static int zpl_send(tspl_job_t *j)
{
    static const char HEX[] = "0123456789ABCDEF";
    char cmd[64], hex[2 * HEAD_BYTES];
    snprintf(cmd, sizeof(cmd), "^XA^PW%d^LL%d^LH0,0\r\n", j->width, j->height);
    outs(j, cmd);
    for (int y0 = 0; y0 < j->y && !j->err; y0 += BAND) {
        int y1 = y0 + BAND < j->y ? y0 + BAND : j->y, first = -1, last = -1;
        for (int y = y0; y < y1; y++) {
            const uint8_t *r = j->page + (size_t)y * j->bytes;
            bool any = false;
            for (int b = 0; b < j->bytes && !any; b++)
                any = r[b] != 0xff;
            if (any) {
                if (first < 0)
                    first = y;
                last = y;
            }
        }
        if (first < 0)
            continue;
        int total = (last - first + 1) * j->bytes;
        snprintf(cmd, sizeof(cmd), "^FO0,%d^GFA,%d,%d,%d,", first, total, total, j->bytes);
        outs(j, cmd);
        for (int y = first; y <= last; y++) {
            const uint8_t *r = j->page + (size_t)y * j->bytes;
            for (int b = 0; b < j->bytes; b++) {
                uint8_t v = (uint8_t)~r[b];         // ZPL: 1 = black
                hex[2 * b] = HEX[v >> 4];
                hex[2 * b + 1] = HEX[v & 15];
            }
            out(j, hex, 2 * (size_t)j->bytes);
        }
        outs(j, "^FS\r\n");
        j->bitmaps++;
    }
    return outs(j, "^XZ\r\n");
}

static int page_end(void *job)
{
    tspl_job_t *j = job;
    if (j->lang == LANG_ZPL) {
        j->in_page = false;
        j->labels++;
        return zpl_send(j) ? -1 : 0;
    }
    band_flush(j);          // rows that never came are white: nothing to send
    j->in_page = false;
    j->labels++;
    return outs(j, "PRINT 1,1\r\n") ? -1 : 0;
}

// Also ends a job cut short (an error, a cancel, a client that went away):
// the label in progress is not printed; what the printer holds of it is cleared.
static int job_end(void *job)
{
    tspl_job_t *j = job;
    if (j->in_page && j->lang == LANG_TSPL)
        outs(j, "CLS\r\n");
    int ret = j->err ? -1 : 0;
    free(j->page);
    free(j);
    return ret;
}

static void job_stats(void *job, char *buf, size_t n)
{
    tspl_job_t *j = job;
    snprintf(buf, n, "%u labels, %u bitmaps, %u inked rows, %u bytes to the printer", (unsigned)j->labels,
             (unsigned)j->bitmaps, (unsigned)j->inked_rows, (unsigned)j->bytes_out);
}

// The button's test label (4 x 6 in): a frame 1 mm inside the edges, a gray
// ramp in 11 steps, lines 1, 2 and 4 dots wide, a 2 mm checkerboard and bars
// across the feed direction. No text (no font here).
static int test_page(const printer_driver_t *d, const printer_io_t *io, int dpi, const char *label)
{
    tspl_job_t *j = job_begin(d, io, dpi, 0, PRINTER_SIDES_ONE);
    if (!j)
        return -1;
    int w = (int)((long)d->papers[0].width * dpi / 2540), h = (int)((long)d->papers[0].height * dpi / 2540);
    uint8_t *line = malloc(w);
    int ret = line ? page_begin(j, w, h, 1) : -1;
    int mm = dpi * 10 / 254;        // dots in 1 mm (rounded down)
    for (int y = 0; y < h && !ret; y++) {
        memset(line, 255, w);
        int fx0 = mm, fx1 = w - mm, fy0 = mm, fy1 = h - mm;
        if (y >= fy0 && y < fy1)
            for (int x = fx0; x < fx1; x++)
                if (y < fy0 + mm / 2 || y >= fy1 - mm / 2 || x < fx0 + mm / 2 || x >= fx1 - mm / 2)
                    line[x] = 0;
        int band = (y - 10 * mm) / (25 * mm);       // 25 mm rows from 10 mm down
        bool in_band = y >= 10 * mm && (y - 10 * mm) % (25 * mm) < 20 * mm;
        if (in_band && band == 0) {                 // gray ramp
            for (int s = 0; s < 11; s++)
                for (int x = 6 * mm + s * 8 * mm; x < 6 * mm + s * 8 * mm + 7 * mm && x < w; x++)
                    line[x] = (uint8_t)(255 - s * 255 / 10);
        } else if (in_band && band == 1) {          // lines 1, 2, 4 dots wide, as far apart
            for (int x = 6 * mm; x < w - 6 * mm; x++) {
                int k = (x - 6 * mm) / (30 * mm), p = 1 << k;
                if (k < 3 && ((x - 6 * mm) / p) % 2 == 0)
                    line[x] = 0;
            }
        } else if (in_band && band == 2) {          // 2 mm checkerboard
            for (int x = 6 * mm; x < w - 6 * mm; x++)
                if (((x / (2 * mm)) + (y / (2 * mm))) % 2 == 0)
                    line[x] = 0;
        } else if (in_band && band == 3) {          // bars across the feed: 1 mm on, 1 mm off
            if (((y - 10 * mm) / mm) % 2 == 0)
                memset(line + 6 * mm, 0, w - 12 * mm);
        }
        ret = page_line(j, y, line);
        if ((y & 63) == 63 && io->progress)
            io->progress(io->ctx, y + 1, h);
    }
    free(line);
    if (!ret)
        ret = page_end(j);
    int end = job_end(j);
    return ret ? -1 : end;
}

// Rongta RP425: 203 dpi, labels up to 104 mm wide, printed edge to edge.
// Seen on USB (2026-12-30): 0fe6:8800 "RONGTA" "RP425", in ZPL mode with the
// Device ID "MFG:;CMD:ZPL;MODEL:RP425(ZPL 203DPI);COMMENT:4Inch;CLS:PRINTER;
// ACTIVE COMMAND:ZPL;". The USB ids are the same in both modes (so they are
// not matched on): the ZPL driver takes that model name, the TSPL driver any
// other name that starts with "RP425" (the Windows driver's is "RP425(TSPL
// 203DPI)").
#define RP425(sym, id_, mdl, prefix, lang)                                                         \
    const printer_driver_t sym = {                                                                 \
        .id = id_,                                                                                 \
        .make_model = "Rongta RP425",                                                              \
        .usb_mfg = "Rongta",                                                                       \
        .usb_mdl = mdl,                                                                            \
        .usb_mdl_prefix = prefix,                                                                  \
        .color = false,                                                                            \
        .scanner = PRINTER_SCANNER_NONE,                                                                     \
        .resolutions = {TSPL_DPI},                                                                 \
        .nresolutions = 1,                                                                         \
        .papers = PAPERS,                                                                          \
        .npapers = sizeof(PAPERS) / sizeof(PAPERS[0]),                                             \
        .model = (const void *)(intptr_t)(lang),                                                   \
        .job_begin = job_begin,                                                                    \
        .page_begin = page_begin,                                                                  \
        .page_line = page_line,                                                                    \
        .page_end = page_end,                                                                      \
        .job_end = job_end,                                                                        \
        .job_stats = job_stats,                                                                    \
        .test_page = test_page,                                                                    \
    }
RP425(rongta_rp425_driver, "rongta-rp425", "RP425", true, LANG_TSPL);
RP425(rongta_rp425_zpl_driver, "rongta-rp425-zpl", "RP425(ZPL 203DPI)", false, LANG_ZPL);
