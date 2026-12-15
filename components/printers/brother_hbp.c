// Brother host-based laser job stream (brother_hbp.h).
#include "brother_hbp.h"

#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_EDITS 254

// The block is only written in order and sent once: PSRAM when there is
// some (malloc keeps allocations up to 16 KB in scarce internal RAM)
#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#define HBP_MALLOC_BULK(n) heap_caps_malloc_prefer((n), 2, MALLOC_CAP_SPIRAM, MALLOC_CAP_DEFAULT)
#else
#define HBP_MALLOC_BULK(n) malloc(n)
#endif

static void emit(hbp_job_t *j, const void *data, size_t len)
{
    if (j->err || !len)
        return;
    int r = j->sink(j->user, data, len);
    if (r < 0)
        j->err = r;
    else
        j->bytes_out += len;
}

static void emitf(hbp_job_t *j, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void emitf(hbp_job_t *j, const char *fmt, ...)
{
    char buf[160];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n > 0)
        emit(j, buf, (size_t)n < sizeof(buf) ? (size_t)n : sizeof(buf) - 1);
}

// ---------------------------------------------------------------------------
// line coding

// an offset or count beyond its field: 255 per full 255, then the rest
static uint8_t *put_extra(uint8_t *o, int v)
{
    if (v < 0)
        return o;
    while (v >= 255) {
        *o++ = 255;
        v -= 255;
    }
    *o++ = (uint8_t)v;
    return o;
}

static uint8_t *put_replace(uint8_t *o, int offset, const uint8_t *src, int n)
{
    int count = n - 1;
    *o++ = (uint8_t)(((offset < 15 ? offset : 15) << 3) | (count < 7 ? count : 7));
    o = put_extra(o, offset - 15);
    o = put_extra(o, count - 7);
    memcpy(o, src, n);
    return o + n;
}

static uint8_t *put_repeat(uint8_t *o, int offset, int n, uint8_t value)
{
    int count = n - 2;
    *o++ = (uint8_t)(0x80 | ((offset < 3 ? offset : 3) << 5) | (count < 31 ? count : 31));
    o = put_extra(o, offset - 3);
    o = put_extra(o, count - 31);
    *o++ = value;
    return o;
}

// How many bytes from `at` one replace edit should take: it stops where two
// unchanged bytes follow (cheaper to skip) or where a run of three equal
// bytes starts (cheaper to repeat); a run of two right at `at` gives 0.
static int replace_length(const uint8_t *line, const uint8_t *ref, int at, int end)
{
    int prev = at;
    for (int i = at; i + 1 < end; prev = i, i++) {
        if (line[i] == ref[i] && line[i + 1] == ref[i + 1])
            return i - at;
        if (line[i] == line[i + 1] && line[i] == line[prev])
            return prev - at;
    }
    return end - at;
}

static bool blank(const uint8_t *line, int n)
{
    for (int i = 0; i < n; i++)
        if (line[i])
            return false;
    return true;
}

size_t hbp_encode_line(const uint8_t *line, const uint8_t *ref, int n, uint8_t *out)
{
    if (!line || blank(line, n)) {
        out[0] = 0xff;
        return 1;
    }
    uint8_t *o = out;
    if (!ref) {
        *o++ = 1;
        o = put_replace(o, 0, line, n);
        return (size_t)(o - out);
    }
    int end = n;        // past the last changed byte
    while (end > 0 && line[end - 1] == ref[end - 1])
        end--;
    int edits = 0, pos = 0;
    o++;
    while (1) {
        int offset = 0;
        while (pos < end && line[pos] == ref[pos]) {
            pos++;
            offset++;
        }
        if (pos == end)
            break;
        if (++edits == MAX_EDITS) {     // the last edit takes the rest of the line
            o = put_replace(o, offset, line + pos, end - pos);
            break;
        }
        int len = replace_length(line, ref, pos, end);
        if (len > 0) {
            o = put_replace(o, offset, line + pos, len);
        } else {
            len = 1;
            while (pos + len < end && line[pos + len] == line[pos])
                len++;
            o = put_repeat(o, offset, len, line[pos]);
        }
        pos += len;
    }
    out[0] = (uint8_t)edits;
    return (size_t)(o - out);
}

// ---------------------------------------------------------------------------
// job

int hbp_job_init(hbp_job_t *j, hbp_sink_t sink, void *user, const char *name, int dpi, const char *paper)
{
    memset(j, 0, sizeof(*j));
    j->sink = sink;
    j->user = user;
    j->dpi = dpi;
    j->paper = paper;
    // PJL quotes the name: plain ASCII without quotes or backslashes
    snprintf(j->name, sizeof(j->name), "%s", name && name[0] ? name : "AirPrint");
    for (char *c = j->name; *c; c++)
        if (*c < 32 || *c >= 127 || *c == '"' || *c == '\\')
            *c = ' ';
    j->ref = malloc(HBP_MAX_LINE_BYTES);
    j->enc = malloc(2 * HBP_MAX_LINE_BYTES + 64);
    j->block = HBP_MALLOC_BULK(HBP_BLOCK_MAX);
    if (!j->ref || !j->enc || !j->block) {
        hbp_job_free(j);
        return -1;
    }
    return 0;
}

void hbp_job_free(hbp_job_t *j)
{
    free(j->ref);
    free(j->enc);
    free(j->block);
    j->ref = j->enc = j->block = NULL;
}

static void flush_block(hbp_job_t *j)
{
    if (!j->block_lines)
        return;
    emitf(j, "%dw", j->block_bytes + 2);
    uint8_t head[2] = {0, (uint8_t)j->block_lines};
    emit(j, head, 2);
    emit(j, j->block, (size_t)j->block_bytes);
    j->block_bytes = j->block_lines = 0;
}

int hbp_page_begin(hbp_job_t *j, int bytes)
{
    if (bytes <= 0 || bytes > HBP_MAX_LINE_BYTES)
        return j->err = -2;
    if (j->pages == 0) {
        static const uint8_t zeros[128];
        emit(j, zeros, sizeof(zeros));
        emitf(j, "\033%%-12345X@PJL\n@PJL JOB NAME=\"%s\"\n", j->name);
        // the page settings: one set per job
        emitf(j, "\033%%-12345X@PJL\n");
        if (j->dpi == 1200)
            emitf(j, "@PJL SET RAS1200MODE = TRUE\n@PJL SET RESOLUTION = 600\n");
        else
            emitf(j, "@PJL SET RAS1200MODE = FALSE\n@PJL SET RESOLUTION = %d\n", j->dpi);
        emitf(j, "@PJL SET ECONOMODE = OFF\n@PJL SET SOURCETRAY = AUTO\n@PJL SET MEDIATYPE = PLAIN\n");
        emitf(j, "@PJL SET PAPER = %s\n@PJL SET PAGEPROTECT = AUTO\n@PJL SET ORIENTATION = PORTRAIT\n", j->paper);
        emitf(j, "@PJL ENTER LANGUAGE = PCL\n\033E\033&l1X");
    }
    j->pages++;
    j->bytes = bytes;
    j->line = 0;
    emitf(j, "\033*b1030m");
    return j->err;
}

int hbp_page_line(hbp_job_t *j, const uint8_t *bits)
{
    if (j->err)
        return j->err;
    // the first line of a band is coded on its own
    bool fresh = j->line % HBP_BAND_LINES == 0;
    if (fresh)
        flush_block(j);
    size_t n = hbp_encode_line(bits, fresh ? NULL : j->ref, j->bytes, j->enc);
    if (j->block_bytes + n >= HBP_BLOCK_MAX) {
        flush_block(j);
        n = hbp_encode_line(bits, NULL, j->bytes, j->enc);
    }
    memcpy(j->block + j->block_bytes, j->enc, n);
    j->block_bytes += (int)n;
    j->block_lines++;
    if (bits)
        memcpy(j->ref, bits, (size_t)j->bytes);
    else
        memset(j->ref, 0, (size_t)j->bytes);
    j->line++;
    return j->err;
}

int hbp_page_end(hbp_job_t *j)
{
    flush_block(j);
    emitf(j, "1030M\f");
    return j->err;
}

int hbp_job_end(hbp_job_t *j)
{
    if (j->pages)
        emitf(j, "\033%%-12345X@PJL\n@PJL EOJ NAME=\"%s\"\n\033%%-12345X\n", j->name);
    int err = j->err;
    hbp_job_free(j);
    return err;
}
