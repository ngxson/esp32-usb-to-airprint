set -e
cd "$(dirname "$0")"
mkdir -p host tools out
cp ../../tools/test_et2400.py tools/
sed -i 's/RS300-600/RS300/' tools/test_et2400.py
cp ../../ports/n16r8/et_port.* .
cp ../../ports/n16r8/et_scan.* .
sed -e '1i#include "et_port.h"\nextern void mock_init(void);' -e '/signal(SIGPIPE/i\    mock_init();' -e '/return webdav_http/i\    if(et_http(h,method,path))return true;' ../../host/airprint_host.c > server.c
python -c "from PIL import Image; Image.new('RGB',(600,425),(230,30,50)).save('out/card.jpg')"
sed -i '/scfg.io = cfg.driver/c\    extern pixma_io_t et_mock_usb(void); scfg.io=et_mock_usb();' server.c
ln -sfn ../../components components
inc="-I. -I../../host -Icomponents/airprint/include -Icomponents/airprint -Icomponents/scanner/include -Icomponents/scanner -Icomponents/webui/include -Icomponents/oled/include -Icomponents/printers/include -Icomponents/canon_bjl/include -Icomponents/webdav/include"
flags="-DET2400_PORT -DET2400_ONLY -O1 -g -no-pie -fsanitize=address,undefined"
gcc $flags $inc -c et_scan.c server.c ../../host/fake_iclass.c components/airprint/{raster,printer_driver,airprint,events,ipp}.c components/printers/{printers,epson_et2400}.c components/{canon_bjl,scanner,webui,oled,webdav}/*.c
gcc $flags $inc -Dmain=run_tests -c scanner_test.c
g++ $flags $inc -Istubs mock.cpp *.o -lm -lpthread -lcurl -o host/airprint_host
cp ../../host/rastertoprinter host/
CARD_JPG="$PWD/out/card.jpg" ASAN_OPTIONS=detect_leaks=0 UBSAN_OPTIONS=halt_on_error=1 python tools/test_et2400.py
