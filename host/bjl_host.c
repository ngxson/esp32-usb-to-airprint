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
//   bjl_host tp732h-check capture.prn...    the TP732H driver against streams captured
//                                           from its Windows driver (tools/testdata/tp732h)
#define _GNU_SOURCE     // memmem
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "brother_hbp.h"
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
        void *job = d->job_begin(d, &io, 203, 0);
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
    CHECK(printer_driver_find("canon-mg2500"), "canon-mg2500 driver");
    for (int k = 0; printer_drivers[k]; k++) {
        const printer_driver_t *d = printer_drivers[k];
        if (strncmp(d->id, "canon-", 6))
            continue;
        CHECK(d->test_page && d->model, "%s: test page", d->id);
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

    // the firmware's choice of driver for the attached printer
    {
        static const struct {
            uint16_t vid, pid;
            const char *device_id, *want;
        } cases[] = {
            {0x04a9, 0x176d, "MFG:Canon;CMD:BJL,BJRaster3,BSCCe,IVEC,IVECPLI;MDL:MG2500 series;CLS:PRINTER;",
             "canon-mg2500"},
            {0x04a9, 0x1746, "", "canon-mp280"},                              // by USB id
            {0x04a9, 0x1234, "MFG:Canon;MDL:iP2700 series;", "canon-ip2700"},  // by model name
            {0x04a9, 0x1234, "MANUFACTURER:Canon;MODEL:iP2800 series;", "canon-ip2800"},
            {0x04a9, 0x1234, "MFG:Canon;MDL:P200;", "canon-p200"},            // " series" optional
            {0x04a9, 0x1234, "MFG:Canon; MDL:mg2900 Series;", "canon-mg2900"},
            {0x04a9, 0x1234, "MFG:Canon;MDL:MG3600 series;", NULL},           // not supported
            {0x03f0, 0x1234, "MFG:HP;MDL:iP2700 series;", NULL},              // another maker
            {0x04a9, 0x1234, "MFG:Canon;MDL:iP2700 series XL;", NULL},
            {0x04a9, 0x1234, "", NULL},
            {0x04f9, 0x1234, "MFG:Brother;CMD:PJL,HBP;MDL:HL-2140 series;CLS:PRINTER;", "brother-hl2140"},
            {0x04f9, 0x0033, "", "brother-hl2140"},                         // by USB id
            {0x04f9, 0x1234, "MFG:Brother;CMD:PJL,HBP;MDL:HL-2170W series;CLS:PRINTER;", NULL},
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
    if (argc >= 5 && !strcmp(argv[1], "driver"))
        return cmd_driver(argv[2], atoi(argv[3]), argv[4]);
    fprintf(stderr,
            "usage: %s testpage <300|600> out.prn | encode [--model MG2400] <300|600> <a4|letter> out.prn page.raw... "
            "| selftest | tp732h-check capture.prn...\n",
            argv[0]);
    return 2;
}
