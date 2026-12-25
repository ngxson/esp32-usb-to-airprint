set -eu
cd "$(dirname "$0")"
mkdir -p out
gcc -O1 -g -Wall -Werror -fsanitize=address,undefined -no-pie -I../../ports/n16r8 -I../../components/scanner/include scanner_test.c ../../ports/n16r8/et_scan.c ../../components/scanner/jpeg_enc.c -lm -o out/scancheck
cd out
ASAN_OPTIONS=detect_leaks=0 UBSAN_OPTIONS=halt_on_error=1 ./scancheck
python - <<'PY'
from PIL import Image
for f in ['raw.jpg','direct.jpg']:
 im=Image.open(f)
 im.load()
 assert im.size==(64,64)
 r,g,b=im.getpixel((17,17))
 assert r>210 and g<50 and b<70
print('PASS JPEG pixels')
PY
