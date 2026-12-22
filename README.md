# Add AirPrint / AirScan support to your old printer, using just a cheap ESP32-S3

> [!IMPORTANT]
> This project is actively looking for contributors to add support for more printers. Most importantly, you need to really own the printer you add: every driver must be tested on the real hardware, not only in emulation. See [Adding a printer](#adding-a-printer) to get started.


Turns any USB-only printers into a wireless printer and scanner. An ESP32-S3 board plugs into the printer's USB port and joins your WiFi:

- **Print** from iPhone, iPad and Mac (AirPrint), Android (Mopria) and Linux, with no drivers or apps.
- **Scan** from any browser, from Image Capture and Preview on a Mac, or with the button on the board.
- **A web app** on your phone or computer: print PDFs and pictures, scan, keep the files in the browser, and put pages together (rotate, crop, ID card copies) into a PDF.

![](./docs/IMG_3577.jpeg)

| | |
|---|---|
| ![](./docs/screenshot-printer.png) | ![](./docs/screenshot-scanned.png) |
| ![](./docs/screenshot-files.png) | ![](./docs/screenshot-process.png) |

## Supported printers

### Tested on hardware

| Printer | Printing | Scanning | Added in |
|---|---|---|---|
| Canon PIXMA MG2550S | Colour, 300 and 600 dpi | yes | Original driver |
| Canon PIXMA MG2510 | Colour | yes | Original driver, [tested in #16](https://github.com/ngxson/esp32-usb-to-airprint/pull/16) |
| Canon PIXMA G1010 | Colour, 600 dpi tested. 300 dpi not tested on paper. | No scanner | [#12](https://github.com/ngxson/esp32-usb-to-airprint/pull/12) |
| Canon MF221d (MF220 series) | Black and white, including duplex | yes (flatbed only) | [#15](https://github.com/ngxson/esp32-usb-to-airprint/pull/15) |
| Brother HL-2140 | Black and white, 600 dpi | No scanner | [#21](https://github.com/ngxson/esp32-usb-to-airprint/pull/21) |
| Brother HL-L2300D | Black and white, 600 dpi, single-sided (Letter, A4, Legal, A5) | No scanner | [#13](https://github.com/ngxson/esp32-usb-to-airprint/pull/13) |
| Grozziie TP732H | Thermal labels, 80 × 130 mm at 203 dpi | No scanner | [#10](https://github.com/ngxson/esp32-usb-to-airprint/pull/10) |
| HP Deskjet 2540 | Colour, 300 and 600 dpi | Not supported | [#22](https://github.com/ngxson/esp32-usb-to-airprint/pull/22) |
| Kyocera FS-1040 | Black and white, 600 dpi | No scanner | [#14](https://github.com/ngxson/esp32-usb-to-airprint/pull/14) |

### Expected to work

These models have drivers but haven't been tested on hardware. The [PIXMA drivers](https://github.com/ngxson/esp32-usb-to-airprint/commit/7398e0d245e66c7189f4fa109c4c59d57047dad0) predate the community PRs.

| Series | Models | Scan |
|---|---|---|
| [Canon MF220](https://github.com/ngxson/esp32-usb-to-airprint/pull/15) | Other MF220 series models | yes (glass only) |
| [HP Deskjet 2540](https://github.com/ngxson/esp32-usb-to-airprint/pull/22) | Other models through 2546R | not supported |
| Canon MG2400 | MG2410 to MG2490 | yes |
| Canon MG2500 | MG2510 to MG2590 (except MG2510 and MG2550S) | yes |
| Canon P200 | P200 | no scanner |
| Canon MG2900 | MG2910 to MG2990 | yes |
| Canon MG3000 | MG3010 to MG3090 | yes |
| Canon E470 | E470 to E478 | yes |
| Canon E460 | E460 to E468 | yes |
| Canon iP2800 | iP2810 to iP2899 | no scanner |
| Canon E3100 | E3170 to E3195 | yes |
| Canon TS3100 | TS3110 to TS3195 | yes |
| Canon MP230 | MP230 to MP237 | yes |
| Canon iP2700 | iP2700 to iP2788 | no scanner |
| Canon MP250, MP270, MP280 | MP250 to MP288 | yes |
| Canon MP490, MP493, MP495 | MP490 to MP499 | yes |
| Canon MX340, MX350 | MX340 to MX358 | yes (glass only) |
| Canon MX360, MX410, MX420 | MX360 to MX428 | yes (glass only) |

The firmware recognises the printer when it is plugged in. Two printers can be attached at once through a powered USB hub (the `supermini` build has hub support on; for the `esp32s3` build set `CONFIG_USB_HOST_HUBS_SUPPORTED=y` in `sdkconfig.defaults` and delete `sdkconfig.esp32s3`, which PlatformIO regenerates from the defaults, or turn it on with `pio run -e esp32s3 -t menuconfig`): each gets its own AirPrint queue (the second is announced as "<model> @ <printer name>"), and the web page lets you pick one when printing. Not every pair fits: the ESP32-S3 has 8 USB host channels, and the hub plus a Canon with its scanner (an MG2500) take all of them, so such a printer cannot share the hub with a second one (the channel budget is in AGENTS.md). A printer the firmware does not know is shown as "not supported" and is not printed to. Other printers? Please open an issue or a PR.

The drivers also work from a Linux CUPS server, without the board: see [tools/cups/README.md](tools/cups/README.md).

## What you need

Just one thing: An ESP32-S3 dev board with two USB-C ports:

![](./docs/amazon.png)

Optionally: a SSD1315 OLED screen and a 3D-printed case, see later in this tutorial

## Setup

**Step 1: Hardware.** Plug the ESP32-S3 into your computer via the COM port on the ESP32 board (NOT the port labelled "USB")

![](./docs/IMG_3538.jpeg)

**Step 2: Settings.** Build once (`pio run`): this creates `.env`. Edit it:
   ```
   WIFI_SSID=your-network
   WIFI_PASSWORD=your-password
   PRINTER_NAME=Canon MG2500 (ESP32)
   HOSTNAME=canon-mg2500
   MODE=debug
   ```
   `MODE=debug` lets you update the board over WiFi later (see below); `MODE=normal` does without. `.env` is git-ignored, so your WiFi password stays local.

**Step 3: Flash.** Connect the board's **COM** port to your computer and run `pio run -t upload`. PlatformIO finds the board's serial port; if several are connected, add `--upload-port /dev/cu.usbmodem…`.

For an ESP32-S3 with **8 MB flash and 2 MB embedded PSRAM** (S3R2), use the separate environment instead:

```sh
pio run -e esp32s3r2 -t upload --upload-port /dev/cu.usbmodem56CC0497941
pio device monitor --port /dev/cu.usbmodem56CC0497941 --baud 115200
```

Replace the serial port if yours differs. This environment uses two 3 MB OTA slots and quad PSRAM. Its serial uploader paces writes for bridges that lose esptool's larger packets. The smaller PSRAM buffer may not keep a large scan; the web UI streams 600 dpi scans instead. For later WiFi updates, build the same environment with `pio run -e esp32s3r2 -t ota`.

## Using it

Plug the printer to the port labelled "USB"

NOTE: You may also need to bridge the "USB-OTG" solder join on the board, so that it supplies 5V to the printer. While the printer doesn't actively use 5V, it sense the USB plug using this signal.

- **The web app:** open `http://canon-mg2500.local/` (your `HOSTNAME`) on your phone or computer.
- **The button on the board** (BOOT, or one on GPIO4): press to scan, press twice for a test page, hold 2 s to cancel.
- **Print from a phone or a Mac:** on an iPhone, Share → Print and pick the printer. On a Mac, add it in System Settings → Printers & Scanners.
- **Scan on a Mac:** open Image Capture (or Preview → File → Import from Scanner) and pick the printer.

### Uploads to Nextcloud or WebDAV

On the `esp32s3` build, open **Settings** on the printer page. Paste the HTTPS WebDAV URL from Nextcloud Files settings (e.g. `https://cloud.example.com/remote.php/dav/files/alex/`), enter your username and an app password, and pick an existing folder such as `Scans`. The server needs a publicly trusted certificate. The 4 MB Super Mini build omits WebDAV to fit the OTA slots.

When upgrading an existing build, back up any custom settings and regenerate `sdkconfig.esp32s3` from `sdkconfig.defaults`. The defaults use PSRAM for TLS, prefer it for WiFi and lwIP, and limit the TCP receive window to 11520 bytes. With internal RAM only, certificate verification can fail during an upload.

- In **Files**, open a file or select several, then choose **Upload to WebDAV**. Files go through the ESP32 one at a time. A failed upload stops the batch. The printer asks the server not to overwrite existing files.
- **Auto upload scans to WebDAV** sends completed button and web scans as `scan-<id>.jpg`. A kept scan occupies the scan buffer until the upload ends. For streamed 600 dpi web scans, keep the browser open until the upload finishes. AirScan/eSCL scans stay local.
- Use a trusted LAN. The printer page uses HTTP without authentication. Anyone with access can change the destination, enable automatic uploads or send files. The ESP32 stores the app password in NVS and never sends it back to the browser. **Remove credentials** clears the configuration.

To lock the settings, set these in `.env` before building:

```ini
WEBDAV_URL=https://cloud.example.com/remote.php/dav/files/alex/
WEBDAV_USERNAME=alex
WEBDAV_PASSWORD=your-app-password
WEBDAV_FOLDER=Scans
WEBDAV_AUTO_UPLOAD=1
```

Any nonempty value locks all five settings and overrides NVS. URL, username and password are required. The folder defaults to the WebDAV root and auto-upload defaults to off (`0`). Invalid settings disable uploads. Clear all five and rebuild to use the saved settings again. The app password is part of the firmware image, so keep that image private. The host server reads the same keys from its process environment.

## Adding OLED screen and buttons

This step is **optional**, you can connect a SSD1315 OLED screen with the pinout below:

| OLED | ESP32-S3 |
|---|---|
| VCC | 3V3 |
| GND | GND |
| SCL | GPIO41 |
| SDA | GPIO42 |

Connect it before powering on: the board only looks for it at startup.

![](./docs/IMG_3568.jpeg)

For buttons, wire each one between a pin and GND:

| Button | ESP32-S3 | Action |
|---|---|---|
| 1 | GPIO4 | Same as BOOT (scan, test page, cancel) |
| 2 | GPIO5 | Not assigned: add your own in `on_user_button()` (`src/main.c`) |

While the screen is off, a press only wakes it up.

## ESP32-S3 Super Mini

The small Super Mini boards (ESP32-S3FH4R2: 4 MB flash, 2 MB PSRAM) work too, with their own build: use `-e supermini` in every command (`pio run -e supermini -t upload`, `pio run -e supermini -t ota`). It has a 4 MB partition table, quad PSRAM and the OLED on pins the board breaks out:

| OLED | Super Mini |
|---|---|
| VCC | 3V3 |
| GND | GND |
| SDA | GPIO8 |
| SCL | GPIO9 |

The buttons stay on GPIO4 and GPIO5, and the RGB LED on GPIO48.

The Super Mini has a single USB-C port, and the printer needs it:
- Flash it first over that port (hold BOOT while plugging it in if the upload does not find it), with `MODE=debug` so later updates go over WiFi.
- Then plug the printer in through a USB-C OTG adapter (USB-C plug to USB-A socket) and power the board from its **5V** pin. The serial log is on the TX/RX pins (GPIO43/44, 115200 baud); in debug mode `pio run -e supermini -t logs` shows it over WiFi.
- The printer needs 5 V on the port's VBUS to notice it is plugged in. On many Super Minis a diode sits between VBUS and the 5V pin, so 5 V fed into the 5V pin does not reach the port. Measure VBUS at the adapter's USB-A socket; if it is not about 5 V, bridge the diode or feed 5 V to the socket directly.
- With 2 MB of PSRAM, the scan buffer is about 1.4 MB: kept scans up to 150 dpi (A4 is about 400 KB) are fine, 300 dpi kept scans of busy pages can fail, and 600 dpi is streamed as on the bigger board.

## Development

The host AirPrint server needs libcurl development headers. Its WebDAV settings last until the server exits. `WEB=1 tools/run_tests.sh` tests uploads against a local WebDAV stand-in.

Set `MODE=dev` and flash: print jobs are processed but not printed, and scans show a built-in test page.

On the computer, without the board: `make -C host && cd host && ./airprint_host`, then open http://localhost:8631/ (an emulated printer and scanner). To work on the web app with live reloading: `cd web && npm run dev` (it talks to that server; `DEVICE=http://<board IP> npm run dev` talks to the board).

Technical details are in [AGENTS.md](AGENTS.md).

## Adding a printer

Each printer model is a driver in `components/printers/`, listed in `printers.c`; the firmware picks the one of the printer that is plugged in. A Canon PIXMA whose stream is close to the MG2500's is one line in `canon_pixma.c`; another printer is a new file in the same folder. See [AGENTS.md](AGENTS.md) for details.

## License

MIT, see [LICENSE](LICENSE).

The printer and scanner protocols follow [Gutenprint](https://gimp-print.sourceforge.io/) and [SANE](http://www.sane-project.org/)'s pixma backend; the Brother laser stream follows [brlaser](https://github.com/pdewacht/brlaser) (only compared against in the tests, not included). The HP Deskjet stream follows HPLIP's hpcups (https://developers.hp.com/hp-linux-imaging-and-printing): its mode 10 compression and PCL3GUI framing are ported from HPLIP's BSD-3-clause sources (Copyright (c) 1996 - 2015, HP Co.; the notice and license are kept in `components/printers/hp_pcl3gui.c`), and its GPL ErnieFilter is not used. The JPEG encoder's DCT is a translation of libjpeg's `jfdctint.c`: this software is based in part on the work of the Independent JPEG Group. The web UI bundles [Svelte](https://svelte.dev/) (MIT) and [pdf.js](https://mozilla.github.io/pdf.js/) (Apache-2.0).

The Kyocera driver (`components/printers/kyocera_kpsl.c`) is a port of [rastertokpsl-re](https://github.com/sv99/rastertokpsl-re), copyright 2015 svolkov, Apache-2.0 ([license](components/printers/LICENSE.rastertokpsl-re)). It compresses with [JBIG-KIT](https://www.cl.cam.ac.uk/~mgk25/jbigkit/) 2.1 (`components/printers/jbig/`: `jbig.c`, `jbig.h`, `jbig_ar.c` and `jbig_ar.h` from the official release's `libjbig/`, unmodified), copyright 1995-2014 Markus Kuhn, GPL-2.0-or-later ([license](components/printers/jbig/COPYING)): a firmware built with it is distributed under the GPL, and its source is this repository.
