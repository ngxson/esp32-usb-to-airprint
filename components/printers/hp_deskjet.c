// HP Deskjet 2540 series (hp_pcl3gui.h): 24-bit RGB rows in PCL3GUI, as
// HPLIP's hpcups sends them for this model (hp-deskjet_2540_series.ppd:
// hpPrinterLanguage pcl3gui2). The printer converts and screens the colours
// itself, so a page is only cropped to the printable area and compressed.
//
// Modes (the PPD's OutputMode for plain paper): 300 dpi = Draft (quality
// -2), 600 dpi = Best (quality 1). The PPD's default, Normal, is 600 x 300
// dpi, which the square-dpi driver interface does not offer.
//
// Geometry (PPD HWMargins 9 41.04 9 4.32 pt, HPMechOffset 60): raster column
// 0 is 1/8 in from the left edge of the paper, the rows are as wide as the
// PPD's ImageableArea (A4 577.44 pt, Letter 594 pt), and the first row sits
// at the printer's top offset of 60/1000 in (4.32 pt: ESC *p0Y). The rows
// stop at the bottom margin (41.04 pt).
//
// No status: the printer reports it as LEDM XML over HTTP on another USB
// interface (not read); out of paper still comes from the USB port status.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "hp_pcl3gui.h"
#include "printer_driver.h"

#define MECH_OFFSET 60          // 1/1000 in: HPMechOffset, the top margin

typedef struct {
    int pcl_id;                 // ESC &l#A
    int width_pt100;            // the printable width, 1/100 pt
    int height_pt100;           // the printable height, 1/100 pt
} hp_paper_t;

static const printer_paper_t PAPERS[] = {
    {"A4", "iso_a4_210x297mm", 21000, 29700},
    {"Letter", "na_letter_8.5x11in", 21590, 27940},
};
// the PPD's ImageableArea: A4 9 41.04 586.44 837.36, Letter 9 41.04 603 787.68
static const hp_paper_t HP_PAPERS[] = {
    {26, 57744, 79632},
    {2, 59400, 74664},
};

typedef struct {
    printer_io_t io;
    pcl3gui_job_t pcl;
    int dpi;
    int x0, y0;             // the printable area's corner in source pixels
    int width, height;      // the printable area in pixels
    int src_w, bytes_pp;
    int row;                // rows of the printable area given to the encoder
    bool in_page;
} hp_job_t;

static int sink(void *user, const uint8_t *data, size_t len)
{
    const printer_io_t *io = user;
    return io->write(io->ctx, data, len) < 0 ? -1 : 0;
}

static void *job_begin(const printer_driver_t *d, const printer_io_t *io, int dpi, int paper, int sides)
{
    if (paper < 0 || paper >= d->npapers || (dpi != 300 && dpi != 600))
        return NULL;
    hp_job_t *j = calloc(1, sizeof(*j));
    if (!j)
        return NULL;
    const hp_paper_t *p = &HP_PAPERS[paper];
    j->io = *io;
    j->dpi = dpi;
    j->x0 = dpi / 8;
    j->y0 = MECH_OFFSET * dpi / 1000;
    j->width = (int)((long)p->width_pt100 * dpi / 7200);   // A4 4812 / 2406, Letter 4950 / 2475
    j->height = (int)((long)p->height_pt100 * dpi / 7200); // A4 6636 / 3318, Letter 6222 / 3111
    pcl3gui_settings_t s = {
        .dpi = dpi,
        .quality = dpi == 600 ? 1 : -2,
        .media_source = 7,
        .media_type = 0,
        .media_subtype = 0,
        .paper = p->pcl_id,
        .width = j->width,
        .top = 0,
    };
    if (pcl3gui_job_init(&j->pcl, sink, &j->io, "AirPrint", &s)) {
        free(j);
        return NULL;
    }
    return j;
}

static int page_begin(void *job, int src_w, int src_h, int bytes_pp)
{
    hp_job_t *j = job;
    if (bytes_pp != 1 && bytes_pp != 3)
        return -1;
    j->src_w = src_w;
    j->bytes_pp = bytes_pp;
    j->row = 0;
    j->in_page = true;
    return pcl3gui_page_begin(&j->pcl) ? -1 : 0;
}

static int page_line(void *job, int y, const uint8_t *px)
{
    hp_job_t *j = job;
    int r = y - j->y0;          // the printable area's row
    if (r < 0 || r >= j->height)
        return 0;
    // source lines arrive in order; a gap is white
    while (j->row < r) {
        if (pcl3gui_page_row(&j->pcl, NULL))
            return -1;
        j->row++;
    }
    j->row++;
    if (!px)
        return pcl3gui_page_row(&j->pcl, NULL) ? -1 : 0;
    uint8_t *out = pcl3gui_row_buffer(&j->pcl);
    int n = j->src_w - j->x0;   // source pixels inside the row
    if (n > j->width)
        n = j->width;
    if (n < 0)
        n = 0;
    const uint8_t *s = px + (size_t)j->x0 * j->bytes_pp;
    if (j->bytes_pp == 3) {
        memcpy(out, s, (size_t)n * 3);
    } else {
        for (int x = 0; x < n; x++)
            out[3 * x] = out[3 * x + 1] = out[3 * x + 2] = s[x];
    }
    memset(out + (size_t)n * 3, 0xff, (size_t)(j->width - n) * 3);
    return pcl3gui_page_row(&j->pcl, out) ? -1 : 0;
}

static int page_end(void *job)
{
    hp_job_t *j = job;
    // the rest of the printable area is white (only counted: a page with
    // nothing on it still sends one row, as hpcups)
    while (j->row < j->height && !pcl3gui_page_row(&j->pcl, NULL))
        j->row++;
    j->in_page = false;
    return pcl3gui_page_end(&j->pcl) ? -1 : 0;
}

static int job_end(void *job)
{
    hp_job_t *j = job;
    // a cancel or an error mid-page: finish the page so the sheet comes out
    if (j->in_page && !j->pcl.err)
        page_end(j);
    int ret = pcl3gui_job_end(&j->pcl) ? -1 : 0;
    free(j);
    return ret;
}

// An aborted job: hpcups' cancel (zeros then UEL), the page is not finished
static int job_abort(void *job)
{
    hp_job_t *j = job;
    int ret = pcl3gui_job_cancel(&j->pcl) ? -1 : 0;
    free(j);
    return ret;
}

static void job_stats(void *job, char *buf, size_t n)
{
    hp_job_t *j = job;
    snprintf(buf, n, "%u rows sent, %llu bytes to the printer", (unsigned)j->pcl.rows_sent,
             (unsigned long long)j->pcl.bytes_out);
}

// The button's test page (A4): a frame 1 mm inside the printable area,
// ramps of cyan, magenta, yellow, red, green, blue and gray in 11 steps
// (0 to 100 %), a gray ramp from white to black across the page, fine lines
// and a checkerboard. No text (there is no font here).
static int test_page(const printer_driver_t *d, const printer_io_t *io, int dpi, const char *label)
{
    hp_job_t *j = job_begin(d, io, dpi, 0, PRINTER_SIDES_ONE);
    if (!j)
        return -1;
    int w = (int)((long)d->papers[0].width * dpi / 2540), h = (int)((long)d->papers[0].height * dpi / 2540);
    uint8_t *line = malloc((size_t)w * 3);
    int ret = line ? page_begin(j, w, h, 3) : -1;
    int mm = dpi * 10 / 254;        // pixels in 1 mm (rounded down)
    // the printable area, as the driver crops it
    int fx0 = j->x0 + mm, fx1 = j->x0 + j->width - mm;
    int fy0 = j->y0 + mm, fy1 = j->y0 + j->height - mm;
    static const uint8_t RAMPS[7][3] = {
        {0, 255, 255}, {255, 0, 255}, {255, 255, 0}, {255, 0, 0}, {0, 255, 0}, {0, 0, 255}, {0, 0, 0},
    };
    for (int y = 0; y < h && !ret; y++) {
        memset(line, 255, (size_t)w * 3);
        if (y >= fy0 && y < fy1) {
            for (int x = fx0; x < fx1; x++)
                if (y < fy0 + mm / 2 || y >= fy1 - mm / 2 || x < fx0 + mm / 2 || x >= fx1 - mm / 2)
                    memset(line + 3 * x, 0, 3);
        }
        int band = (y - 20 * mm) / (16 * mm);       // 16 mm rows from 20 mm down
        bool in_band = y >= 20 * mm && (y - 20 * mm) % (16 * mm) < 12 * mm;
        if (in_band && band < 7) {                  // a ramp of one colour, 11 steps
            for (int s = 0; s < 11; s++) {
                int v = s * 255 / 10;               // 0 % .. 100 % of the colour
                uint8_t c[3];
                for (int k = 0; k < 3; k++)
                    c[k] = (uint8_t)(255 - (255 - RAMPS[band][k]) * v / 255);
                for (int x = 15 * mm + s * 16 * mm; x < 15 * mm + s * 16 * mm + 14 * mm && x < w; x++)
                    memcpy(line + 3 * x, c, 3);
            }
        } else if (in_band && band == 7) {          // white to black, smooth
            for (int x = 15 * mm; x < w - 15 * mm; x++)
                memset(line + 3 * x, 255 - (x - 15 * mm) * 255 / (w - 30 * mm - 1), 3);
        } else if (in_band && band == 8) {          // lines 1, 2, 4 pixels wide, as far apart
            for (int x = 15 * mm; x < w - 15 * mm; x++) {
                int k = (x - 15 * mm) / (60 * mm), p = 1 << k;
                if (k < 3 && ((x - 15 * mm) / p) % 2 == 0)
                    memset(line + 3 * x, 0, 3);
            }
        } else if (in_band && band == 9) {          // 2 mm checkerboard, red and blue
            for (int x = 15 * mm; x < w - 15 * mm; x++)
                if (((x / (2 * mm)) + (y / (2 * mm))) % 2 == 0)
                    memcpy(line + 3 * x, ((x / (2 * mm)) & 2) ? RAMPS[3] : RAMPS[5], 3);
        }
        ret = page_line(j, y, line);
        if ((y & 63) == 63 && io->progress)
            io->progress(io->ctx, y + 1, h);
    }
    free(line);
    int end = job_end(j);
    return ret ? -1 : end;
}

// Deskjet 2540 series (2540 to 2546R: HPLIP's deskjet_2540_series). USB
// 03f0:c211; the printer is interface 1 (7/1/2).
const printer_driver_t hp_deskjet2540_driver = {
    .id = "hp-deskjet2540",
    .make_model = "HP Deskjet 2540 series",
    .usb_mfg = "HP",
    .usb_mdl = "Deskjet 2540 series",
    .usb_vid = 0x03f0,
    .usb_pid = 0xc211,
    .color = true,
    .scanner = false,
    .resolutions = {300, 600},
    .nresolutions = 2,
    .papers = PAPERS,
    .npapers = 2,
    .margin_left = 318,         // 9 pt
    .margin_right = 318,        // 9 pt
    .margin_top = 152,          // 4.32 pt
    .margin_bottom = 1448,      // 41.04 pt
    .job_begin = job_begin,
    .page_begin = page_begin,
    .page_line = page_line,
    .page_end = page_end,
    .job_end = job_end,
    .job_abort = job_abort,
    .job_stats = job_stats,
    .test_page = test_page,
};
