// Brother host-based laser printers ("HBP" in their IEEE 1284 CMD, e.g. the
// HL-2140): the job stream for 1-bit pages. Portable C, no allocation after
// init.
//
// The stream (as the open brlaser driver sends it, and byte-identical to it:
// tools/compare_brlaser.py):
//   128 NUL bytes, ESC %-12345X @PJL, @PJL JOB NAME="..."
//   per page (the settings only when they change, so once per job here):
//     ESC %-12345X @PJL, @PJL SET RAS1200MODE / RESOLUTION / ECONOMODE /
//     SOURCETRAY / MEDIATYPE / PAPER / PAGEPROTECT / ORIENTATION,
//     @PJL ENTER LANGUAGE = PCL, ESC E, ESC &l<copies>X
//     ESC *b1030m, blocks of lines, "1030M" FF
//   ESC %-12345X @PJL, @PJL EOJ NAME="...", ESC %-12345X
// A block: "<n>w" NUL <line count>, then the lines (n = their bytes + 2, at
// most 16350). A line (1 bit per pixel, MSB first, 1 = toner):
//   0xFF                  blank
//   <edits> <edit>...     changes against the line above (0 edits: the same)
// The first line of each band of 64, and a line that starts a new block,
// is coded against nothing: 1 edit replacing the whole line. Edits, each
// after skipping `offset` unchanged bytes from the end of the previous one:
//   0ooo occc  bytes...   replace c+1 bytes
//   1oocc ccc  value      repeat value c+2 times
// An offset or count at its field's maximum (15 / 7, 3 / 31) continues in
// extra bytes: 255 each while >= 255, then the rest (0..254).
#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define HBP_MAX_LINE_BYTES 1280     // 600 dpi up to 54 cm; 1200 dpi up to 27 cm
#define HBP_BLOCK_MAX 16350         // a block's line bytes stay below this
#define HBP_BAND_LINES 64

typedef int (*hbp_sink_t)(void *user, const uint8_t *data, size_t len);

typedef struct {
    hbp_sink_t sink;
    void *user;
    char name[80];          // PJL job name (plain ASCII)
    const char *paper;      // PJL paper: "A4", "LETTER"
    int dpi;                // 300, 600 or 1200
    int bytes;              // bytes per line of the current page
    int line;               // lines of the current page so far
    int pages;
    uint8_t *ref;           // the line above
    uint8_t *enc;           // one encoded line
    uint8_t *block;         // the current block
    int block_bytes, block_lines;
    int err;                // first sink error, sticky
    uint64_t bytes_out;
} hbp_job_t;

// Starts a job (writes nothing yet). name: the PJL job name; paper: the PJL
// paper name. 0, or -1 when out of memory.
int hbp_job_init(hbp_job_t *j, hbp_sink_t sink, void *user, const char *name, int dpi, const char *paper);
// A page of `bytes` bytes per line; the job header comes with the first page.
int hbp_page_begin(hbp_job_t *j, int bytes);
// The page's next line (`bytes` bytes, 1 = toner); NULL = blank.
int hbp_page_line(hbp_job_t *j, const uint8_t *bits);
// Ends the page (prints it).
int hbp_page_end(hbp_job_t *j);
// Ends the job (after at least one page; nothing otherwise) and frees it.
int hbp_job_end(hbp_job_t *j);
// Frees without ending the job.
void hbp_job_free(hbp_job_t *j);

// Encodes one line against ref (NULL: against nothing) into out, which holds
// at least 2 * n + 64 bytes. Returns the encoded size.
size_t hbp_encode_line(const uint8_t *line, const uint8_t *ref, int n, uint8_t *out);

#ifdef __cplusplus
}
#endif
