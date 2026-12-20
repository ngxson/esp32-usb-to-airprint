#!/bin/bash
# Builds brl_ref against brlaser's encoder (https://github.com/pdewacht/brlaser,
# GPL-2.0-or-later, downloaded here and never part of the firmware) for
# tools/compare_brlaser.py, which checks that components/printers/brother_hbp.c
# writes the same bytes.
set -euo pipefail
cd "$(dirname "$0")"
mkdir -p build && cd build
REV=2a49e3287c70c254e7e3ac9dabe9d6a07218c3fa    # master, 2023-02-20 (after v6)
if [ ! -d brlaser ]; then
    git clone -q https://github.com/pdewacht/brlaser.git
fi
git -C brlaser checkout -q $REV
c++ -O1 -std=c++11 -Ibrlaser/src ../brl_ref.cc brlaser/src/job.cc brlaser/src/line.cc -o brl_ref
echo "built $PWD/brl_ref"
