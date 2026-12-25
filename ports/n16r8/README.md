# Epson ET-2400 on ESP32-S3 N16R8

This Arduino port targets an existing 16 MiB flash installation with 8 MiB PSRAM and a 3 MiB application slot at 0x10000. Do not use its application image on a blank board or a different partition layout. Use the COM connector for serial and power. Connect the printer to the native USB host port. Ensure that the board supplies VBUS to the printer.

For the recovery network, open the serial console at 115200 baud and type w. Use the temporary password and URL from the console. Select Change Wi-Fi on the Printer page. Hold BOOT for two seconds to enable changes. The server tests the new profile before saving it. Only use trusted networks. The dashboard uses HTTP and clients with network access can initiate scans.

The standard build includes the print driver. The Arduino staging script enables the port-specific scanner, diagnostics, and settings. This port does not change the partition layout of the standard build.

## Driver

The portable driver uses the upstream IPP server, raster decoder, printer registry and USB host. It accepts 300 and 600 dpi URF or PWG raster, grayscale or RGB, on plain Letter or A4. It samples the printable area at 360 dpi and streams ESC/P-R rows. Each sheet has a separate header and trailer. Use one paper size per job. The driver has no duplex, borderless, or ink level support.

The Epson 1.8.10 PPD identifies the model as MFG Epson and MDL ET-2400 Series. If GET_DEVICE_ID returns no ID, the ESP code checks the Epson vendor ID and an exact USB product name. It does not assume a product ID. A conditional enumeration callback selects USB configuration 1. The app records the last USB descriptor for diagnosis.

## Build the app for the installed partition table

Use a clean output directory. The build used Arduino CLI 1.6.1, Arduino-ESP32 3.3.12, Python 3.12 and Node 24. From the repository root run these commands.

```sh
arduino-cli core install esp32:esp32@3.3.12 --additional-urls https://espressif.github.io/arduino-esp32/package_esp32_index.json
npm --prefix web ci
python3 tools/gen_web.py
python3 ports/n16r8/build.py ../et2400-output
```

The script stages the upstream ESP-IDF C files and selects only the Epson driver. The Arduino entry point replaces board startup, Wi-Fi provisioning and LED controls. It retains the original Wi-Fi keys and stores v2 settings separately in the et2400 namespace. WebDAV, remote firmware updates and the original project's hardware buttons are not part of this build. Only the application in the output directory goes to 0x10000. The app partition is 3 MiB. Do not flash the generated Arduino bootloader or partition files.

## Tests

On Linux with a C compiler, libcurl development files, Python and the web dependencies, run the following commands from the repository root. The host test starts a temporary HTTP server. Use an isolated test machine.

```sh
make -C host test-et2400
make -C host airprint_host rastertoprinter
python3 tools/test_et2400.py
```

The test checks reference hashes and the bytes captured by the host IPP server. To repeat direct comparisons, pass the path to the Epson ESC/P-R 1.8.10 filter executable as the first argument. The reference source archive had SHA-256 05bba6cfff028b46272d8d430dd421491c0c71b9f813ba33d611e3a3dcaa138e. The reference binary is not included. The device owner confirmed printing and scanning on earlier builds. The exact final revision still needs a hardware test.

## USB scanner

The N16R8 port uses interface 0 of USB 04b8:11b5, OUT 01 and IN 82.
The standalone scan driver implements the ESC/I-2 transaction sequence
described in the SANE 1.4.0 epsonds backend. See backend/epsonds-io.c,
epsonds-cmd.c and epsonds.c in the source package at
https://deb.debian.org/debian/pool/main/s/sane-backends/.
The complete set of image formats, resolutions and scan areas still needs hardware tests. The model is absent from that version's
epsonds device list. The mock verifies software behavior only.

## V3 integration checks

After building the host utilities and dashboard, run these commands from the repository root. Run these commands on a Linux test host with GCC, G++, Node, Python, Chromium and the libcurl development files. Use the actual Chromium executable path on your system.

```sh
bash tools/et2400-sim/scan.sh  # requires Python Pillow
bash tools/et2400-sim/test.sh
cd tools/et2400-sim
CHROME_PATH=/usr/bin/chromium python3 integration.py
```

The simulation replaces board peripherals and storage with test doubles. It runs the dashboard and HTTP handlers locally. It does not exercise physical USB, radio, Bonjour discovery or iOS.
