// Reference streams from brlaser's own encoder (src/job.cc, src/line.cc;
// no CUPS needed) for tools/compare_brlaser.py: the same 1-bit pages
// (P4 PBM) that host/bjl_host hbp encodes.
//
//   brl_ref <600|1200> <A4|LETTER> out.prn page1.pbm [page2.pbm ...]
#include <stdio.h>
#include <stdlib.h>
#include <vector>

#include "job.h"

static FILE *page;
static int bpl;
static bool short_read;     // a page had fewer rows than its header says

static bool next_line(std::vector<uint8_t> &buf)
{
    if (fread(buf.data(), 1, buf.size(), page) == buf.size())
        return true;
    short_read = true;
    return false;
}

#define PBM_MAX 1000000    // pixels per side

// A PBM header number, after whitespace and # comments
static bool pbm_number(FILE *f, int *v)
{
    int c;
    while ((c = fgetc(f)) != EOF) {
        if (c == '#')
            while ((c = fgetc(f)) != EOF && c != '\n')
                ;
        else if (c != ' ' && c != '\t' && c != '\r' && c != '\n' && c != '\v' && c != '\f')   // PBM whitespace
            break;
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
    return c != EOF;    // the one whitespace byte before the raster is consumed
}

// "P4", width, height (comments allowed); the raster follows
static bool pbm_header(FILE *f, int *w, int *h)
{
    return fgetc(f) == 'P' && fgetc(f) == '4' && pbm_number(f, w) && pbm_number(f, h) && *w > 0 && *h > 0;
}


int main(int argc, char **argv)
{
    if (argc < 5) {
        fprintf(stderr, "usage: brl_ref <600|1200> <A4|LETTER> out.prn page.pbm...\n");
        return 2;
    }
    FILE *out = fopen(argv[3], "wb");
    if (!out)
        return 1;
    {
        job j(out, "AirPrint");
        page_params p = {};
        p.num_copies = 1;
        p.resolution = atoi(argv[1]);
        p.sourcetray = "AUTO";
        p.mediatype = "PLAIN";
        p.papersize = argv[2];
        for (int i = 4; i < argc; i++) {
            int w, h;
            page = fopen(argv[i], "rb");
            if (!page || !pbm_header(page, &w, &h))
                return 1;
            bpl = (w + 7) / 8;
            j.encode_page(p, h, bpl, next_line);
            fclose(page);
        }
    }
    // a buffered write that failed: the stream is truncated (brlaser's own
    // fflush result is lost: the error flag keeps it)
    bool write_error = ferror(out) != 0;
    bool close_error = fclose(out) != 0;
    return write_error || close_error || short_read;
}
