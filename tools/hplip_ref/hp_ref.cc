// Reference streams from HPLIP's own hpcups encoder (Job + Pcl3Gui2 + Mode10,
// prnt/hpcups, BSD-3-clause; built by build_ref.sh, never part of the
// firmware) for tools/compare_hplip.py: the same printable-area RGB pages
// (P6 PPM) that host/bjl_host pcl3gui encodes, with the job attributes
// HPCupsFilter::startPage would set from the Deskjet 2540's PPD:
//   media source 7 (Auto), plain paper (media type 0, subtype 0), colour
//   (cupsRowStep 0), Draft (-2) at 300 dpi / Best (1) at 600 dpi, PCL paper
//   26 (A4) or 2 (Letter), HPMechOffset 60, printable_start_y = the mech
//   offset (so ESC *p0Y, as the driver sends), no duplex, not borderless,
//   total_pages 0 (no speed-mech commands, as in hpcups).
// Rows whose bytes are all 0xFF are passed as NULL (HPCupsFilter's
// isBlankRaster). Built with -DUNITTESTING, so the job header holds no PJL
// besides ENTER LANGUAGE (compare_hplip.py drops our two extra PJL lines).
//
//   hp_ref <300|600> <A4|LETTER> out.prn page1.ppm [page2.ppm ...]
//
// hp_ref is built with Pcl3Gui2's ErnieFilter switched off (byte-exact
// comparison); hp_ref_ernie with it on, as hpcups prints (lossy: compared
// after decoding only).
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <vector>

#include "CommonDefinitions.h"
#include "Job.h"
#include "Pcl3Gui2.h"
#include "SystemServices.h"

static bool read_ppm(const char *path, int &w, int &h, std::vector<BYTE> &rgb)
{
    FILE *f = fopen(path, "rb");
    int max;
    if (!f)
        return false;
    bool ok = fscanf(f, "P6 %d %d %d", &w, &h, &max) == 3 && max == 255 && fgetc(f) != EOF && w > 0 && h > 0;
    if (ok) {
        rgb.resize((size_t)w * 3 * h);
        ok = fread(rgb.data(), 1, rgb.size(), f) == rgb.size();
    }
    fclose(f);
    return ok;
}

int main(int argc, char **argv)
{
    if (argc < 5) {
        fprintf(stderr, "usage: hp_ref <300|600> <A4|LETTER> out.prn page.ppm...\n");
        return 2;
    }
    int dpi = atoi(argv[1]);
    bool letter = !strcasecmp(argv[2], "LETTER");
    std::vector<std::vector<BYTE> > pages(argc - 4);
    int w = 0, h = 0;
    std::vector<int> heights;
    for (int i = 4; i < argc; i++) {
        int pw, ph;
        if (!read_ppm(argv[i], pw, ph, pages[i - 4])) {
            fprintf(stderr, "cannot read %s\n", argv[i]);
            return 1;
        }
        if (i > 4 && pw != w) {
            fprintf(stderr, "%s: width %d, the first page's is %d\n", argv[i], pw, w);
            return 1;
        }
        w = pw;
        h = ph;
        heights.push_back(ph);
    }
    // SystemServices::Send writes to stdout
    int fd = open(argv[3], O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0 || dup2(fd, STDOUT_FILENO) < 0)
        return 1;
    close(fd);

    static JobAttributes ja;
    memset(&ja, 0, sizeof(ja));
    ja.media_source = 7;
    ja.color_mode = 0;
    ja.e_duplex_mode = DUPLEXMODE_NONE;
    ja.print_borderless = 0;
    ja.krgb_mode = 0;
    ja.mech_offset = 60;
    ja.total_pages = 0;
    ja.quality_attributes.media_type = 0;
    ja.quality_attributes.media_subtype = 0;
    ja.quality_attributes.print_quality = dpi == 600 ? 1 : -2;
    ja.quality_attributes.horizontal_resolution = dpi;
    ja.quality_attributes.vertical_resolution = dpi;
    ja.quality_attributes.actual_vertical_resolution = dpi;
    ja.media_attributes.pcl_id = letter ? 2 : 26;
    ja.media_attributes.printable_width = w;
    ja.media_attributes.printable_height = h;
    ja.media_attributes.printable_start_y = (ja.mech_offset * dpi) / 1000;
    strcpy(ja.printer_language, "pcl3gui2");

    SystemServices sys(0, 0, (char *)"ref");
    Job job;
    if (job.Init(&sys, &ja, new Pcl3Gui2()) != NO_ERROR) {
        fprintf(stderr, "Job::Init failed\n");
        return 1;
    }
    std::vector<BYTE> row((size_t)w * 3);
    for (size_t p = 0; p < pages.size(); p++) {
        ja.media_attributes.printable_height = heights[p];
        job.StartPage(&ja);
        for (int y = 0; y < heights[p]; y++) {
            const BYTE *src = pages[p].data() + (size_t)y * w * 3;
            bool blank = src[0] == 0xFF && !memcmp(src + 1, src, (size_t)w * 3 - 1);
            memcpy(row.data(), src, row.size());     // Mode10 changes the row's last pixel
            if (job.SendRasters(NULL, blank ? NULL : row.data()) != NO_ERROR) {
                fprintf(stderr, "SendRasters failed\n");
                return 1;
            }
        }
        job.NewPage();
    }
    job.Cleanup();
    return fflush(stdout) != 0 || ferror(stdout);  // a failed write: the stream is truncated
}
