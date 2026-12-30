// Host-side harness for components/canon_bjl (built with plain cc, no IDF).
//
//   bjl_host testpage <300|600> out.prn     render the firmware's test page job
//   bjl_host encode [--model MG2900] <300|600> <a4|letter> out.prn page1.raw [page2.raw ...]
//                                           encode raw planes (per line: C,M,Y,K
//                                           line_bytes each), one file per page,
//                                           for a model of canon_bjl.h (default MG2400)
//   bjl_host selftest                       PackBits / framing unit tests, and the
//                                           printer drivers' test pages against testpage
//   bjl_host hbp <600|1200> <a4|letter> out.prn page1.pbm [page2.pbm ...]
//                                           Brother job from 1-bit pages (P4 PBM)
//   bjl_host driver <id> <dpi> out.prn      a driver's own test page
//   bjl_host pcl3gui <300|600> <a4|letter> out.prn page1.ppm [page2.ppm ...]
//                                           HP PCL3GUI job from printable-area RGB pages (P6 PPM)

//   bjl_host tp732h-check capture.prn...    the TP732H driver against streams captured
//                                           from its Windows driver (tools/testdata/tp732h)
#define _GNU_SOURCE     // memmem
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "brother_hbp.h"
#include "hp_pcl3gui.h"
#include "canon_bjl.h"
#include "printer_driver.h"
#include "testpage.h"

static int file_sink(void *user, const uint8_t *data, size_t len)
{
    return fwrite(data, 1, len, (FILE *)user) == len ? 0 : -1;
}

static bjl_mode_id_t parse_mode(const char *s)
{
    return atoi(s) == 600 ? BJL_MODE_600DPI : BJL_MODE_300DPI;
}

typedef struct {
    FILE *f;
    uint32_t crc;
} out_t;

static int crc_sink(void *user, const uint8_t *data, size_t len)
{
    *(uint32_t *)user = bjl_crc32(*(uint32_t *)user, data, len);
    return 0;
}

static int crc_write(void *ctx, const uint8_t *data, size_t len)
{
    return crc_sink(ctx, data, len);
}

static int file_crc_sink(void *user, const uint8_t *data, size_t len)
{
    out_t *o = user;
    o->crc = bjl_crc32(o->crc, data, len);
    return fwrite(data, 1, len, o->f) == len ? 0 : -1;
}

// Same call sequence and page content as the firmware's dry run, so the CRC
// printed here must match the one the ESP32 logs.
static int cmd_testpage(bjl_mode_id_t mode, const char *out_path)
{
    out_t o = {fopen(out_path, "wb"), 0};
    if (!o.f)
        return 1;
    bjl_job_t job;
    testpage_t tp;
    if (bjl_job_init(&job, BJL_MODEL_MG2400, mode, BJL_PAPER_A4, file_crc_sink, &o))
        return 1;
    char info1[64];
    testpage_format_mode(&job, info1, sizeof(info1));
    if (testpage_init(&tp, &job, info1, TESTPAGE_DRYRUN_INFO))
        return 1;

    clock_t t0 = clock();
    bjl_emit_start_job(&job);
    bjl_emit_mode_shift(&job);
    bjl_page_begin(&job);
    for (int y = 0; y < job.height; y++)
        bjl_page_add_line(&job, testpage_render_line(&tp, y));
    bjl_page_end(&job);
    int err = bjl_emit_end_job(&job);
    double secs = (double)(clock() - t0) / CLOCKS_PER_SEC;
    printf("testpage %s: %dx%d dots, %u bytes, crc32 %08x, err=%d, %.2fs host cpu\n", job.mode->name,
           job.width, job.height, (unsigned)job.bytes_out, (unsigned)o.crc, err, secs);
    testpage_free(&tp);
    bjl_job_free(&job);
    fclose(o.f);
    return err != 0;
}

static int cmd_encode(bjl_model_id_t model, bjl_mode_id_t mode, bjl_paper_id_t paper, const char *out_path,
                      int npages, char **pages)
{
    FILE *out = fopen(out_path, "wb");
    if (!out)
        return 1;
    bjl_job_t job;
    if (bjl_job_init(&job, model, mode, paper, file_sink, out))
        return 1;
    uint8_t *buf[4];
    for (int c = 0; c < 4; c++)
        buf[c] = malloc(job.line_bytes[c]);
    bjl_emit_start_job(&job);
    bjl_emit_mode_shift(&job);
    for (int pg = 0; pg < npages; pg++) {
        FILE *in = fopen(pages[pg], "rb");
        if (!in)
            return 1;
        bjl_page_begin(&job);
        int lines = 0;
        for (;;) {
            int ok = 1;
            for (int c = 0; c < 4 && ok; c++)
                ok = fread(buf[c], 1, job.line_bytes[c], in) == (size_t)job.line_bytes[c];
            if (!ok)
                break;
            bjl_page_add_line(&job, (const uint8_t *const *)buf);
            lines++;
        }
        bjl_page_end(&job);
        fclose(in);
        printf("page %d: %d lines\n", pg + 1, lines);
    }
    int err = bjl_emit_end_job(&job);
    printf("encoded %d page(s) -> %u bytes, err=%d\n", npages, (unsigned)job.bytes_out, err);
    for (int c = 0; c < 4; c++)
        free(buf[c]);
    bjl_job_free(&job);
    fclose(out);
    return err != 0;
}

// --- self tests ------------------------------------------------------------

// a P4 PBM: width, height and the 1-bit rows (MSB first, 1 = black)
#define PBM_MAX 1000000    // pixels per side

static bool pbm_space(int c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\v' || c == '\f';
}

// skips a # comment up to the CR or LF that ends it (consumed); false at EOF
static bool pbm_comment(FILE *f)
{
    int c;
    while ((c = fgetc(f)) != EOF && c != '\n' && c != '\r')
        ;
    return c != EOF;
}

// A PBM header number, after whitespace and # comments. The byte after it
// (whitespace, or a comment and its line end) is consumed: after the last
// number that is the one separator before the raster.
static bool pbm_number(FILE *f, int *v)
{
    int c;
    while ((c = fgetc(f)) != EOF) {
        if (c == '#') {
            if (!pbm_comment(f))
                return false;
        } else if (!pbm_space(c)) {
            break;
        }
    }
    if (c == EOF || c < '0' || c > '9')
        return false;
    *v = 0;
    for (; c >= '0' && c <= '9'; c = fgetc(f)) {
        if (*v > PBM_MAX / 10)
            return false;       // no page is that large; also keeps the row size arithmetic in range
        *v = *v * 10 + (c - '0');
    }
    if (*v > PBM_MAX)
        return false;
    if (c == '#')
        return pbm_comment(f);
    return pbm_space(c);
}

// "P4", width, height (comments allowed); the raster follows
static bool pbm_header(FILE *f, int *w, int *h)
{
    return fgetc(f) == 'P' && fgetc(f) == '4' && pbm_number(f, w) && pbm_number(f, h) && *w > 0 && *h > 0;
}

static uint8_t *read_pbm(const char *path, int *w, int *h)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    uint8_t *bits = NULL;
    if (pbm_header(f, w, h)) {
        size_t n = (size_t)((*w + 7) / 8) * *h;
        bits = malloc(n);
        if (bits && fread(bits, 1, n, f) != n) {
            free(bits);
            bits = NULL;
        }
    }
    fclose(f);
    return bits;
}

static int cmd_hbp(int dpi, const char *paper, const char *out_path, int npages, char **pages)
{
    FILE *f = fopen(out_path, "wb");
    hbp_job_t job;
    if (!f || hbp_job_init(&job, file_sink, f, "AirPrint", dpi, paper))
        return 1;
    for (int p = 0; p < npages; p++) {
        int w, h;
        uint8_t *bits = read_pbm(pages[p], &w, &h);
        if (!bits) {
            fprintf(stderr, "cannot read %s\n", pages[p]);
            hbp_job_free(&job);
            fclose(f);
            return 1;
        }
        int bpl = (w + 7) / 8;
        hbp_page_begin(&job, bpl);
        for (int y = 0; y < h; y++)
            hbp_page_line(&job, bits + (size_t)y * bpl);
        hbp_page_end(&job);
        free(bits);
    }
    int r = hbp_job_end(&job);
    if (fclose(f) != 0)     // a buffered write that failed: the stream is truncated
        r = 1;
    return r != 0;
}

static int file_write(void *ctx, const uint8_t *data, size_t len)
{
    return file_sink(ctx, data, len);
}

static int cmd_driver(const char *id, int dpi, const char *out_path)
{
    const printer_driver_t *d = printer_driver_find(id);
    FILE *f = fopen(out_path, "wb");
    if (!d || !d->test_page || !f)
        return 1;
    printer_io_t io = {.write = file_write, .ctx = f};
    int r = d->test_page(d, &io, dpi, TESTPAGE_DRYRUN_INFO);
    if (fclose(f) != 0)     // a buffered write that failed: the stream is truncated
        r = 1;
    return r != 0;
}

static size_t unpack(const uint8_t *in, size_t n, uint8_t *out)
{
    size_t i = 0, o = 0;
    while (i < n) {
        int8_t c = (int8_t)in[i++];
        if (c >= 0) {
            memcpy(out + o, in + i, c + 1);
            o += c + 1;
            i += c + 1;
        } else if (c != -128) {
            memset(out + o, in[i++], 1 - c);
            o += 1 - c;
        }
    }
    return o;
}

static int failures;
#define CHECK(cond, ...)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            printf("FAIL %s:%d: ", __FILE__, __LINE__);                                            \
            printf(__VA_ARGS__);                                                                   \
            printf("\n");                                                                          \
            failures++;                                                                            \
        }                                                                                          \
    } while (0)

static void roundtrip(const uint8_t *data, size_t len, const char *what)
{
    uint8_t *enc = malloc(BJL_PACKBITS_MAX(len)), *dec = malloc(len + 1);
    size_t n = bjl_packbits(data, len, enc);
    CHECK(n <= BJL_PACKBITS_MAX(len), "%s: encoded size %zu exceeds bound", what, n);
    for (size_t i = 0; i < n;) {        // 0x80 must never appear as a control byte
        int8_t c = (int8_t)enc[i];
        CHECK(c != -128, "%s: 0x80 control byte at %zu", what, i);
        i += c >= 0 ? (size_t)c + 2 : 2;
    }
    size_t m = unpack(enc, n, dec);
    CHECK(m == len && memcmp(dec, data, len) == 0, "%s: roundtrip mismatch (len %zu -> %zu)", what, len, m);
    free(enc);
    free(dec);
}

typedef struct {
    uint8_t *buf;
    size_t len, cap;
} mem_t;

static int mem_sink(void *user, const uint8_t *data, size_t len)
{
    mem_t *m = user;
    if (m->len + len > m->cap) {
        m->cap = (m->len + len) * 2;
        m->buf = realloc(m->buf, m->cap);
    }
    memcpy(m->buf + m->len, data, len);
    m->len += len;
    return 0;
}

static int fail_sink(void *user, const uint8_t *data, size_t len)
{
    (void)data;
    int *budget = user;
    *budget -= (int)len;
    return *budget < 0 ? -5 : 0;
}

// --- TP732H label printer (components/printers/tp_label.c) ------------------

// One page of a TP732H stream (format in tp_label.c) into 0/1 pixels, 640 per
// row. Returns the bytes it used, 0 if malformed.
static size_t tp_decode_page(const uint8_t *s, size_t n, uint8_t **pixels, int *rows)
{
    size_t i = 0;
    while (i < n && s[i] == 0)
        i++;
    const uint8_t *start = memmem(s + i, n - i, "@SPP\0@<", 7);
    if (i != 50 || !start)
        return 0;
    i = start - s + 7;
    if (i + 6 > n)
        return 0;
    uint32_t len = (uint32_t)s[i] << 24 | s[i + 1] << 16 | s[i + 2] << 8 | s[i + 3];
    *rows = s[i + 4] | s[i + 5] << 8;
    i += 6;
    size_t data = i;
    *pixels = calloc((size_t)*rows * 640, 1);
    for (int y = 0; y < *rows; y++) {
        if (i + 2 > n || memcmp(s + i, "#<", 2))
            return 0;
        i += 2;
        int x = 0;
        while (i + 2 <= n && memcmp(s + i, "#>", 2)) {
            int level = s[i] & 0x7f, count = s[i] & 0x80 ? s[i + 1] + 1 : 1;
            if (level > 2 || x + count > 640)
                return 0;
            memset(*pixels + (size_t)y * 640 + x, level != 0, count);
            x += count;
            i += s[i] & 0x80 ? 2 : 1;
        }
        if (x != 640 || i + 2 > n)
            return 0;
        i += 2;
    }
    if (i + 4 > n || memcmp(s + i, "@>\r\n", 4) || i + 4 - data - 92 != len)
        return 0;
    return i + 4;
}

// Each file is a stream captured from the Windows driver: its pixels, printed
// through our driver (with white rows below them, which it must drop), must
// give the same bytes.
static int cmd_tp_check(int nfiles, char **files)
{
    const printer_driver_t *d = printer_driver_find("tp732h");
    CHECK(d, "tp732h driver");
    for (int f = 0; d && f < nfiles; f++) {
        FILE *in = fopen(files[f], "rb");
        CHECK(in, "%s: cannot open", files[f]);
        if (!in)
            continue;
        mem_t want = {0}, got = {0};
        uint8_t chunk[4096];
        size_t r;
        while ((r = fread(chunk, 1, sizeof(chunk), in)) > 0)
            mem_sink(&want, chunk, r);
        fclose(in);

        printer_io_t io = {.write = mem_sink, .ctx = &got};
        void *job = d->job_begin(d, &io, 203, 0, PRINTER_SIDES_ONE);
        int pages = 0;
        for (size_t at = 0; at < want.len;) {
            uint8_t *px = NULL;
            int rows = 0;
            size_t used = tp_decode_page(want.buf + at, want.len - at, &px, &rows);
            CHECK(used, "%s: page %d does not decode", files[f], pages + 1);
            if (!used) {
                free(px);
                break;
            }
            uint8_t line[640];
            d->page_begin(job, 640, rows + 100, 1);
            for (int y = 0; y < rows + 100; y++) {
                bool white = y >= rows || !memchr(px + (size_t)y * 640, 1, 640);
                for (int x = 0; !white && x < 640; x++)
                    line[x] = px[(size_t)y * 640 + x] ? 0 : 255;
                d->page_line(job, y, white ? NULL : line);
            }
            d->page_end(job);
            free(px);
            at += used;
            pages++;
        }
        CHECK(d->job_end(job) == 0, "%s: job failed", files[f]);
        size_t k = 0;
        while (k < got.len && k < want.len && got.buf[k] == want.buf[k])
            k++;
        bool same = got.len == want.len && k == want.len;
        CHECK(same, "%s: %zu bytes, expected %zu (first difference at %zu)", files[f], got.len, want.len, k);
        if (same)
            printf("%s: %d page(s), %zu bytes, identical\n", files[f], pages, got.len);
        free(want.buf);
        free(got.buf);
    }
    return failures != 0;
}

// Decodes a Brother line (brother_hbp.h) onto ref, as the printer would: -1
// when malformed or not exactly `len` bytes long.
static int hbp_decode_line(const uint8_t *in, size_t len, uint8_t *ref, int n, bool fresh)
{
    size_t i = 0;
    if (len == 1 && in[0] == 0xff) {
        memset(ref, 0, n);
        return 0;
    }
    if (fresh)
        memset(ref, 0, n);
    int edits = in[i++], pos = 0;
    for (int e = 0; e < edits; e++) {
        if (i >= len)
            return -1;
        uint8_t c = in[i++];
        bool rep = c & 0x80;
        int off = rep ? (c >> 5) & 3 : (c >> 3) & 15, cnt = rep ? c & 31 : c & 7;
        int off_max = rep ? 3 : 15, cnt_max = rep ? 31 : 7;
        if (off == off_max)
            do {
                if (i >= len)
                    return -1;
                off += in[i];
            } while (in[i++] == 255);
        if (cnt == cnt_max)
            do {
                if (i >= len)
                    return -1;
                cnt += in[i];
            } while (in[i++] == 255);
        pos += off;
        int count = cnt + (rep ? 2 : 1);
        if (pos + count > n || i + (rep ? 1 : count) > len)
            return -1;
        if (rep)
            memset(ref + pos, in[i++], count);
        else {
            memcpy(ref + pos, in + i, count);
            i += count;
        }
        pos += count;
    }
    return i == len ? 0 : -1;
}

static uint32_t rng_state = 12345;
static uint32_t rng(void)
{
    rng_state = rng_state * 1103515245u + 12345u;
    return rng_state >> 8;
}

// the Brother line coding decoded back, for every kind of line
static void hbp_selftest(void)
{
    const printer_driver_t *d = printer_driver_find("brother-hl-l2300d");
    CHECK(d && d == printer_driver_match(0x04f9, 0x0061, ""), "HL-L2300D USB id");
    // check the first dot and blank padding after a short page
    for (int dpi = 300; d && dpi <= 600; dpi *= 2) {
        mem_t got = {0}, want = {0};
        printer_io_t io = {.write = mem_sink, .ctx = &got};
        void *job = d->job_begin(d, &io, dpi, 0, PRINTER_SIDES_ONE);
        CHECK(job != NULL, "HL-L2300D job at %d dpi", dpi);
        if (!job)
            continue;
        int origin = dpi == 300 ? 59 : 118;
        uint8_t line[120] = {0};
        line[origin + 1] = 255;
        CHECK(!d->page_begin(job, origin + 2, origin + 1, 1) &&
              !d->page_line(job, origin - 1, line) && !d->page_line(job, origin, line) &&
              !d->page_end(job), "HL-L2300D short page at %d dpi", dpi);
        CHECK(!d->job_end(job), "HL-L2300D job end");

        hbp_job_t ref;
        uint8_t dots[623] = {dpi == 300 ? 0xc0 : 0x80};
        CHECK(!hbp_job_init(&ref, mem_sink, &want, "AirPrint", 600, "LETTER"), "HL-L2300D reference");
        hbp_page_begin(&ref, sizeof(dots));
        for (int y = 0; y < 6600 - 118; y++)
            hbp_page_line(&ref, y < 600 / dpi ? dots : NULL);
        hbp_page_end(&ref);
        hbp_job_end(&ref);
        CHECK(got.len && got.len == want.len && !memcmp(got.buf, want.buf, got.len),
              "HL-L2300D origin and padding at %d dpi", dpi);
        free(got.buf);
        free(want.buf);

        uint32_t crc = 0, expected = dpi == 300 ? 0x184ba7de : 0xd88060ab;
        printer_io_t test_io = {.write = crc_write, .ctx = &crc};
        CHECK(!d->test_page(d, &test_io, dpi, TESTPAGE_DRYRUN_INFO) && crc == expected,
              "HL-L2300D test page at %d dpi: crc32 %08x, expected %08x", dpi, (unsigned)crc, (unsigned)expected);
    }

    enum { N = 638 };
    static uint8_t prev[N], line[N], dec[N], enc[2 * HBP_MAX_LINE_BYTES + 64];
    for (int t = 0; t < 4000; t++) {
        int kind = t % 8;
        memcpy(prev, line, N);
        switch (kind) {
        case 0: memset(line, 0, N); break;                                  // blank
        case 1: for (int i = 0; i < N; i++) line[i] = rng(); break;         // noise
        case 2: for (int i = 0; i < 40; i++) line[rng() % N] ^= 1 << (rng() % 8); break;  // few changes
        case 3: memset(line + rng() % N / 2, rng(), rng() % (N / 2)); break;  // runs
        case 4: for (int i = 0; i < N; i++) if (rng() % 3 == 0) line[i] = rng(); break;   // many edits (> 254)
        case 5: for (int i = 0; i < N; i++) line[i] = (i / (1 + t % 5)) & 1 ? 0xff : 0x00; break;
        case 6: break;                                                      // same as above
        case 7: line[N - 1] ^= 1; line[0] ^= 0x80; break;                   // both ends
        }
        bool fresh = t % 13 == 0;
        size_t n = hbp_encode_line(line, fresh ? NULL : prev, N, enc);
        memcpy(dec, prev, N);
        int r = hbp_decode_line(enc, n, dec, N, fresh);
        CHECK(r == 0 && !memcmp(dec, line, N), "hbp line %d (kind %d, fresh %d): decode %d, %s", t, kind, fresh, r,
              r ? "malformed" : "differs");
        CHECK(n <= N + 16, "hbp line %d: %zu bytes for %d", t, n, N);
        CHECK(n < 2 || enc[0] <= 254, "hbp line %d: %d edits", t, enc[0]);
    }
    // a whole page decoded back block by block: noise fills blocks before a
    // band ends (the "block full, start a fresh block" path), blank and
    // repeated lines in between
    {
        enum { W = 620, H = 300 };
        static uint8_t page[H][W], got[H][W], cur[W];
        for (int y = 0; y < H; y++)
            for (int x = 0; x < W; x++)
                page[y][x] = y % 50 == 7 ? 0 : y % 50 == 8 ? page[y - 1][x] : (uint8_t)rng();
        mem_t pm = {0};
        hbp_job_t pj;
        CHECK(hbp_job_init(&pj, mem_sink, &pm, "page", 600, "A4") == 0, "hbp page init");
        hbp_page_begin(&pj, W);
        for (int y = 0; y < H; y++)
            hbp_page_line(&pj, page[y]);
        hbp_page_end(&pj);
        hbp_job_end(&pj);
        const char *start = "\033*b1030m";
        uint8_t *p = pm.buf;
        size_t len = pm.len, i = 0;
        for (; i + 8 <= len && memcmp(p + i, start, 8); i++)
            ;
        i += 8;
        int y = 0, blocks = 0, full = 0;
        bool ok = i < len;
        while (ok && i < len && p[i] >= '0' && p[i] <= '9') {
            int size = 0;
            size_t at = i;
            while (p[i] >= '0' && p[i] <= '9')
                size = size * 10 + (p[i++] - '0');
            if (p[i] == 'M') {      // "1030M": the end of the page
                i = at;
                break;
            }
            ok = p[i] == 'w' && p[i + 1] == 0 && size >= 3 && size - 2 < HBP_BLOCK_MAX;
            int count = p[i + 2];
            i += 3;
            size_t end = i + size - 2;
            ok = ok && count >= 1 && count <= HBP_BAND_LINES && y % HBP_BAND_LINES + count <= HBP_BAND_LINES;
            full += count < HBP_BAND_LINES && y + count < H && (y + count) % HBP_BAND_LINES != 0;
            for (int k = 0; ok && k < count; k++) {
                // a block's first line stands on its own
                size_t n = 0;
                if (p[i] == 0xff)
                    n = 1;
                else {
                    // find the line's length by decoding into a scratch copy
                    for (n = 1; i + n <= end; n++) {
                        uint8_t tmp[W];
                        memcpy(tmp, cur, W);
                        if (hbp_decode_line(p + i, n, tmp, W, k == 0) == 0)
                            break;
                    }
                }
                ok = i + n <= end && hbp_decode_line(p + i, n, cur, W, k == 0) == 0 && y < H;
                if (ok)
                    memcpy(got[y++], cur, W);
                i += n;
            }
            ok = ok && i == end;
            blocks++;
        }
        CHECK(ok && y == H && !memcmp(got, page, sizeof(page)), "hbp page round trip: %d of %d lines, %s", y, H,
              ok ? "content differs" : "malformed");
        CHECK(full > 0, "hbp page: no block ended early (%d blocks): the full-block path is not covered", blocks);
        CHECK(i + 6 <= len && !memcmp(p + i, "1030M\f", 6), "hbp page end");
        free(pm.buf);
    }

    // the job frame
    mem_t m = {0};
    hbp_job_t job;
    CHECK(hbp_job_init(&job, mem_sink, &m, "a\"b", 600, "A4") == 0, "hbp init");
    hbp_page_begin(&job, 620);
    for (int y = 0; y < 200; y++)
        hbp_page_line(&job, y == 100 ? line : NULL);
    hbp_page_end(&job);
    hbp_job_end(&job);
    const char *head = "\033%-12345X@PJL\n@PJL JOB NAME=\"a b\"\n";
    CHECK(m.len > 128 && !memcmp(m.buf + 128, head, strlen(head)), "hbp job header");
    CHECK(strstr((char *)m.buf + 128, "@PJL SET RESOLUTION = 600\n") != NULL, "hbp resolution");
    const char *tail = "1030M\f\033%-12345X@PJL\n@PJL EOJ NAME=\"a b\"\n\033%-12345X\n";
    CHECK(m.len > strlen(tail) && !memcmp(m.buf + m.len - strlen(tail), tail, strlen(tail)), "hbp job end");
    free(m.buf);
}

// --- HP PCL3GUI (hp_pcl3gui.h) ----------------------------------------------

// memmem without _GNU_SOURCE
static void *mem_find(const void *hay, size_t n, const void *needle, size_t k)
{
    for (size_t i = 0; k <= n && i <= n - k; i++)
        if (!memcmp((const char *)hay + i, needle, k))
            return (char *)hay + i;
    return NULL;
}

// a P6 PPM: width, height and the RGB rows
static uint8_t *read_ppm(const char *path, int *w, int *h)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    uint8_t *rgb = NULL;
    int max;
    // the PBM header reader: comments anywhere, one separator before the rows
    if (fgetc(f) == 'P' && fgetc(f) == '6' && pbm_number(f, w) && pbm_number(f, h) && pbm_number(f, &max) &&
        max == 255 && *w > 0 && *h > 0) {
        size_t n = (size_t)*w * 3 * *h;
        rgb = malloc(n);
        if (rgb && fread(rgb, 1, n, f) != n) {
            free(rgb);
            rgb = NULL;
        }
    }
    fclose(f);
    return rgb;
}

// The encoder alone on printable-area pages (P6 PPM, all of one width), for
// tools/compare_hplip.py: the settings the Deskjet 2540 driver uses (draft at
// 300 dpi, best at 600, plain paper, automatic tray, ESC *p0Y).
static int cmd_pcl3gui(int dpi, const char *paper, const char *out_path, int npages, char **pages)
{
    FILE *f = fopen(out_path, "wb");
    if (!f)
        return 1;
    pcl3gui_job_t job;
    for (int p = 0; p < npages; p++) {
        int w, h;
        uint8_t *rgb = read_ppm(pages[p], &w, &h);
        if (!rgb) {
            fprintf(stderr, "cannot read %s\n", pages[p]);
            return 1;
        }
        if (p == 0) {
            pcl3gui_settings_t s = {.dpi = dpi, .quality = dpi == 600 ? 1 : -2, .media_source = 7,
                                    .paper = !strcmp(paper, "letter") ? 2 : 26, .width = w, .top = 0};
            if (pcl3gui_job_init(&job, file_sink, f, "AirPrint", &s))
                return 1;
        } else if (w != job.s.width) {
            fprintf(stderr, "%s: width %d, the job's is %d\n", pages[p], w, job.s.width);
            return 1;
        }
        pcl3gui_page_begin(&job);
        for (int y = 0; y < h; y++)
            pcl3gui_page_row(&job, rgb + (size_t)y * w * 3);
        pcl3gui_page_end(&job);
        free(rgb);
    }
    int r = npages ? pcl3gui_job_end(&job) : 0;
    if (fclose(f) != 0)     // a buffered write that failed: the stream is truncated
        r = 1;
    return r != 0;
}

// Decodes one mode 10 row (written from the format description in
// hp_pcl3gui.h, not from the encoder) against seed into row: -1 when
// malformed or not exactly `n` bytes.
static int m10_decode(const uint8_t *in, size_t n, const uint8_t *seed, uint8_t *row, int w)
{
#define PX(r, x) ((uint32_t)(r)[3 * (x)] << 16 | (uint32_t)(r)[3 * (x) + 1] << 8 | ((r)[3 * (x) + 2] & 0xfe))
    memcpy(row, seed, (size_t)w * 3);
    for (int x = 0; x < w; x++)
        row[3 * x + 2] &= 0xfe;
    uint32_t cache = 0xfffffe;
    size_t i = 0;
    int pos = 0;
    while (i < n) {
        uint8_t cmd = in[i++];
        int src = (cmd >> 5) & 3, off = (cmd >> 3) & 3, cnt = cmd & 7;
        if (off == 3)
            do {
                if (i >= n)
                    return -1;
                off += in[i];
            } while (in[i++] == 255);
        pos += off;
        bool run = cmd & 0x80;
        int total = cnt + (run ? 2 : 1);
        for (int k = 1; k <= total; k++) {
            if (pos >= w)
                return -1;
            uint32_t px;
            if (k > 1 && run) {
                px = PX(row, pos - 1);
            } else if (k > 1 || src == 0) {
                if (i >= n)
                    return -1;
                if (in[i] & 0x80) {         // deltas against the seed pixel
                    if (i + 2 > n)
                        return -1;
                    int d = in[i] << 8 | in[i + 1];
                    i += 2;
                    int dr = (d >> 10) & 31, dg = (d >> 5) & 31, db = d & 31;
                    dr -= dr & 16 ? 32 : 0;
                    dg -= dg & 16 ? 32 : 0;
                    db -= db & 16 ? 32 : 0;
                    uint32_t up = PX(seed, pos);
                    int r = (int)(up >> 16) + dr, g = (int)((up >> 8) & 255) + dg, b = (int)(up & 255) + 2 * db;
                    if (r < 0 || r > 255 || g < 0 || g > 255 || b < 0 || b > 255)
                        return -1;
                    px = (uint32_t)(r << 16 | g << 8 | b);
                } else {
                    if (i + 3 > n)
                        return -1;
                    px = ((uint32_t)in[i] << 16 | (uint32_t)in[i + 1] << 8 | in[i + 2]) << 1;
                    i += 3;
                }
                if (k == 1)
                    cache = px;
            } else if (src == 1) {
                if (pos == 0)
                    return -1;
                px = PX(row, pos - 1);
            } else if (src == 2) {
                if (pos + 1 >= w)
                    return -1;
                px = PX(seed, pos + 1);
            } else {
                px = cache;
            }
            row[3 * pos] = (uint8_t)(px >> 16);
            row[3 * pos + 1] = (uint8_t)(px >> 8);
            row[3 * pos + 2] = (uint8_t)px;
            pos++;
            if (run && k == 1 && cnt == 7)  // a run's extra count follows its pixel
                do {
                    if (i >= n)
                        return -1;
                    total += in[i];
                } while (in[i++] == 255);
            if (!run && k >= 8 && (k - 8) % 255 == 0) {     // a literal's: after its 8th, every 255
                if (i >= n)
                    return -1;
                total += in[i++];
            }
        }
    }
    return 0;
#undef PX
}

// What a stream's commands were, for checks: "Y3 W12 W0 ..."; and its rows
typedef struct {
    char log[512];
    size_t loglen;
    int rows;
    uint8_t *img;       // rows x w x 3
    int max_rows;
} pcl_page_t;

static void pcl_log(pcl_page_t *pg, const char *fmt, int v)
{
    if (pg->loglen < sizeof(pg->log) - 16)
        pg->loglen += snprintf(pg->log + pg->loglen, sizeof(pg->log) - pg->loglen, fmt, v);
}

// One page's raster from *pos (after its ESC *p#Y up to ESC *rC FF): -1 when malformed
static int pcl_parse_page(const uint8_t *p, size_t len, size_t *pos, int w, pcl_page_t *pg)
{
    size_t i = *pos;
    const uint8_t *start = NULL;
    for (; i + 5 <= len; i++)
        if (!memcmp(p + i, "\033*r1A\033*p", 8)) {
            start = p + i;
            break;
        }
    if (!start)
        return -1;
    i += 8;
    while (i < len && p[i] != 'Y')
        i++;
    i++;
    uint8_t *seed = malloc((size_t)w * 3);
    memset(seed, 0xff, (size_t)w * 3);
    pg->loglen = 0;
    pg->log[0] = 0;
    pg->rows = 0;
    int ret = -1;
    while (i + 3 <= len) {
        if (!memcmp(p + i, "\033*rC\f", 5)) {
            i += 5;
            ret = 0;
            break;
        }
        if (memcmp(p + i, "\033*b", 3))
            break;
        i += 3;
        int v = 0;
        while (i < len && p[i] >= '0' && p[i] <= '9')
            v = v * 10 + (p[i++] - '0');
        if (i >= len)
            break;
        char c = (char)p[i++];
        if (c == 'Y') {
            pcl_log(pg, "Y%d ", v);
            memset(seed, 0xff, (size_t)w * 3);
            for (int k = 0; k < v; k++, pg->rows++)
                if (pg->rows < pg->max_rows)
                    memset(pg->img + (size_t)pg->rows * w * 3, 0xff, (size_t)w * 3);
        } else if (c == 'W') {
            pcl_log(pg, "W%d ", v);
            if (i + v > len || pg->rows >= pg->max_rows)
                break;
            uint8_t *row = pg->img + (size_t)pg->rows * w * 3;
            if (m10_decode(p + i, (size_t)v, seed, row, w))
                break;
            memcpy(seed, row, (size_t)w * 3);
            pg->rows++;
            i += v;
        } else {
            break;
        }
    }
    if (pg->loglen)
        pg->log[--pg->loglen] = 0;
    free(seed);
    *pos = i;
    return ret;
}

static int m10_stats[2][4], m10_seed_vli, m10_count_vli, m10_long_literal, m10_short_px, m10_long_px;

// The kinds of commands in a coded row (as the decoder above reads them)
static void m10_count(const uint8_t *in, size_t n, const uint8_t *seed)
{
    size_t i = 0;
    while (i < n) {
        uint8_t cmd = in[i++];
        int src = (cmd >> 5) & 3, cnt = cmd & 7;
        bool run = cmd & 0x80;
        m10_stats[run][src]++;
        if (((cmd >> 3) & 3) == 3) {
            m10_seed_vli++;
            while (in[i++] == 255)
                ;
        }
        int total = cnt + (run ? 2 : 1);
        for (int k = 1; k <= total; k++) {
            if ((k > 1 && !run) || (k == 1 && src == 0)) {
                if (in[i] & 0x80) {
                    m10_short_px++;
                    i += 2;
                } else {
                    m10_long_px++;
                    i += 3;
                }
            }
            if (run && k == 1) {
                if (cnt == 7) {
                    m10_count_vli++;
                    do
                        total += in[i];
                    while (in[i++] == 255);
                }
                break;
            }
            if (!run && k >= 8 && (k - 8) % 255 == 0) {
                m10_long_literal += k > 8;
                total += in[i++];
            }
        }
    }
    (void)seed;
}

static void m10_roundtrip(uint8_t *row, const uint8_t *seed, int w, const char *what, int t)
{
    size_t bytes = (size_t)w * 3;
    uint8_t *orig = malloc(bytes), *dec = malloc(bytes), *out = malloc(PCL3GUI_MODE10_MAX(w));
    memcpy(orig, row, bytes);
    size_t n = pcl3gui_mode10(row, seed, w, out);
    int r = m10_decode(out, n, seed, dec, w);
    bool same = r == 0, seedsame = true;
    for (size_t k = 0; k < bytes; k++) {
        uint8_t m = k % 3 == 2 ? 0xfe : 0xff;
        same = same && (dec[k] & m) == (orig[k] & m);
        seedsame = seedsame && (seed[k] & m) == (orig[k] & m);
        // the encoder only clears the last pixel's blue LSB
        CHECK(row[k] == (k == bytes - 1 ? orig[k] & 0xfe : orig[k]), "mode10 %s %d: row changed at %zu", what, t, k);
    }
    CHECK(same, "mode10 %s %d (width %d): %s", what, t, w, r ? "malformed" : "decodes to another row");
    CHECK(n <= bytes + bytes / 2, "mode10 %s %d: %zu bytes for %zu (hpcups' buffer is 1.5 x)", what, t, n, bytes);
    CHECK(!seedsame || n == 0, "mode10 %s %d: a row equal to the seed takes %zu bytes", what, t, n);
    if (r == 0)
        m10_count(out, n, seed);
    free(orig);
    free(dec);
    free(out);
}

static void put_rgb(uint8_t *row, int x, uint32_t c)
{
    row[3 * x] = (uint8_t)(c >> 16);
    row[3 * x + 1] = (uint8_t)(c >> 8);
    row[3 * x + 2] = (uint8_t)c;
}

static void pcl3gui_selftest(void)
{
    // mode 10 against a decoder written from the format
    {
        enum { W = 1200 };
        static uint8_t seed[W * 3], row[W * 3], prev[W * 3];
        static const uint32_t pal[] = {0xffffff, 0xfffffe, 0x000000, 0xff0000, 0x0000fe, 0x0000ff, 0xffff00, 0x808080};
        // a known coding: four black pixels on white = one new run of 4
        {
            uint8_t r4[12] = {0}, s4[12], out[64];
            memset(s4, 0xff, sizeof(s4));
            size_t n = pcl3gui_mode10(r4, s4, 4, out);
            const uint8_t want[] = {0x82, 0x00, 0x00, 0x00};
            CHECK(n == sizeof(want) && !memcmp(out, want, n), "mode10: 4 black pixels: %zu bytes", n);
            memset(r4, 0xff, sizeof(r4));
            CHECK(pcl3gui_mode10(r4, s4, 4, out) == 0, "mode10: a white row on a white seed is empty");
        }
        memset(prev, 0xff, sizeof(prev));
        for (int t = 0; t < 6000; t++) {
            int w = t % 7 == 0 ? 2 + (int)(rng() % 12) : t % 7 == 1 ? W : 2 + (int)(rng() % (W - 1));
            int kind = t % 13;
            // the seed: white, the row before, or something else
            int sk = (t / 13) % 3;
            for (int x = 0; x < w; x++)
                put_rgb(seed, x, sk == 0 ? 0xffffff : sk == 1 ? (uint32_t)(prev[3 * x] << 16 | prev[3 * x + 1] << 8 | prev[3 * x + 2]) : pal[rng() % 8]);
            memcpy(row, seed, (size_t)w * 3);
            switch (kind) {
            case 0: for (int x = 0; x < w * 3; x++) row[x] = rng(); break;        // noise: long literals
            case 1: for (int x = 0; x < w; x++) put_rgb(row, x, pal[rng() % 8]); break;  // short runs, cache, W
            case 2: for (int x = 0; x < w; x++) put_rgb(row, x, pal[(x / (1 + t % 600)) % 8]); break; // long runs
            case 3:                                                             // small deltas on the seed
                for (int x = 0; x < w * 3; x++)
                    row[x] = (uint8_t)(seed[x] + (int)(rng() % 31) - 15);
                break;
            case 4: for (int k = 0; k < 6; k++) put_rgb(row, (int)(rng() % w), pal[rng() % 8]); break; // few changes
            case 5: break;                                                      // the seed itself
            case 6:                                                             // only blue LSBs differ
                for (int x = 0; x < w; x++)
                    row[3 * x + 2] ^= 1;
                break;
            case 7:                                                             // north-east copies
                for (int x = 0; x + 1 < w; x++)
                    memcpy(row + 3 * x, seed + 3 * x + 3, 3);
                break;
            case 8: {                                                           // seed copies of 3, 258, 513 then a change
                int at = (int)(t % 3 == 0 ? 3 : t % 3 == 1 ? 258 : 513);
                for (int x = at; x < w; x += at + 1)
                    put_rgb(row, x, ~(uint32_t)(seed[3 * x] << 16) & 0xffffff);
                break;
            }
            case 9: {                                                           // literals of 8, 263, 264, 518 pixels
                int len = t % 4 == 0 ? 8 : t % 4 == 1 ? 263 : t % 4 == 2 ? 264 : 518;
                for (int x = 0; x < w; x++)
                    put_rgb(row, x, x % (len + 3) < len ? (uint32_t)(x * 2654435761u) & 0xffffff : 0x123456);
                break;
            }
            case 10:                                                            // the last pixels: sentinel cases
                for (int x = 0; x < w; x++)
                    put_rgb(row, x, 0xffffff);
                put_rgb(row, w - 2, pal[rng() % 8]);
                put_rgb(row, w - 1, pal[rng() % 8]);
                if (rng() % 2)
                    put_rgb(seed, w - 1, pal[rng() % 8]);
                break;
            case 11:                                                            // a run up to the last pixel
                for (int x = 0; x < w; x++)
                    put_rgb(row, x, x < w / 2 ? 0x00ff00 : 0x0000fe);
                put_rgb(row, w - 1, rng() % 2 ? 0x0000fe : 0xffffff);
                break;
            case 12:                                                            // gradients (one channel at a time)
                for (int x = 0; x < w; x++)
                    put_rgb(row, x, (uint32_t)((x * 255 / w) << (8 * (t % 3))) | 0x101010);
                break;
            }
            memcpy(prev, row, (size_t)w * 3);
            m10_roundtrip(row, seed, w, "row", t);
        }
        // the sentinel collision hpcups reads past the row on: a white last
        // pixel on a white seed with pure blue before it
        uint8_t s3[9], r3[9];
        memset(s3, 0xff, 9);
        memset(r3, 0xff, 9);
        put_rgb(r3, 1, 0x0000fe);
        m10_roundtrip(r3, s3, 3, "collision", 0);
        memset(r3, 0xff, 9);
        put_rgb(s3, 2, 0x0000fe);
        m10_roundtrip(r3, s3, 3, "collision", 1);
        for (int run = 0; run < 2; run++)
            for (int src = 0; src < 4; src++)
                CHECK(m10_stats[run][src] > 0, "mode10: no %s with source %d", run ? "run" : "literal", src);
        CHECK(m10_seed_vli && m10_count_vli && m10_long_literal && m10_short_px && m10_long_px,
              "mode10: not covered: seed VLI %d, run VLI %d, literal > 263 %d, short %d, long %d", m10_seed_vli,
              m10_count_vli, m10_long_literal, m10_short_px, m10_long_px);
    }

    // the job frame: header bytes, skips, seed rows, a white page, an empty page
    {
        enum { W = 100 };
        mem_t m = {0};
        pcl3gui_job_t job;
        pcl3gui_settings_t s = {.dpi = 600, .quality = 1, .media_source = 7, .paper = 26, .width = W, .top = 5};
        CHECK(pcl3gui_job_init(&job, mem_sink, &m, "a\"b", &s) == 0, "pcl3gui init");
        static uint8_t a[W * 3], b[W * 3], got[20][W * 3];
        for (int x = 0; x < W * 3; x++) {
            a[x] = (uint8_t)(x * 7);
            b[x] = (uint8_t)(x * 7 + (x > 150 ? 40 : 0));
        }
        const uint8_t *page1[] = {NULL, NULL, NULL, a, a, b, NULL, NULL, a, NULL, NULL};
        pcl3gui_page_begin(&job);
        for (size_t y = 0; y < sizeof(page1) / sizeof(page1[0]); y++)
            pcl3gui_page_row(&job, page1[y]);
        pcl3gui_page_end(&job);
        pcl3gui_page_begin(&job);       // white
        for (int y = 0; y < 50; y++)
            pcl3gui_page_row(&job, NULL);
        pcl3gui_page_end(&job);
        pcl3gui_page_begin(&job);       // no rows at all
        pcl3gui_page_end(&job);
        CHECK(pcl3gui_job_end(&job) == 0, "pcl3gui job end");
        const char head[] = "\033E\033%-12345X@PJL SET STRINGCODESET=UTF8\n@PJL JOBNAME=\"a b\"\n"
                            "@PJL ENTER LANGUAGE=PCL3GUI\n"
                            "\033&l7H\033&l0M\033&l26A\033*o1M\033*o5W\x0d\x03\x00\x00\x00"
                            "\033*g12W\x06\x07\x00\x01\x02\x58\x02\x58\x0a\x01\x20\x01"
                            "\033&u600D\033*t600R\033*r100S\033&l-2H\033*r1A\033*p5Y";
        CHECK(m.len > sizeof(head) && !memcmp(m.buf, head, sizeof(head) - 1), "pcl3gui job and page header");
        const char tail[] = "\033*rC\f\033E\033%-12345X";
        CHECK(m.len > sizeof(tail) && !memcmp(m.buf + m.len - (sizeof(tail) - 1), tail, sizeof(tail) - 1),
              "pcl3gui job end");
        size_t pos = 0;
        pcl_page_t pg = {.img = got[0], .max_rows = 20};
        int r = pcl_parse_page(m.buf, m.len, &pos, W, &pg);
        // a W0 for the repeated row; the white row between b and a resets the seed
        CHECK(r == 0 && pg.rows == 9, "pcl3gui page 1: %d, %d rows", r, pg.rows);
        int wn[3] = {0};
        CHECK(sscanf(pg.log, "Y3 W%d W0 W%d Y2 W%d", &wn[0], &wn[1], &wn[2]) == 3 && wn[0] > 0 && wn[1] > 0 &&
                  wn[1] < wn[0] && wn[2] == wn[0],
              "pcl3gui page 1 commands: %s", pg.log);
        for (int y = 0; r == 0 && y < pg.rows; y++) {
            const uint8_t *want = page1[y];
            for (int x = 0; x < W * 3; x++) {
                uint8_t e = want ? want[x] : 0xff, mask = x % 3 == 2 ? 0xfe : 0xff;
                if ((got[y][x] & mask) != (e & mask)) {
                    CHECK(0, "pcl3gui page 1: row %d byte %d is %d, expected %d", y, x, got[y][x], e);
                    y = pg.rows;
                    break;
                }
            }
        }
        r = pcl_parse_page(m.buf, m.len, &pos, W, &pg);
        CHECK(r == 0 && !strcmp(pg.log, "W0"), "pcl3gui white page: %d, \"%s\" (hpcups: one white row)", r, pg.log);
        r = pcl_parse_page(m.buf, m.len, &pos, W, &pg);
        CHECK(r == 0 && !strcmp(pg.log, ""), "pcl3gui empty page: %d, \"%s\"", r, pg.log);
        CHECK(pos == m.len - 11, "pcl3gui: %zu bytes after the last page", m.len - pos);
        free(m.buf);

        // 300 dpi header; cancel
        mem_t c = {0};
        s = (pcl3gui_settings_t){.dpi = 300, .quality = -2, .media_source = 7, .paper = 2, .width = 2475};
        pcl3gui_job_init(&job, mem_sink, &c, NULL, &s);
        pcl3gui_page_begin(&job);
        pcl3gui_page_row(&job, NULL);
        CHECK(pcl3gui_job_cancel(&job) == 0, "pcl3gui cancel");
        const char *h300 = "\033&l7H\033&l0M\033&l2A\033*o-2M";
        const char *crd300 = "\033*g12W\x06\x07\x00\x01\x01\x2c\x01\x2c\x0a\x01\x20\x01\033&u300D\033*t300R\033*r2475S";
        char *at = mem_find(c.buf, c.len, h300, strlen(h300));
        CHECK(at && mem_find(c.buf, c.len, crd300, 30) && mem_find(c.buf, c.len, "@PJL JOBNAME=\"AirPrint\"\n", 24),
              "pcl3gui 300 dpi Letter header");
        static const uint8_t zeros[4087];
        CHECK(c.len > 4096 && !memcmp(c.buf + c.len - 4096, zeros, 4087) &&
                  !memcmp(c.buf + c.len - 9, "\033%-12345X", 9),
              "pcl3gui cancel: 4087 zeros and a UEL");
        free(c.buf);

        // sink errors stop the stream and stay
        int budget = 150;
        s.width = W;
        pcl3gui_job_init(&job, fail_sink, &budget, "x", &s);
        int e = pcl3gui_page_begin(&job);
        CHECK(e == -5 && pcl3gui_page_row(&job, a) == -5 && pcl3gui_page_end(&job) == -5, "pcl3gui sink error %d", e);
        CHECK(pcl3gui_job_end(&job) == -5, "pcl3gui sink error at the end");
    }

    // the Deskjet driver: its test page, and a gray Letter page cut short
    {
        const printer_driver_t *d = printer_driver_find("hp-deskjet2540");
        CHECK(d && d->test_page, "hp-deskjet2540 driver");
        for (int i = 0; d && i < d->nresolutions; i++) {
            int dpi = d->resolutions[i], w = dpi == 600 ? 4812 : 2406, mm = dpi * 10 / 254;
            mem_t m = {0};
            printer_io_t io = {.write = mem_sink, .ctx = &m};
            CHECK(d->test_page(d, &io, dpi, TESTPAGE_DRYRUN_INFO) == 0, "hp test page %d dpi", dpi);
            char crd[48];
            snprintf(crd, sizeof(crd), "\033*r%dS\033&l-2H\033*r1A\033*p0Y", w);
            CHECK(m.len && mem_find(m.buf, m.len, crd, strlen(crd)), "hp test page %d dpi: width", dpi);
            // the frame is 1 mm inside the printable area: rows from mm, columns from mm
            uint8_t *img = malloc((size_t)w * 3 * 64);
            pcl_page_t pg = {.img = img, .max_rows = 64};
            size_t pos = 0;
            int r = pcl_parse_page(m.buf, m.len, &pos, w, &pg);       // stops after 64 rows
            char y0[16];
            snprintf(y0, sizeof(y0), "Y%d W", mm);
            CHECK(!strncmp(pg.log, y0, strlen(y0)) && pg.rows == 64, "hp test page %d dpi: starts %.20s (%d)", dpi,
                  pg.log, r);
            const uint8_t *row = img + (size_t)mm * w * 3;     // the frame's first row
            CHECK(row[3 * (mm - 1)] == 255 && row[3 * mm] == 0 && row[3 * (w - mm - 1)] == 0 && row[3 * (w - mm)] == 255,
                  "hp test page %d dpi: frame columns", dpi);
            free(img);
            free(m.buf);
        }
        // gray, Letter 300 dpi, lines 0..99 with a gap, ended without page_end
        mem_t m = {0};
        printer_io_t io = {.write = mem_sink, .ctx = &m};
        void *job = d ? d->job_begin(d, &io, 300, 1, PRINTER_SIDES_ONE) : NULL;
        CHECK(job != NULL, "hp job");
        if (job) {
            enum { SW = 2550, SH = 3300 };
            static uint8_t line[SW];
            for (int x = 0; x < SW; x++)
                line[x] = (uint8_t)(x < 37 ? 0 : x % 251);
            CHECK(d->page_begin(job, SW, SH, 1) == 0, "hp page begin");
            for (int y = 0; y < 100; y++)
                if (y != 50)
                    d->page_line(job, y, y >= 30 ? line : NULL);
            CHECK(d->job_end(job) == 0, "hp job end mid-page");
            const char tail[] = "\033*rC\f\033E\033%-12345X";
            CHECK(m.len > sizeof(tail) && !memcmp(m.buf + m.len - (sizeof(tail) - 1), tail, sizeof(tail) - 1),
                  "hp job end mid-page: page and job ended");
            uint8_t *img = malloc((size_t)2475 * 3 * 100);
            pcl_page_t pg = {.img = img, .max_rows = 100};
            size_t pos = 0;
            int r = pcl_parse_page(m.buf, m.len, &pos, 2475, &pg);
            // rows from source line 18 (60/1000 in): 30 -> 12; line 50 is a gap: white
            CHECK(r == 0 && pg.rows == 100 - 18 && !strncmp(pg.log, "Y12 W", 5), "hp gray page: %d rows, %.40s", pg.rows,
                  pg.log);
            bool ok = r == 0;
            for (int y = 12; ok && y < pg.rows; y++)
                for (int x = 0; ok && x < 2475; x++) {
                    int want = y == 50 - 18 ? 255 : line[x + 37];
                    const uint8_t *p = img + ((size_t)y * 2475 + x) * 3;
                    ok = p[0] == want && p[1] == want && (p[2] & 0xfe) == (want & 0xfe);
                    CHECK(ok, "hp gray page: row %d x %d is %d %d %d, expected %d", y, x, p[0], p[1], p[2], want);
                }
            free(img);
        }
        free(m.buf);
    }
}

// --- TSPL labels (tspl_label.c) ----------------------------------------------

// One label of a TSPL stream, read as the printer does: the header checked
// byte for byte, the bitmaps drawn into img (w x h bytes, 1 = black). Returns
// the bitmap count, or < 0; *printed says whether PRINT (true) or CLS ended it.
static int tspl_parse_label(const uint8_t *p, size_t len, size_t *pos, const char *size, int w, int h, uint8_t *img,
                            bool *printed)
{
    char head[160];
    int n = snprintf(head, sizeof(head), "SIZE %s\r\nGAP 3 mm,0 mm\r\nDIRECTION 0,0\r\nREFERENCE 0,0\r\nCLS\r\n", size);
    if (*pos + n > len || memcmp(p + *pos, head, n))
        return -1;
    *pos += n;
    memset(img, 0, (size_t)w * h);
    int bitmaps = 0, next_y = 0;
    for (;;) {
        int x, y, wb, rows, mode, used = 0;
        char cmd[48] = "";
        snprintf(cmd, sizeof(cmd), "%.*s", (int)(len - *pos < 47 ? len - *pos : 47), (const char *)p + *pos);
        if (!strncmp(cmd, "PRINT 1,1\r\n", 11) || !strncmp(cmd, "CLS\r\n", 5)) {
            *printed = cmd[0] == 'P';
            *pos += *printed ? 11 : 5;
            return bitmaps;
        }
        if (sscanf(cmd, "BITMAP %d,%d,%d,%d,%d,%n", &x, &y, &wb, &rows, &mode, &used) != 5 || !used)
            return -2;
        *pos += used;
        if (x != 0 || mode != 0 || wb != (w + 7) / 8 || rows < 1 || y < next_y || y + rows > h ||
            *pos + (size_t)wb * rows + 2 > len)
            return -3;
        for (int r = 0; r < rows; r++)
            for (int c = 0; c < wb * 8; c++) {
                bool black = !(p[*pos + (size_t)r * wb + c / 8] & (0x80 >> (c & 7)));
                if (c < w)
                    img[(size_t)(y + r) * w + c] = black;
                else if (black)
                    return -4;      // ink in the padding bits
            }
        *pos += (size_t)wb * rows;
        if (memcmp(p + *pos, "\r\n", 2))
            return -5;
        *pos += 2;
        next_y = y + rows;
        bitmaps++;
    }
}

// The same for a ZPL format (^XA .. ^XZ): the bitmap count, or < 0.
static int zpl_parse_label(const uint8_t *p, size_t len, size_t *pos, int w, int h, uint8_t *img)
{
    char head[64];
    int n = snprintf(head, sizeof(head), "^XA^PW%d^LL%d^LH0,0\r\n", w, h), wb = (w + 7) / 8;
    if (*pos + n > len || memcmp(p + *pos, head, n))
        return -1;
    *pos += n;
    memset(img, 0, (size_t)w * h);
    int bitmaps = 0, next_y = 0;
    for (;;) {
        int y, total, total2, rb, used = 0;
        char cmd[48] = "";
        snprintf(cmd, sizeof(cmd), "%.*s", (int)(len - *pos < 47 ? len - *pos : 47), (const char *)p + *pos);
        if (!strncmp(cmd, "^XZ\r\n", 5)) {
            *pos += 5;
            return bitmaps;
        }
        if (sscanf(cmd, "^FO0,%d^GFA,%d,%d,%d,%n", &y, &total, &total2, &rb, &used) != 4 || !used)
            return -2;
        *pos += used;
        if (rb != wb || total != total2 || total % rb || total < rb || y < next_y || y + total / rb > h ||
            *pos + 2 * (size_t)total + 5 > len)
            return -3;
        for (int i = 0; i < total; i++) {
            char hx[3] = {(char)p[*pos + 2 * i], (char)p[*pos + 2 * i + 1], 0};
            if (!strchr("0123456789ABCDEF", hx[0]) || !strchr("0123456789ABCDEF", hx[1]))
                return -4;
            int v = (int)strtol(hx, NULL, 16), r = i / rb;
            for (int b = 0; b < 8; b++) {
                int c = i % rb * 8 + b;
                bool black = v & (0x80 >> b);
                if (c < w)
                    img[(size_t)(y + r) * w + c] = black;
                else if (black)
                    return -5;
            }
        }
        *pos += 2 * (size_t)total;
        if (memcmp(p + *pos, "^FS\r\n", 5))
            return -6;
        *pos += 5;
        next_y = y + total / rb;
        bitmaps++;
    }
}

static bool s_zpl;      // the language the label tests read

static int label_parse(const uint8_t *p, size_t len, size_t *pos, const char *size, int w, int h, uint8_t *img,
                       bool *printed)
{
    if (!s_zpl)
        return tspl_parse_label(p, len, pos, size, w, h, img, printed);
    *printed = true;
    return zpl_parse_label(p, len, pos, w, h, img);
}
#define tspl_parse_label label_parse

static void label_selftest(const char *id, bool zpl)
{
    s_zpl = zpl;
    const printer_driver_t *d = printer_driver_find(id);
    CHECK(d && d->test_page && d->nresolutions == 1 && d->resolutions[0] == 203, "rongta-rp425 driver");
    if (!d)
        return;
    char urf[64];
    printer_driver_urf(d, urf, sizeof(urf));
    CHECK(!strcmp(urf, "V1.4,CP1,W8,RS203,MT1,PQ3-4-5"), "rp425 URF: %s", urf);
    // a 4 x 6 in page at 203 dpi is the first paper, a 4 x 3 in one the fourth
    CHECK(printer_driver_paper_for(d, 1218, 203) == 0 && printer_driver_paper_for(d, 609, 203) == 3, "rp425 papers");

    // two labels, black and white only (nothing for the dither to decide):
    // gray with a gap in the lines, then RGB wider than the print head
    enum { W1 = 812, H1 = 300, W2 = 900, H2 = 70 };
    static uint8_t want1[W1 * H1], want2[832 * H2], got[832 * H1], line[W2 * 3];
    mem_t m = {0};
    printer_io_t io = {.write = mem_sink, .ctx = &m};
    void *job = d->job_begin(d, &io, 203, 0, PRINTER_SIDES_ONE);
    CHECK(job != NULL && d->job_begin(d, &io, 300, 0, PRINTER_SIDES_ONE) == NULL, "rp425 job: 203 dpi only");
    if (!job)
        return;
    CHECK(d->page_begin(job, W1, H1, 1) == 0, "rp425 page 1");
    for (int y = 0; y < H1; y++) {
        // rows 40..99 and 200..230 inked, row 60 never sent, 100..199 sent white or not at all
        bool inked = (y >= 40 && y < 100) || (y >= 200 && y <= 230);
        if (y == 60 || (y >= 100 && y < 150))
            continue;
        for (int x = 0; x < W1; x++) {
            bool black = inked && (x < 3 || x == W1 - 1 || (x / 7 + y / 5) % 3 == 0);
            line[x] = black ? 0 : 255;
            want1[y * W1 + x] = black;
        }
        CHECK(d->page_line(job, y, inked ? line : NULL) == 0, "rp425 line %d", y);
    }
    CHECK(d->page_end(job) == 0, "rp425 page 1 end");
    CHECK(d->page_begin(job, W2, H2, 3) == 0, "rp425 page 2");
    for (int y = 0; y < H2; y++) {
        for (int x = 0; x < W2; x++) {
            bool black = y >= 30 && y < 34 && x % 2;        // four rows across a band boundary (32)
            memset(line + 3 * x, black ? 0 : 255, 3);
            if (x < 832)
                want2[y * 832 + x] = black;
        }
        d->page_line(job, y, line);
    }
    CHECK(d->page_end(job) == 0, "rp425 page 2 end");
    // a third label cut short: nothing of it may print
    CHECK(d->page_begin(job, W1, H1, 1) == 0, "rp425 page 3");
    memset(line, 0, W1);
    for (int y = 0; y < 40; y++)
        d->page_line(job, y, line);
    CHECK(d->job_end(job) == 0, "rp425 job end mid-label");

    size_t pos = 0;
    bool printed = false;
    int n = tspl_parse_label(m.buf, m.len, &pos, "101.6 mm,37.5 mm", W1, H1, got, &printed);
    // rows 40..63 (the rest of band 1, row 60 white inside it), 64..95, 96..99, 200..223, 224..230
    CHECK(n == 5 && printed, "rp425 label 1: %d bitmaps, printed %d", n, printed);
    CHECK(!memcmp(got, want1, sizeof(want1)), "rp425 label 1: pixels");
    n = tspl_parse_label(m.buf, m.len, &pos, "104.1 mm,8.8 mm", 832, H2, got, &printed);
    CHECK(n == 2 && printed, "rp425 label 2 (cropped to the head): %d bitmaps, printed %d", n, printed);
    CHECK(!memcmp(got, want2, sizeof(want2)), "rp425 label 2: pixels");
    if (zpl) {
        CHECK(pos == m.len, "rp425 zpl label 3: %zu bytes sent for a label cut short", m.len - pos);
    } else {
        n = tspl_parse_label(m.buf, m.len, &pos, "101.6 mm,37.5 mm", W1, H1, got, &printed);
        CHECK(n == 1 && !printed && pos == m.len, "rp425 label 3: %d bitmaps, printed %d, %zu bytes left", n, printed,
              m.len - pos);
    }
    free(m.buf);

    // gray: 20 % and lighter stays white, 80 % and darker is solid, 50 % is half the dots
    m = (mem_t){0};
    job = d->job_begin(d, &io, 203, 0, PRINTER_SIDES_ONE);
    d->page_begin(job, 800, 64, 1);
    for (int y = 0; y < 64; y++) {
        for (int x = 0; x < 800; x++)
            line[x] = x < 200 ? 255 - 51 : x < 400 ? 255 - 204 : x < 600 ? 127 : 255;
        d->page_line(job, y, line);
    }
    d->page_end(job);
    d->job_end(job);
    pos = 0;
    n = tspl_parse_label(m.buf, m.len, &pos, "100.1 mm,8.0 mm", 800, 64, got, &printed);
    int cnt[4] = {0};
    for (int i = 0; n > 0 && i < 800 * 64; i++)
        cnt[i % 800 / 200] += got[i];
    CHECK(n == 2 && cnt[0] == 0 && cnt[1] == 200 * 64 && cnt[2] > 200 * 64 * 45 / 100 && cnt[2] < 200 * 64 * 55 / 100 &&
              cnt[3] == 0,
          "rp425 gray: %d bitmaps, dots %d %d %d %d", n, cnt[0], cnt[1], cnt[2], cnt[3]);
    free(m.buf);

    // the test label: a 4 x 6 in label, printed, its frame 1 mm inside the edges
    m = (mem_t){0};
    CHECK(d->test_page(d, &io, 203, TESTPAGE_DRYRUN_INFO) == 0, "rp425 test label");
    uint8_t *img = malloc(812 * 1218);
    pos = 0;
    n = tspl_parse_label(m.buf, m.len, &pos, "101.6 mm,152.4 mm", 812, 1218, img, &printed);
    CHECK(n > 0 && printed && pos == m.len, "rp425 test label: %d bitmaps, printed %d", n, printed);
    // 1 mm is 7 dots here: rows and columns 7 .. size - 8
    CHECK(n > 0 && !img[6 * 812 + 100] && img[7 * 812 + 100] && !img[100 * 812 + 6] && img[100 * 812 + 7] &&
              img[100 * 812 + 804] && !img[100 * 812 + 805] && img[1210 * 812 + 100] && !img[1211 * 812 + 100],
          "rp425 test label: frame");
    free(img);
    free(m.buf);

    // a failing printer link stops the job
    int budget = 600;
    io = (printer_io_t){.write = fail_sink, .ctx = &budget};
    job = d->job_begin(d, &io, 203, 0, PRINTER_SIDES_ONE);
    d->page_begin(job, 812, 100, 1);
    memset(line, 0, 812);
    int e = 0;
    for (int y = 0; y < 100; y++)
        e |= d->page_line(job, y, line);
    // (a ZPL label is only sent at its end: the link fails there)
    int pe = d->page_end(job);
    CHECK((zpl || e != 0) && pe != 0 && d->job_end(job) != 0, "rp425 sink error");
}
#undef tspl_parse_label

static void tspl_selftest(void)
{
    label_selftest("rongta-rp425", false);
    label_selftest("rongta-rp425-zpl", true);
}

static int cmd_selftest(void)
{
    uint8_t buf[2000];
    // edge cases
    for (size_t len = 1; len <= 6; len++) {
        memset(buf, 0xAA, len);
        roundtrip(buf, len, "all-same short");
        for (size_t i = 0; i < len; i++)
            buf[i] = (uint8_t)i;
        roundtrip(buf, len, "all-different short");
    }
    memset(buf, 0, sizeof(buf));
    roundtrip(buf, 300, "zeros 300");
    roundtrip(buf, 129, "zeros 129");
    roundtrip(buf, 257, "zeros 257");
    for (size_t i = 0; i < sizeof(buf); i++)
        buf[i] = (uint8_t)(i * 7 + 3);
    roundtrip(buf, 1198, "literal 1198");
    roundtrip(buf, 128, "literal 128");
    roundtrip(buf, 129, "literal 129");
    // known encoding: Gutenprint leaves a 2-byte tail as repeat runs
    const uint8_t t1[] = {1, 2, 3, 4};
    uint8_t e[16];
    size_t n = bjl_packbits(t1, 4, e);
    const uint8_t x1[] = {0x01, 1, 2, 0x00, 3, 0x00, 4};
    CHECK(n == sizeof(x1) && !memcmp(e, x1, n), "tail encoding differs from stp_pack_tiff");
    const uint8_t t2[] = {5, 5, 5, 5, 9};
    n = bjl_packbits(t2, 5, e);
    const uint8_t x2[] = {0xFD, 5, 0x00, 9};
    CHECK(n == sizeof(x2) && !memcmp(e, x2, n), "run encoding differs");
    // random fuzz with run structure
    srand(1234);
    for (int it = 0; it < 20000; it++) {
        size_t len = 1 + rand() % 1500;
        for (size_t i = 0; i < len;) {
            size_t run = 1 + rand() % (rand() % 4 == 0 ? 300 : 3);
            uint8_t v = (uint8_t)(rand() % 4 == 0 ? 0 : rand());
            for (size_t k = 0; k < run && i < len; k++)
                buf[i++] = v;
        }
        roundtrip(buf, len, "fuzz");
    }

    // CRC-32 check value
    CHECK(bjl_crc32(0, (const uint8_t *)"123456789", 9) == 0xCBF43926u, "crc32 check value");
    CHECK(bjl_crc32(bjl_crc32(0, (const uint8_t *)"1234", 4), (const uint8_t *)"56789", 5) == 0xCBF43926u,
          "crc32 incremental");

    // framing: block count and blank padding for both modes
    for (int m = 0; m < BJL_MODE_COUNT; m++) {
        mem_t mem = {0};
        bjl_job_t job;
        CHECK(bjl_job_init(&job, BJL_MODEL_MG2400, m, BJL_PAPER_A4, mem_sink, &mem) == 0, "init");
        bjl_page_begin(&job);
        for (int y = 0; y < 13; y++)            // partial: 1 full block + 5 lines
            bjl_page_add_line(&job, NULL);
        CHECK(bjl_page_end(&job) == 0, "page end");
        int blocks = 0;
        for (size_t i = 0; i + 2 < mem.len; i++)
            if (mem.buf[i] == 0x1b && mem.buf[i + 1] == '(' && mem.buf[i + 2] == 'F')
                blocks++;
        int expect = (job.height + 7) / 8 * 4;
        CHECK(blocks == expect, "mode %d: %d F blocks, expected %d", m, blocks, expect);
        CHECK(mem.buf[mem.len - 7] == 0x0c, "form feed before ESC (b 0");
        CHECK(bjl_page_add_line(&job, NULL) != 0, "add_line after page end must fail");
        bjl_job_free(&job);
        free(mem.buf);
    }

    // sink errors must stop the stream and stay sticky
    {
        int budget = 800;     // XML wrapper is 680 bytes, page header ~190
        bjl_job_t job;
        bjl_job_init(&job, BJL_MODEL_MG2400, BJL_MODE_300DPI, BJL_PAPER_A4, fail_sink, &budget);
        bjl_emit_start_job(&job);
        bjl_emit_mode_shift(&job);
        int r = bjl_page_begin(&job);
        CHECK(r == -5, "sink error not propagated (r=%d)", r);
        CHECK(bjl_page_add_line(&job, NULL) == -5, "error not sticky");
        CHECK(job.bytes_out <= 800, "bytes counted after error");
        bjl_job_free(&job);
    }

    // each Canon driver's test page (what the firmware's button prints) is
    // the stream of the test page job above for its model, byte for byte
    const printer_driver_t *pixma = printer_driver_find("canon-mg2500");
    CHECK(pixma, "canon-mg2500 driver");
    for (int k = 0; printer_drivers[k]; k++) {
        const printer_driver_t *d = printer_drivers[k];
        if (!pixma || d->job_begin != pixma->job_begin)
            continue;   // not a canon_bjl printer (canon_ufr2.c: ufr2_host)
        CHECK(d->model, "%s: BJL model", d->id);
        CHECK(d->test_page, "%s: test page", d->id);
        for (int i = 0; d->test_page && d->model && i < d->nresolutions; i++) {
            int dpi = d->resolutions[i];
            uint32_t want = 0, got = 0;
            bjl_job_t job;
            testpage_t tp;
            char info1[64];
            bjl_job_init(&job, *(const bjl_model_id_t *)d->model, parse_mode(dpi == 600 ? "600" : "300"),
                         BJL_PAPER_A4, crc_sink, &want);
            testpage_format_mode(&job, info1, sizeof(info1));
            testpage_init(&tp, &job, info1, TESTPAGE_DRYRUN_INFO);
            bjl_emit_start_job(&job);
            bjl_emit_mode_shift(&job);
            bjl_page_begin(&job);
            for (int y = 0; y < job.height; y++)
                bjl_page_add_line(&job, testpage_render_line(&tp, y));
            bjl_page_end(&job);
            bjl_emit_end_job(&job);
            testpage_free(&tp);
            bjl_job_free(&job);
            printer_io_t io = {.write = crc_write, .ctx = &got};
            CHECK(d->test_page(d, &io, dpi, TESTPAGE_DRYRUN_INFO) == 0, "%s: test page %d dpi", d->id, dpi);
            CHECK(got == want, "%s: test page %d dpi: crc32 %08x, expected %08x", d->id, dpi, (unsigned)got,
                  (unsigned)want);
        }
    }

    // each driver's scanner protocol
    {
        static const struct {
            const char *id;
            int scanner;
        } kinds[] = {
            {"canon-mf220", PRINTER_SCANNER_ICLASS}, {"canon-mg2500", PRINTER_SCANNER_PIXMA},
            {"canon-mx420", PRINTER_SCANNER_PIXMA},  {"canon-p200", PRINTER_SCANNER_NONE},
            {"canon-ip2700", PRINTER_SCANNER_NONE},
        };
        for (size_t i = 0; i < sizeof(kinds) / sizeof(kinds[0]); i++) {
            const printer_driver_t *d = printer_driver_find(kinds[i].id);
            CHECK(d && d->scanner == kinds[i].scanner, "%s: scanner kind %d, expected %d", kinds[i].id,
                  d ? d->scanner : -1, kinds[i].scanner);
        }
    }

    // the firmware's choice of driver for the attached printer
    {
        static const struct {
            uint16_t vid, pid;
            const char *device_id, *want;
        } cases[] = {
            {0x04a9, 0x176d, "MFG:Canon;CMD:BJL,BJRaster3,BSCCe,IVEC,IVECPLI;MDL:MG2500 series;CLS:PRINTER;",
             "canon-mg2500"},
            {0x04a9, 0x1746, "", "canon-mp280"},                              // by USB id
            {0x04a9, 0x183c, "MFG:Canon;CMD:BJRaster3,IVEC;MDL:G1010 series;CLS:PRINTER;", "canon-g1010"},
            {0x04a9, 0x1234, "MFG:Canon;MDL:G1010 series;", "canon-g1010"},
            {0x04a9, 0x1234, "MFG:Canon;MDL:iP2700 series;", "canon-ip2700"},  // by model name
            {0x04a9, 0x1234, "MANUFACTURER:Canon;MODEL:iP2800 series;", "canon-ip2800"},
            {0x04a9, 0x1234, "MFG:Canon;MDL:P200;", "canon-p200"},            // " series" optional
            {0x04a9, 0x1234, "MFG:Canon; MDL:mg2900 Series;", "canon-mg2900"},
            {0x04a9, 0x1234, "MFG:Canon;MDL:MF220 Series;CMD:LIPSLX,CPCA;CLS:PRINTER;", "canon-mf220"},  // MF221d
            {0x04a9, 0x1234, "MFG:Canon;MDL:MG3600 series;", NULL},           // not supported
            {0x03f0, 0x1234, "MFG:HP;MDL:iP2700 series;", NULL},              // another maker
            {0x04a9, 0x1234, "MFG:Canon;MDL:iP2700 series XL;", NULL},
            {0x04a9, 0x1234, "", NULL},
            {0x04f9, 0x1234, "MFG:Brother;CMD:PJL,HBP;MDL:HL-2140 series;CLS:PRINTER;", "brother-hl2140"},
            {0x04f9, 0x0033, "", "brother-hl2140"},                         // by USB id
            {0x04f9, 0x1234, "MFG:Brother;CMD:PJL,HBP;MDL:HL-2170W series;CLS:PRINTER;", NULL},
            {0x03f0, 0xc211, "", "hp-deskjet2540"},                          // by USB id
            {0x03f0, 0x1234, "MFG:HP;MDL:Deskjet 2540 series;", "hp-deskjet2540"},
            {0x03f0, 0x1234, "MFG:HP;MDL:deskjet 2540 series;DES:deskjet 2540 series;", "hp-deskjet2540"},  // HPLIP's PPD
            {0x03f0, 0x1234, "MFG:HP;MDL:DeskJet 2540;", "hp-deskjet2540"},
            {0x03f0, 0x1234, "MFG:HP;MDL:Deskjet 2600 series;", NULL},
            {0x03f0, 0x1234, "MFG:Canon;MDL:Deskjet 2540 series;", NULL},
            // the RP425 has the same USB ids in its TSPL and ZPL modes: by its model name
            {0x0fe6, 0x8800, "MFG:;CMD:ZPL;MODEL:RP425(ZPL 203DPI);COMMENT:4Inch;CLS:PRINTER;ACTIVE COMMAND:ZPL;",
             "rongta-rp425-zpl"},     // as the printer reports itself in ZPL mode
            {0x0fe6, 0x8800, "MFG:;CMD:TSPL;MODEL:RP425(TSPL 203DPI);COMMENT:4Inch;CLS:PRINTER;", "rongta-rp425"},
            {0x0fe6, 0x1234, "MFG:Rongta;CMD:TSPL;MDL:RP425;CLS:PRINTER;", "rongta-rp425"},
            {0x0fe6, 0x1234, "MDL:rp425-USB;", "rongta-rp425"},
            {0x0fe6, 0x1234, "MFG:Rongta;MDL:RP425B;", NULL},                 // another model
            {0x0fe6, 0x1234, "MFG:Rongta;MDL:RP4250;", NULL},
            {0x0fe6, 0x1234, "MFG:Rongta;MDL:RP421;", NULL},
        };
        for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
            const printer_driver_t *d = printer_driver_match(cases[i].vid, cases[i].pid, cases[i].device_id);
            const char *got = d ? d->id : NULL;
            CHECK(cases[i].want ? got && !strcmp(got, cases[i].want) : !got, "match %04x:%04x \"%s\": %s, expected %s",
                  cases[i].vid, cases[i].pid, cases[i].device_id, got ? got : "none",
                  cases[i].want ? cases[i].want : "none");
        }
        // every driver is found by its own USB id and by its own model name
        for (int k = 0; printer_drivers[k]; k++) {
            const printer_driver_t *d = printer_drivers[k];
            char id[96];
            snprintf(id, sizeof(id), "MFG:%s;MDL:%s;", d->usb_mfg, d->usb_mdl);
            CHECK(printer_driver_match(0, 0, id) == d, "%s: match by \"%s\"", d->id, id);
            if (d->usb_vid)
                CHECK(printer_driver_match(d->usb_vid, d->usb_pid, "") == d, "%s: match by USB id", d->id);
        }
    }

    hbp_selftest();
    pcl3gui_selftest();
    tspl_selftest();

    printf("selftest: %s (%d failures)\n", failures ? "FAILED" : "OK", failures);
    return failures != 0;
}

int main(int argc, char **argv)
{
    if (argc >= 4 && !strcmp(argv[1], "testpage"))
        return cmd_testpage(parse_mode(argv[2]), argv[3]);
    if (argc >= 2 && !strcmp(argv[1], "encode")) {
        bjl_model_id_t model = BJL_MODEL_MG2400;
        if (argc >= 4 && !strcmp(argv[2], "--model")) {
            model = bjl_find_model(argv[3]);
            if (model == BJL_MODEL_COUNT) {
                fprintf(stderr, "unknown model %s\n", argv[3]);
                return 2;
            }
            argc -= 2;
            argv += 2;
        }
        if (argc >= 6)
            return cmd_encode(model, parse_mode(argv[2]), !strcmp(argv[3], "letter") ? BJL_PAPER_LETTER : BJL_PAPER_A4,
                              argv[4], argc - 5, argv + 5);
    }
    if (argc >= 2 && !strcmp(argv[1], "selftest"))
        return cmd_selftest();
    if (argc >= 3 && !strcmp(argv[1], "tp732h-check"))
        return cmd_tp_check(argc - 2, argv + 2);
    if (argc >= 6 && !strcmp(argv[1], "hbp"))
        return cmd_hbp(atoi(argv[2]), !strcmp(argv[3], "letter") ? "LETTER" : "A4", argv[4], argc - 5, argv + 5);
    if (argc >= 6 && !strcmp(argv[1], "pcl3gui"))
        return cmd_pcl3gui(atoi(argv[2]), argv[3], argv[4], argc - 5, argv + 5);
    if (argc >= 5 && !strcmp(argv[1], "driver"))
        return cmd_driver(argv[2], atoi(argv[3]), argv[4]);
    fprintf(stderr,
            "usage: %s testpage <300|600> out.prn | encode [--model MG2400] <300|600> <a4|letter> out.prn page.raw... "
            "| selftest | tp732h-check capture.prn...\n",
            argv[0]);
    return 2;
}
