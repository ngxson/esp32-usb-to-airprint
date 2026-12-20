// HP PCL3GUI job stream (hp_pcl3gui.h).
//
// pcl3gui_mode10() is a port of Mode10::Process (prnt/hpcups/Mode10.cpp), and
// the job and page framing follows Encapsulator.cpp, Pcl3Gui2.cpp,
// PrinterCommands.h and Job.cpp, all from HPLIP 3.26.10 and under the
// following notice and license:
//
//   Copyright (c) 1996 - 2015, HP Co.
//   All rights reserved.
//
//   Redistribution and use in source and binary forms, with or without
//   modification, are permitted provided that the following conditions
//   are met:
//   1. Redistributions of source code must retain the above copyright
//      notice, this list of conditions and the following disclaimer.
//   2. Redistributions in binary form must reproduce the above copyright
//      notice, this list of conditions and the following disclaimer in the
//      documentation and/or other materials provided with the distribution.
//   3. Neither the name of HP nor the names of its
//      contributors may be used to endorse or promote products derived
//      from this software without specific prior written permission.
//
//   THIS SOFTWARE IS PROVIDED BY THE AUTHOR "AS IS" AND ANY EXPRESS OR IMPLIED
//   WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES OF
//   MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED.  IN
//   NO EVENT SHALL THE AUTHOR BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
//   SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED
//   TO, PATENT INFRINGEMENT; PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS
//   OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON
//   ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
//   (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF
//   THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
//
// Not ported: hpcups' ErnieFilter (GPL, lossy, only there to make rows
// compress better), the speed-mech, duplex, borderless, custom size and
// grayscale commands (never sent for this use), and the PJL comment lines.
#include "hp_pcl3gui.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Rows are 14 KB at 600 dpi: PSRAM when there is some (malloc keeps
// allocations up to 16 KB in scarce internal RAM)
#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#define PCL3GUI_MALLOC_BULK(n) heap_caps_malloc_prefer((n), 2, MALLOC_CAP_SPIRAM, MALLOC_CAP_DEFAULT)
#else
#define PCL3GUI_MALLOC_BULK(n) malloc(n)
#endif

#define WHITE 0x00FFFFFEu       // kWhite: pixels are compared without blue's LSB

static void emit(pcl3gui_job_t *j, const void *data, size_t len)
{
    if (j->err || !len)
        return;
    int r = j->sink(j->user, data, len);
    if (r < 0)
        j->err = r;
    else
        j->bytes_out += len;
}

static void emitf(pcl3gui_job_t *j, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void emitf(pcl3gui_job_t *j, const char *fmt, ...)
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
// mode 10 (Mode10.cpp)

enum { LITERAL = 0, RLE = 0x80 };
enum { SRC_NEW = 0x00, SRC_W = 0x20, SRC_NE = 0x40, SRC_CACHED = 0x60 };

static inline uint32_t get_px(const uint8_t *row, unsigned i)
{
    const uint8_t *p = row + 3 * i;
    return WHITE & ((uint32_t)p[0] << 16 | (uint32_t)p[1] << 8 | p[2]);
}

static inline void put_px(uint8_t *row, unsigned i, uint32_t px)
{
    uint8_t *p = row + 3 * i;
    px &= WHITE;
    p[0] = (uint8_t)(px >> 16);
    p[1] = (uint8_t)(px >> 8);
    p[2] = (uint8_t)px;
}

// 2 bytes of deltas against the seed pixel, 0 if they do not fit
static uint16_t short_delta(uint32_t px, uint32_t up)
{
    int dr = (int)((px >> 16) & 0xff) - (int)((up >> 16) & 0xff);
    int dg = (int)((px >> 8) & 0xff) - (int)((up >> 8) & 0xff);
    int db = (int)(px & 0xff) - (int)(up & 0xff);     // even: both LSBs are 0
    if (dr <= 15 && dr >= -16 && dg <= 15 && dg >= -16 && db <= 30 && db >= -32)
        return (uint16_t)((((unsigned)dr << 10) & 0x7c00) | (((unsigned)dg << 5) & 0x3e0) |
                          ((unsigned)(db / 2) & 0x1f) | 0x8000);
    return 0;
}

static uint8_t *put_pixel(uint8_t *o, uint32_t px, uint32_t up)
{
    uint16_t d = short_delta(px, up);
    if (d) {
        *o++ = (uint8_t)(d >> 8);
        *o++ = (uint8_t)d;
    } else {
        px >>= 1;       // drops blue's LSB, the top bit is 0
        *o++ = (uint8_t)(px >> 16);
        *o++ = (uint8_t)(px >> 8);
        *o++ = (uint8_t)px;
    }
    return o;
}

static uint8_t *put_vli(uint8_t *o, unsigned n)
{
    do {
        unsigned b = n < 255 ? n : 255;
        *o++ = (uint8_t)b;
        if (n == 255)
            *o++ = 0;
        n -= b;
    } while (n);
    return o;
}

size_t pcl3gui_mode10(uint8_t *cur, const uint8_t *seed, int pixels, uint8_t *out)
{
    uint8_t *o = out;
    const unsigned last = (unsigned)pixels - 1;

    // A sentinel replaces the last pixel, so that the scans below stop there:
    // a colour that differs from the pixel before it and from the seed's.
    // As in hpcups, the search compares the unmasked value, which can carry
    // past 24 bits (a last pixel of R = G = 255) and then store a colour that
    // does not differ after all; the scans also stop at the last pixel, which
    // only changes anything in that case (hpcups reads past the row there).
    const uint32_t real_last = get_px(cur, last);
    uint32_t new_last = real_last;
    while (get_px(cur, last - 1) == new_last || get_px(seed, last) == new_last)
        put_px(cur, last, new_last += 0x100);       // one more green

    unsigned x = 0;
    uint32_t cached = WHITE;
    do {
        uint8_t cmd;
        unsigned count;
        int src = SRC_NEW;

        // pixels equal to the seed's: copied
        unsigned copy = x;
        while (x < last && get_px(seed, x) == get_px(cur, x))
            x++;
        copy = x - copy;

        if (x == last) {
            put_px(cur, last, real_last);
            if (get_px(seed, x) == real_last)
                break;
            // the last pixel: a literal of one new pixel (the cache is not updated)
            cmd = LITERAL;
            src = SRC_NEW;
            count = 1;
            x++;
        } else {
            unsigned start = x;
            uint32_t run = get_px(cur, x);
            x++;
            while (x < last && get_px(cur, x) == run)
                x++;
            x--;
            count = x - start;
            cmd = LITERAL;
            if (count > 0) {
                x++;
                count++;
                if (cached == run)
                    src = SRC_CACHED;
                else if (get_px(seed, x - count + 1) == run)
                    src = SRC_NE;
                else if (x - count > 0 && get_px(cur, x - count - 1) == run)
                    src = SRC_W;
                else {
                    src = SRC_NEW;
                    cached = run;
                }
                cmd = RLE;
            }
            if (x == last && real_last == run) {        // the last pixel joins the run
                put_px(cur, last, real_last);
                count++;
                x++;
            }
            if (count == 0) {           // a literal
                uint32_t px = get_px(cur, x);
                if (cached == px)
                    src = SRC_CACHED;
                else if (get_px(seed, x + 1) == px)
                    src = SRC_NE;
                else if (x > 0 && get_px(cur, x - 1) == px)
                    src = SRC_W;
                else {
                    src = SRC_NEW;
                    cached = px;
                }
                start = x;
                uint32_t next = get_px(cur, x + 1), prev;
                do {
                    if (++x == last) {      // the last pixel always ends the literal
                        put_px(cur, last, real_last);
                        x++;
                        break;
                    }
                    prev = next;
                } while (prev != (next = get_px(cur, x + 1)) && prev != get_px(seed, x));
                count = x - start;
            }
        }

        if (cmd == LITERAL) {
            *o++ = (uint8_t)(LITERAL | src | (copy < 3 ? copy : 3) << 3 | (count - 1 < 7 ? count - 1 : 7));
            if (copy >= 3)
                o = put_vli(o, copy - 3);
            // the first pixel is coded only when it is new; after the 8th, and
            // then every 255, one byte of how many are left (at most 255)
            for (unsigned k = src == SRC_NEW ? 1 : 2; k <= count; k++) {
                unsigned at = x - count + k - 1;
                o = put_pixel(o, get_px(cur, at), get_px(seed, at));
                if (k >= 8 && (k - 8) % 255 == 0)
                    *o++ = (uint8_t)(count - k < 255 ? count - k : 255);
            }
        } else {
            *o++ = (uint8_t)(RLE | src | (copy < 3 ? copy : 3) << 3 | (count - 2 < 7 ? count - 2 : 7));
            if (copy >= 3)
                o = put_vli(o, copy - 3);
            if (src == SRC_NEW)
                o = put_pixel(o, get_px(cur, x - count), get_px(seed, x - count));
            if (count - 2 >= 7)
                o = put_vli(o, count - 9);
        }
    } while (x <= last);
    return (size_t)(o - out);
}

// ---------------------------------------------------------------------------
// job (Encapsulator.cpp, Pcl3Gui2.cpp, Job.cpp)

static const uint8_t RESET[] = {0x1b, 'E'};
static const uint8_t UEL[] = {0x1b, '%', '-', '1', '2', '3', '4', '5', 'X'};

int pcl3gui_job_init(pcl3gui_job_t *j, pcl3gui_sink_t sink, void *user, const char *name,
                     const pcl3gui_settings_t *s)
{
    memset(j, 0, sizeof(*j));
    if (s->width < 2 || s->width > PCL3GUI_MAX_WIDTH || s->dpi <= 0 || s->dpi > 0xffff)
        return -1;
    j->sink = sink;
    j->user = user;
    j->s = *s;
    // PJL quotes the name: plain ASCII without quotes or backslashes
    snprintf(j->name, sizeof(j->name), "%s", name && name[0] ? name : "AirPrint");
    for (char *c = j->name; *c; c++)
        if (*c < 32 || *c >= 127 || *c == '"' || *c == '\\')
            *c = ' ';
    size_t bytes = (size_t)s->width * 3;
    j->cur = PCL3GUI_MALLOC_BULK(bytes);
    j->seed = PCL3GUI_MALLOC_BULK(bytes);
    j->out = PCL3GUI_MALLOC_BULK(PCL3GUI_MODE10_MAX(s->width));
    if (!j->cur || !j->seed || !j->out) {
        pcl3gui_job_free(j);
        return -1;
    }
    memset(j->seed, 0xff, bytes);
    return 0;
}

void pcl3gui_job_free(pcl3gui_job_t *j)
{
    free(j->cur);
    free(j->seed);
    free(j->out);
    j->cur = j->seed = j->out = NULL;
}

int pcl3gui_page_begin(pcl3gui_job_t *j)
{
    const pcl3gui_settings_t *s = &j->s;
    if (j->pages == 0) {
        emit(j, RESET, sizeof(RESET));
        emit(j, UEL, sizeof(UEL));
        emitf(j, "@PJL SET STRINGCODESET=UTF8\n@PJL JOBNAME=\"%s\"\n", j->name);
        emitf(j, "@PJL ENTER LANGUAGE=PCL3GUI\n");
    }
    j->pages++;
    j->in_page = true;
    j->data_sent = false;
    j->skip = 0;
    emitf(j, "\033&l%dH\033&l%dM\033&l%dA\033*o%dM", s->media_source, s->media_type, s->paper, s->quality);
    const uint8_t subtype[] = {0x1b, '*', 'o', '5', 'W', 0x0d, 0x03, 0x00, (uint8_t)(s->media_subtype >> 8),
                               (uint8_t)s->media_subtype};
    emit(j, subtype, sizeof(subtype));
    // configure raster data: format 6, colour only (1 component), the
    // resolution, compression 10, orientation 1, 32 bits, 1 plane
    const uint8_t crd[] = {0x1b, '*', 'g', '1', '2', 'W', 0x06, 0x07, 0x00, 0x01,
                           (uint8_t)(s->dpi >> 8), (uint8_t)s->dpi, (uint8_t)(s->dpi >> 8), (uint8_t)s->dpi,
                           0x0a, 0x01, 0x20, 0x01};
    emit(j, crd, sizeof(crd));
    emitf(j, "\033&u%dD\033*t%dR\033*r%dS\033&l-2H\033*r1A\033*p%dY", s->dpi, s->dpi, s->width, s->top);
    return j->err;
}

uint8_t *pcl3gui_row_buffer(pcl3gui_job_t *j)
{
    return j->cur;
}

static bool white_row(const uint8_t *rgb, size_t n)
{
    for (size_t i = 0; i < n; i++)
        if (rgb[i] != 0xff)
            return false;
    return true;
}

// Mode10::Flush: the seed row back to white
static void flush(pcl3gui_job_t *j)
{
    if (j->seeded)
        memset(j->seed, 0xff, (size_t)j->s.width * 3);
    j->seeded = false;
}

static int send_row(pcl3gui_job_t *j, const uint8_t *rgb)
{
    size_t bytes = (size_t)j->s.width * 3;
    if (rgb != j->cur)
        memcpy(j->cur, rgb, bytes);
    if (j->skip > 0) {
        flush(j);
        emitf(j, "\033*b%dY", j->skip);
        j->skip = 0;
    }
    j->data_sent = true;
    size_t n = pcl3gui_mode10(j->cur, j->seed, j->s.width, j->out);
    emitf(j, "\033*b%uW", (unsigned)n);
    emit(j, j->out, n);
    // the row (its last pixel masked) is the next seed
    uint8_t *t = j->seed;
    j->seed = j->cur;
    j->cur = t;
    j->seeded = true;
    j->rows_sent++;
    return j->err;
}

int pcl3gui_page_row(pcl3gui_job_t *j, const uint8_t *rgb)
{
    if (j->err || !j->in_page)
        return j->err ? j->err : -2;
    if (!rgb || white_row(rgb, (size_t)j->s.width * 3)) {
        j->skip++;
        return 0;
    }
    return send_row(j, rgb);
}

int pcl3gui_page_end(pcl3gui_job_t *j)
{
    if (!j->in_page)
        return j->err ? j->err : -2;
    if (!j->data_sent && j->skip > 0) {     // a white page: one white row
        j->skip = 0;
        memset(j->cur, 0xff, (size_t)j->s.width * 3);
        send_row(j, j->cur);
    }
    flush(j);
    emit(j, "\033*rC\f", 5);
    j->in_page = false;
    j->data_sent = false;
    j->skip = 0;
    return j->err;
}

int pcl3gui_job_end(pcl3gui_job_t *j)
{
    if (j->pages) {
        emit(j, RESET, sizeof(RESET));
        emit(j, UEL, sizeof(UEL));
    }
    int err = j->err;
    pcl3gui_job_free(j);
    return err;
}

int pcl3gui_job_cancel(pcl3gui_job_t *j)
{
    if (j->pages) {
        static const uint8_t zeros[256];
        for (int n = 0; n < 4087; n += 256)
            emit(j, zeros, 4087 - n < 256 ? 4087 - n : 256);
        emit(j, UEL, sizeof(UEL));
    }
    int err = j->err;
    pcl3gui_job_free(j);
    return err;
}
