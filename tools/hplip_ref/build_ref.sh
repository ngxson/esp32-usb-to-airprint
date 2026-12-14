#!/bin/bash
# Builds hp_ref and hp_ref_ernie against HPLIP's hpcups encoder (HPLIP 3.26.10,
# downloaded here and never part of the firmware) for tools/compare_hplip.py,
# which checks that components/printers/hp_pcl3gui.c writes the same bytes.
#
# Only the encoder is compiled: Job, Pipeline, RasterSender, Encapsulator,
# Pcl3Gui2, Mode10 (BSD-3-clause) and what they link to: Mode9 (Job.h includes
# it), ErnieFilter (GPL-2.0-or-later; Pcl3Gui2 creates it, and hp_ref_ernie
# runs it), Compressor, Processor, SystemServices and common/utils.c. Not
# HPCupsFilter.cpp (CUPS, PPD, D-Bus) nor EncapsulatorFactory.cpp (every other
# printer language). The CUPS headers are stubs: these files only name
# cups_raster_t and cups_page_header2_t in prototypes. -DUNITTESTING leaves
# the host-specific PJL lines out of the job header.
set -euo pipefail
cd "$(dirname "$0")"
mkdir -p build && cd build
VER=3.26.10
SHA256=55ddf24e22d3050bbbfd95ffd797c20f83d6e962bb40157b3e07a35d9e5eec45
H=hplip-$VER
if [ ! -d $H ]; then
    curl -fsSL -o $H.tar.gz "https://downloads.sourceforge.net/project/hplip/hplip/$VER/$H.tar.gz"
    echo "$SHA256  $H.tar.gz" | sha256sum -c -
    tar xzf $H.tar.gz
fi

mkdir -p stub/cups
cat > stub/cups/cups.h <<'EOF'
/* stub for tools/hplip_ref: nothing of libcups is used */
#pragma once
EOF
cat > stub/cups/raster.h <<'EOF'
/* stub for tools/hplip_ref: the types are only named in prototypes */
#pragma once
typedef struct _cups_raster_s cups_raster_t;
typedef struct cups_page_header2_s cups_page_header2_t;
EOF

# Pcl3Gui2 always runs ErnieFilter: a copy with it off for the byte comparison
sed 's/m_run_ernie_filter = true;/m_run_ernie_filter = false;/' $H/prnt/hpcups/Pcl3Gui2.cpp > Pcl3Gui2_noernie.cpp
grep -q 'm_run_ernie_filter = false;' Pcl3Gui2_noernie.cpp

FLAGS="-O1 -std=gnu++11 -w -DAPDK_LITTLE_ENDIAN -DNDEBUG -DUNITTESTING -Istub -I$H/prnt/hpcups -I$H/prnt -I$H/common"
SRC=""
for f in Job Pipeline RasterSender Encapsulator Mode10 Mode9 Compressor Processor ErnieFilter SystemServices; do
    SRC="$SRC $H/prnt/hpcups/$f.cpp"
done
cc -O1 -w -I$H/common -c $H/common/utils.c -o utils.o
c++ $FLAGS ../hp_ref.cc Pcl3Gui2_noernie.cpp $SRC utils.o -ldl -o hp_ref
c++ $FLAGS ../hp_ref.cc $H/prnt/hpcups/Pcl3Gui2.cpp $SRC utils.o -ldl -o hp_ref_ernie
echo "built $PWD/hp_ref and $PWD/hp_ref_ernie"
