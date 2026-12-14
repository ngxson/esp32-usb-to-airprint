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

static bool next_line(std::vector<uint8_t> &buf)
{
    return fread(buf.data(), 1, buf.size(), page) == buf.size();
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
            if (!page || fscanf(page, "P4 %d %d", &w, &h) != 2 || fgetc(page) == EOF)
                return 1;
            bpl = (w + 7) / 8;
            j.encode_page(p, h, bpl, next_line);
            fclose(page);
        }
    }
    return fclose(out) != 0;   // a buffered write that failed: the stream is truncated
}
