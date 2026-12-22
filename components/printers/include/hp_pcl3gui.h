// HP PCL3GUI job stream (hpcups' "pcl3gui2" encapsulator, e.g. the Deskjet
// 2540 series): 24-bit RGB rows compressed with PCL mode 10, the printer
// does the colour conversion and the screening. Portable C, no allocation
// after init.
//
// The stream, as hpcups (HPLIP 3.26.10, Pcl3Gui2 + Mode10, without its
// optional lossy ErnieFilter) writes it:
//   ESC E, ESC %-12345X
//   @PJL SET STRINGCODESET=UTF8 \n, @PJL JOBNAME="<name>" \n    (hpcups also sends
//   comments, JOBATTR, TIMESTAMP and USERNAME lines: left out here)
//   @PJL ENTER LANGUAGE=PCL3GUI \n
//   per page (all of it again for every page):
//     ESC &l<source>H ESC &l<media type>M ESC &l<paper>A ESC *o<quality>M
//     ESC *o5W 0D 03 00 <subtype hi> <subtype lo>         media subtype
//     ESC *g12W 06 07 00 01 <h dpi> <v dpi> 0A 01 20 01   configure raster data:
//                                                         1 RGB component, mode 10, 32 bits
//     ESC &u<dpi>D ESC *t<dpi>R ESC *r<width>S ESC &l-2H
//     ESC *r1A ESC *p<top>Y
//     rows: ESC *b<n>W + n bytes of mode 10 (n = 0: the row equals the seed row);
//           white rows (all bytes 0xFF) are not sent: ESC *b<count>Y before the
//           next row that is (it also resets the seed row to white);
//           white rows at the end of the page are just dropped
//     ESC *rC FF
//   ESC E, ESC %-12345X
// A page with nothing on it sends one row, ESC *b0W. Cancel (hpcups'
// CancelJob): 4096 bytes, zeros ending in ESC %-12345X.
//
// Mode 10 (Mode10.cpp, "Bert" compression) codes a row of 3-byte pixels
// against the seed row (the row sent before; white after a reset), the
// lowest bit of blue ignored. Commands, each after skipping unchanged
// pixels:
//   0ssoo ccc   literal: o = seed pixels to copy first (3: + VLI), c + 1 pixels
//               (7: more, see below); s = where the first pixel comes from:
//               0 new (coded), 1 west (the pixel to the left), 2 north-east
//               (the seed's pixel to the right), 3 the cached colour (the last
//               new colour of the row, white at the start)
//   1ssoo ccc   run: c + 2 times one pixel (7: + VLI), s as above
// A coded pixel is 2 bytes 1rrrrrgg gggbbbbb (deltas against the seed pixel:
// r, g -16..15, b -32..30 in steps of 2) or 3 bytes 0rrrrrrr rggggggg gbbbbbbb
// (the pixel shifted right by 1). VLI: bytes added while each is 255. A long
// literal gives its extra count after its 8th pixel, then after every 255
// more, one byte each (min(255, pixels left)).
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PCL3GUI_MAX_WIDTH 5100      // pixels per row: 8.5 in at 600 dpi

// Worst case of one mode 10 row of `pixels` pixels (hpcups allows 1.5 x the
// raw row; a row never takes much more than 4 bytes per 3-byte pixel).
#define PCL3GUI_MODE10_MAX(pixels) ((size_t)(pixels) * 9 / 2 + 16)

typedef int (*pcl3gui_sink_t)(void *user, const uint8_t *data, size_t len);

// The page settings (the same for every page of a job)
typedef struct {
    int dpi;            // horizontal and vertical: 300 or 600
    int quality;        // ESC *o#M: -2 draft, 0 normal, 1 best, 2 photo
    int media_source;   // ESC &l#H: 7 auto, 1 main tray
    int media_type;     // ESC &l#M: 0 plain, 5 photo
    int media_subtype;  // ESC *o5W 0D 03: 0
    int paper;          // ESC &l#A: PCL paper id, 26 A4, 2 Letter
    int width;          // pixels per row (the printable width), ESC *r#S
    int top;            // ESC *p#Y: the first row, in rows below the printer's top offset
} pcl3gui_settings_t;

typedef struct {
    pcl3gui_sink_t sink;
    void *user;
    char name[80];          // PJL job name (plain ASCII)
    pcl3gui_settings_t s;
    int pages;
    bool in_page;
    bool data_sent;         // a row went out on this page
    bool seeded;            // the seed row is not white
    int skip;               // white rows not sent yet
    uint8_t *cur;           // the row being coded (width * 3)
    uint8_t *seed;          // the seed row
    uint8_t *out;           // one coded row
    int err;                // first sink error, sticky
    uint64_t bytes_out;
    uint32_t rows_sent;
} pcl3gui_job_t;

// Starts a job (writes nothing yet). 0, or -1 when out of memory or the
// settings are invalid.
int pcl3gui_job_init(pcl3gui_job_t *j, pcl3gui_sink_t sink, void *user, const char *name,
                     const pcl3gui_settings_t *s);
// A page; the job header comes with the first one.
int pcl3gui_page_begin(pcl3gui_job_t *j);
// The buffer of the next row (width * 3 bytes, RGB): fill it, then
// pcl3gui_page_row(j, buffer) sends it without a copy.
uint8_t *pcl3gui_row_buffer(pcl3gui_job_t *j);
// The page's next row (width * 3 bytes, RGB); NULL = white.
int pcl3gui_page_row(pcl3gui_job_t *j, const uint8_t *rgb);
// Ends the page (ejects it).
int pcl3gui_page_end(pcl3gui_job_t *j);
// Ends the job (after at least one page; nothing otherwise) and frees it.
int pcl3gui_job_end(pcl3gui_job_t *j);
// Abandons the job as hpcups' cancel does (4096 bytes ending in a UEL: the
// printer drops a row cut short) and frees it.
int pcl3gui_job_cancel(pcl3gui_job_t *j);
// Frees without ending the job.
void pcl3gui_job_free(pcl3gui_job_t *j);

// Codes one row of `pixels` (>= 2) RGB pixels against seed into out (at
// least PCL3GUI_MODE10_MAX(pixels) bytes); returns the size (0: the row
// equals the seed). Clears the blue LSB of the row's last pixel, as hpcups.
size_t pcl3gui_mode10(uint8_t *row, const uint8_t *seed, int pixels, uint8_t *out);

#ifdef __cplusplus
}
#endif
