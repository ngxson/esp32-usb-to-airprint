"""Stage the upstream ESP-IDF C modules for the existing Arduino partition layout."""

from pathlib import Path
import shutil, subprocess, sys, os

here = Path(__file__).resolve().parent
root = here.parents[1]
out = Path(sys.argv[1]).resolve()
sketch = out / "EpsonUSB"
src = sketch / "src"
src.mkdir(parents=True, exist_ok=True)
shutil.copy(here / "EpsonUSB.ino", sketch)
os.chdir(root)
if not Path("components/webui/web_assets.c").exists():
    subprocess.run([sys.executable, "tools/gen_web.py"], check=True)
for group in ["airprint", "canon_bjl", "scanner", "webui", "webdav"]:
    for path in (root / "components" / group).rglob("*"):
        if path.suffix in (".h", ".c"):
            shutil.copy(path, src)
for name in ["usb_printer", "print_job", "airprint_esp"]:
    for ext in [".h", ".c"]:
        shutil.copy(root / "src" / (name + ext), src)
shutil.copy("src/status_led.h", src)
shutil.copy("components/printers/epson_et2400.c", src)
registry = Path("components/printers/printers.c").read_text()
(src / "printers.c").write_text("#define ET2400_ONLY 1\n" + registry)
(src / "port_settings.h").write_text("""
#define PRINTER_NAME "Epson ET-2400 USB"
#define MODE "normal"
#define WEBDAV_URL ""
#define WEBDAV_USERNAME ""
#define WEBDAV_PASSWORD ""
#define WEBDAV_FOLDER ""
#define WEBDAV_AUTO_UPLOAD ""
""")


def edit(file, before, after):
    path = src / file
    s = path.read_text()
    assert s.count(before) == 1, before
    path.write_text(s.replace(before, after))


# Record the latest descriptor even if the USB class driver never attaches.
edit(
    "usb_printer.c",
    "static bool accept_descriptor(",
    """
static uint32_t last_id;
uint32_t last_usb_id(void) { return __atomic_load_n(&last_id, __ATOMIC_RELAXED); }
static bool accept_descriptor(""",
)
edit(
    "usb_printer.c",
    "    (void)desc;",
    """
    __atomic_store_n(&last_id, ((uint32_t)desc->idVendor << 16) | desc->idProduct, __ATOMIC_RELAXED);""",
)
edit("airprint_esp.c", '"local_config.h"', '"port_settings.h"')
edit(
    "print_job.c",
    '#include "print_job.h"',
    '#define CONFIG_PRINTER_DRIVER "epson-et2400"\n#include "print_job.h"',
)
edit(
    "webdav.c",
    "#ifdef CONFIG_ESPTOOLPY_FLASHSIZE_4MB",
    "#if 1 // no scanner uploads on this port",
)
for source in ("et_port.cpp","et_port.h","et_scan.c","et_scan.h"):
    shutil.copy(here / source, src)
for target in ("airprint.c","printer_driver.c","airprint_esp.c","usb_printer.c","scan_service.c","epson_et2400.c"):
    dest = src / target
    dest.write_text('#define ET2400_PORT 1\n' + dest.read_text())
fqbn = (
    "esp32:esp32:esp32s3:CDCOnBoot=default,USBMode=default,FlashSize=16M,"
    "PartitionScheme=app3M_fat9M_16MB,PSRAM=opi,DebugLevel=info"
)
subprocess.run(
    [
        "arduino-cli",
        "compile",
        "--jobs",
        "7",
        "--fqbn",
        fqbn,
        "--build-path",
        out / "build",
        sketch,
    ],
    check=True,
)
shutil.copy(out / "build/EpsonUSB.ino.bin", out / "ET2400-USB-v3.2-0x10000.bin")
