# AGENTS.md: technical notes for working on this project

User-facing setup is in README.md. This file is the technical record: how the firmware works, what was observed on the real hardware, how everything is verified, and what to watch out for.

## Working rules

- **Never credit an AI assistant as a co-author.** Do not add a `Co-authored-by:` trailer for Claude, Codex, Copilot or any other AI tool, including when squashing or merging a PR. Keep human authors and co-authors.

> [!IMPORTANT]
> PRs adding support for a new printer should ideally include a photo of a test page printed through the ESP32. This shows other owners of the same model that printing works on real hardware.

- **Verify before touching hardware.** Every change goes through the host tests (`tools/run_tests.sh`, with `GUTENPRINT=1 AIRPRINT=1` for printing, IPP, scanning or HTTP changes, `WEB=1` for the web UI) and, when firmware behaviour changes, the QEMU self test (`tools/qemu_selftest.sh`).
- **Flash only with the user's go-ahead.** That includes OTA updates (`pio run -t ota`, `tools/remote.py upload`), reboots and the `panic` test. Reading `/info`, the remote log, the status pages and the serial log of a running board is fine. A real scan is harmless but scans whatever is on the glass: the user's documents are private, so don't describe them and don't keep copies.
- **Never read or print the secrets** in `.env` or the generated `src/local_config.h`. To check whether a key is set, test for a non-empty value without printing it, e.g. `grep -qE '^WIFI_SSID=.+' .env`. Reading a non-secret key (`HOSTNAME`, `MODE`) is fine.
- **Keep the core portable.** `components/canon_bjl`, `components/airprint`, `components/printers` and `components/scanner` build both natively (`host/`) and for the ESP32. Platform specifics go behind hooks or `#ifdef ESP_PLATFORM`.
- **Optimisations must not change output.** Pure speed changes must keep the reference CRCs below unchanged.
- **Don't edit a script while it runs.** bash reads scripts as it goes; an edit during `qemu_selftest.sh` broke a run with a syntax error.

## Current state of the hardware (2026-10-07)

- The board sits at the printer, plugged into its USB port, with no USB cable to a computer. Everything is remote: `tools/remote.py`, `pio run -t ota`, `pio run -t logs`.
- `.env` has `MODE=debug`, `HOSTNAME=canon-mg2500`, `PRINTER_NAME=canon-mg2500`. The board is at <board-ip>. `canon-mg2500.local` takes about 5 s to resolve from the Mac (the firmware is IPv4-only and macOS also waits for an IPv6 address); the IP answers at once, so `remote.py --host <board-ip>` is quicker.
- Flashed over USB once with the rollback bootloader and the partition table with the `coredump` partition; since then updated over OTA (eSCL build on `ota_1`, confirmed).
- Working on the real hardware: printing (AirPrint from iOS), scanning from the web page (kept and streamed), eSCL from macOS Image Capture, remote log, OTA with confirmation.
- Not yet on the board: the Svelte web UI, the event stream and the button scan (tested on the host, in headless Chrome and in QEMU).
- 2026-11-08: a streamed 600 dpi scan crashed the board (panic, cache error) on a build whose ELF was gone. From the core dump alone: the panic landed in the `/events` hub thread inside `select()` while the scan thread was in `encode_block` on the other core; the bad access itself is not identified yet. The user also reports boards that stay dead after such scans (no reboot): more likely a hang than a panic, since a panic always resets (RTC watchdog armed by the panic handler). Since then: the symbol table, `.pio/elf`, the scan state in the core dump and the panicking task watchdog, on the board since 2026-11-08 (OTA to `ota_1`, confirmed; `/symbols` answers with the build's 6743 functions).
- 2026-10-07: an I2C OLED wired to SCL GPIO41 / SDA GPIO42; the screen build went on over OTA (`ota_1`, confirmed) and finds the display at 0x3C. Whether the picture is right (SSD1306 vs SH1106) is still to be checked by eye.

## Layout

```
components/canon_bjl/   portable C
  canon_bjl.c           MG2500-family job/raster stream generator (A4, Letter; per-model
                        variants), PackBits, dither, CRC
  bjl_render.c          RGB/gray lines -> CMYK, dot gain correction, dithering
  testpage.c            line-by-line test page renderer
components/airprint/    portable C (BSD sockets + pthreads)
  include/printer_driver.h  the printer model interface (capabilities, raster -> printer data, status)
  printer_driver.c      shared driver helpers: paper for a page, URF string
  airprint.c            HTTP/1.1 + IPP server (ports 631 and 80), job table,
                        raster -> printer pipeline, http_handler hook, status JSON
  events.c              live state for the web UI: GET /events (SSE), /api/state
  ipp.c                 IPP message codec
  raster.c              streaming URF / PWG raster decoder
  icon_png.h            128x128 PNG, generated by tools/gen_icon.py
components/printers/    portable C: the printer drivers
  printers.c            the list of drivers, printer_driver_find(), printer_driver_match()
  canon_pixma.c         Canon MG2500 and 23 related series: canon_bjl + bjl_render, test
                        page, IVEC status
  tp_label.c            Grozziie TP732H 80 mm thermal label printer (its Windows driver's stream)
  tspl_label.c          Rongta RP425 (label printer, 203 dpi, TSPL or ZPL): gray -> 1-bit bitmaps, test label
  brother_hbp.c         Brother host-based laser stream (PJL + line deltas, brlaser's format)
  brother_laser.c       Brother HL-2140: gray -> clustered-dot halftone -> brother_hbp, test page
  hp_pcl3gui.c          HP PCL3GUI stream (mode 10 rows, hpcups' framing; BSD-3 port)
  hp_deskjet.c          HP Deskjet 2540: RGB rows -> hp_pcl3gui, test page
components/scanner/     portable C (pthreads)
  pixma_scan.c          MG2500 scan protocol (from SANE's pixma backend)
  jpeg_enc.c            baseline JPEG encoder fed line by line (integer only)
  scan_service.c        scan jobs, stream / last modes, /scan and /eSCL endpoints, button
  shared_buf.c          the big PSRAM buffer shared by scans and the dev capture
  fake_scanner.c        emulated scanner: device side of the protocol, test page
components/oled/        portable C: the status screen
  oled_ui.c             128x64 layout from the print/scan state, 5x7 font
components/webui/       portable C: the web UI's files from flash (gzip, ETag)
  web_assets.c          generated by tools/gen_web.py from web/dist (git-ignored)
web/                    the web UI: Svelte 5 + TypeScript + Vite (see Web UI)
  src/lib/              logic: urf, ipp, layout, pdfwriter, source (pdf.js), print,
                        scan, files (IndexedDB), process, device (events)
  src/views/            Printer, Scanner, Files, Process
  src/components/       sidebar, dialogs (print, viewer, picker, crop, ID card)
  tests/                node unit tests (*.test.ts), e2e.mjs (headless Chrome)
src/                    firmware (ESP-IDF via PlatformIO)
  main.c                button, LED, screen, startup, OTA confirmation task
  usb_printer.c         USB host driver: printer class (bulk OUT + IVEC back
                        channel) and the scanner interface (synchronous bulk I/O)
  airprint_esp.c        glue: printer and scanner hooks, status mapping, mDNS
                        (_ipp, _uscan), shared buffer allocation, dev mode
  debug.c               MODE=debug: log ring + live stream, RTC log tail, core
                        dumps, OTA with rollback, /info (HTTP 8080, log 2323)
  symtab.c              reads the symbol table after an app image (crash names, /symbols)
  wifi.c                WiFi station, SNTP
  print_job.c           per USB slot: the driver (the attached printer's, else CONFIG_PRINTER_DRIVER), its
                        handshake, the test page job
  status_led.c          WS2812 over RMT
  oled.c                status screen: I2C (SSD1306 / SH1106), state polling, sleep
  qemu_selftest.c       app_main of the `qemu` env (dry runs, IPP, scans, debug server)
  Kconfig.projbuild     test page resolution, LED GPIO/brightness, button GPIOs
                        (BOOT, its twin, the user button), screen pins /
                        controller / rotation / sleep
host/                   native builds of the portable code (make -C host)
  bjl_host              test page / encoder / unit tests
  airprint_host         the AirPrint server on the Mac with the web UI, jobs ->
                        out/job-N.prn, scanning from the emulated scanner,
                        SIGUSR1 = the button, GET /dev/oled.pbm = the screen
  scan_host             scanner protocol tests, JPEG output for check_jpeg.py
  oled_host             screen drawing tests, every screen -> out/oled-*.pbm
  rastertoprinter       CUPS filter (cups_filter.c): CUPS raster v3 / PWG / URF -> a driver's
                        printer data, for printers without a board (tools/cups/)
tools/
  run_tests.sh          all host checks (optional parts via env vars, see below)
  qemu_selftest.sh      the firmware on emulated ESP32-S3: IPP, prints, scans, OTA, crash
  remote.py             MODE=debug board over WiFi: info, log, upload, reboot, crash, panic, level
  ota_target.py         PlatformIO targets: pio run -t ota / -t logs; after each firmware.bin
                        the symbol table and the ELF kept in .pio/elf/<elf sha256>.elf
  gen_symbols.py        function names appended to firmware.bin (add, check, lookup)
  bjl_decode.py         decodes a printer stream, validates it, renders PNGs
  tp732h_decode.py      the same for the TP732H label printer
  cups/                 TP732H through Linux CUPS: PPD, udev rule and socket units, README
  raster_to_png.py      shows a URF / PWG document as a PNG
  check_jpeg.py         strict JPEG decode (djpeg), size, dpi, PSNR against a reference
  compare_gutenprint.py byte-for-byte comparison against Gutenprint
  compare_brlaser.py    the Brother encoder byte-for-byte against brlaser's (brlaser_ref/build_ref.sh first)
  hbp_decode.py         decodes a Brother stream, validates it, renders PNGs
  compare_hplip.py      the HP encoder byte-for-byte against hpcups (hplip_ref/build_ref.sh first)
  pcl3gui_decode.py     decodes an HP PCL3GUI stream, validates it, renders PNGs
  tspl_decode.py        decodes a TSPL or ZPL label stream, validates it, renders PNGs (--ref: dot for dot)
  gen_label_urf.py      a 203 dpi URF document of two labels and the dots a driver should make of it
  gutenprint_ref/       builds Gutenprint 5.3.5 and renders its reference streams (MG2500 and
                        one model per canon_bjl stream variant; GP_DRIVER=<driver> for others)
  gen_local_config.py   PlatformIO pre-script: .env.example + .env -> src/local_config.h
  gen_web.py            PlatformIO pre-script (and host/Makefile): builds web/ when
                        it changed (npm ci, npm run build), packs web/dist
  gen_icon.py           printer icon -> components/airprint/icon_png.h
  oled_preview.py       out/oled-*.pbm -> out/oled.png (all screens on one sheet)
  gen_sd_pinout.py      docs/sd_card_pinout.png (SD card idea, parked)
  testdata/             PPD for cupsfilter, ipptool cancel test; tp732h/: streams captured
                        from the TP732H's Windows driver, an A6 label PDF
sdkconfig.defaults      all ESP-IDF settings
sdkconfig.defaults.qemu added for the qemu env only (DIO flash)
sdkconfig.defaults.supermini  added for the supermini env only (4 MB flash, quad PSRAM,
                        OLED on SDA GPIO8 / SCL GPIO9)
partitions.csv          nvs, otadata, phy_init, ota_0, ota_1 (4 MB each), coredump (128 KB)
partitions_4mb.csv      supermini: the same with 1.875 MB slots (image + symbol table must fit)
```

## Configuration

- `.env.example` (committed) lists every key with its default. `.env` (git-ignored) overrides them, and is created from the example on the first build. Every key becomes `#define KEY "value"` in `src/local_config.h`. Keys: `WIFI_SSID`, `WIFI_PASSWORD`, `PRINTER_NAME`, `HOSTNAME`, `MODE`.
- `MODE`:
  - `normal`: printing and scanning.
  - `debug`: `normal` plus remote access (log, core dumps, OTA; see Debug mode). What the board runs now.
  - `dev`: fake printer (jobs converted and captured, nothing printed) and the emulated scanner (scans of the test page at about USB speed).
- `sdkconfig.defaults` holds all ESP-IDF settings; the qemu env adds `sdkconfig.defaults.qemu` through `board_build.cmake_extra_args`. The generated `sdkconfig.<env>` is git-ignored; delete it to pick up changed defaults. Notable settings: `-O2`, 32 KB I-cache / 64 KB D-cache, QIO flash, octal PSRAM (`SPIRAM_MALLOC_ALWAYSINTERNAL=16384`: allocations up to 16 KB stay internal), `LWIP_MAX_SOCKETS=28`, rollback bootloader, ELF core dump to flash, a task watchdog that panics (`ESP_TASK_WDT_PANIC`: a hang leaves a core dump and reboots), FreeRTOS trace facility (task list in `/info`).
- `PROJECT_VER` is set in `CMakeLists.txt`, because ESP-IDF's `git describe` fails in a repository without commits. The project name is `usb_host_probe` (OTA uploads must match it).

## Build and test

```
pio run -e esp32s3                  # firmware
pio run -e esp32s3 -t upload        # flash over USB (only with the user's go-ahead)
pio run -e esp32s3 -t ota           # build + update over WiFi (MODE=debug board; go-ahead needed)
pio run -e esp32s3 -t logs          # follow the board's log over WiFi
tools/run_tests.sh                  # unit tests (C and web), test pages, scans + JPEG checks, firmware build
GUTENPRINT=1 AIRPRINT=1 tools/run_tests.sh   # + Gutenprint equivalence, AirPrint, scanning and eSCL over HTTP, events, button
WEB=1 tools/run_tests.sh            # + the web UI in headless Chrome (needs Google Chrome)
QEMU_XTENSA=/path/qemu-system-xtensa QEMU_LIB_PATH=/opt/homebrew/lib tools/qemu_selftest.sh
cd web && npm run dev               # the web UI with live reload, against host/airprint_host on 8631
                                    # (DEVICE=http://<board-ip> npm run dev: against the board)
cd web && npm run check             # svelte-check (types)
make -C host rastertoprinter CFLAGS=-O2   # the CUPS filter for a server (tools/cups/README.md)
```

The npm registry configured on this Mac does not answer; install with `npm install --registry=https://registry.npmjs.org/`. `typescript` stays at 6.x: `svelte-check` 4.7 refuses 7.

What the host tests cover:
- `bjl_host selftest`: encoder unit tests; every Canon driver's test page against the direct `canon_bjl` one; the Brother line coding decoded back (4000 lines: blank, noise, runs, over 254 edits) and its job frame; the choice of driver for a device (`printer_driver_match`: USB ids, model names with and without " series", other makers); test page streams decoded by `bjl_decode.py`.
- `bjl_host tp732h-check`: each capture in `tools/testdata/tp732h/` decoded, its pixels printed again through the TP732H driver (with 100 white rows below, which it must drop) must give the same bytes. Then, with `cupsfilter` installed, `label-a6.pdf` through CUPS's chain and `rastertoprinter`, decoded by `tp732h_decode.py` (`host/out/tp-label.png`).
- `GUTENPRINT=1`: our encoder fed Gutenprint's ink planes must reproduce Gutenprint's stream byte for byte: the MG2500 at 300 and 600 dpi, Letter, 2 pages, and the same four for one Gutenprint model of each other stream variant (`compare_gutenprint.py --model`).
- `scan_host selftest`: the pixma protocol against `fake_scanner` at 75-600 dpi and odd areas (x not a multiple of 32, a 6 px strip at the right edge), busy retries, a consumer stopping the scan, a cancel during warm-up, a scanner error mid-image, invalid parameters. Every delivered line is compared pixel by pixel with the test page; the fake flags any protocol violation, unread reply or unclosed session. JPEG encoder: odd sizes, padding, early finish.
- `scan_host scan`: whole pipeline to JPEG for A4/Letter at 150-600 dpi, checked by `check_jpeg.py` (djpeg strict decode, size, dpi, PSNR >= 38 dB).
- `oled_host`: pixel layout, glyphs, scaling, clipping, UTF-8; then every screen (booting, no printer, ready, ink low, unknown printer, no paper, printing, printed, test page, scanning, scanned, failed, no WiFi) into `host/out/oled.png`. Look at it after any layout change.
- Web unit tests (`web/tests/*.test.ts`, run by node's type stripping, so `src/lib` files they import must stay plain TypeScript: no parameter properties, no extension-less imports): URF round trips (colour, gray, every packet kind, > 256 equal lines) against a decoder written from the format description, plus `raster_to_png.py` on the same output; the PDF writer (xref offsets, read back by pdf.js); layout (paper pixels equal canon_bjl's, rotations, fit inside the printable area); IPP encoding, JFIF dpi, auto-crop.
- `AIRPRINT=1`: ipptool IPP 1.1/2.0/Everywhere, printing URF/PWG documents rendered by macOS's own filters, cancel while printing; scanning over HTTP (stream through a 64 KB ring identical to the direct scan, a kept scan that does not fit, busy, client leaving mid-scan, cancel); an eSCL session (capabilities XML, a 5 x 4 in region compared with the test page crop, one page per job, job state, cancel of a queued job, feeder refused); the web UI's files (gzip, 304), a button scan (SIGUSR1) read while it is scanned and identical to the direct scan, its progress on `/events`; the status screen drawn from the live state (`/dev/oled.pbm`) while printing, after the cancel, while scanning and after the scan (`oled-live-*` in `oled.png`).
- `WEB=1` (`web/tests/e2e.mjs`, playwright-core driving the installed Chrome): upload a PDF and a photo, print 2 pages at 300 dpi and the photo at 600 dpi (the jobs are decoded by `bjl_decode.py`), scan from the page, a button scan that a second browser shows live and saves (and two tabs of one browser save once), Process (rotate, ID card from a file, PDF export, viewer), the phone layout. Screenshots in `host/out/ui-*.png`; no page errors allowed. The CUPS sample files are gzipped on disk (ipptool unpacks them): the test unpacks them first.

What the QEMU self test covers (about 10 minutes):
- dry-run test pages (CRCs), IPP conformance, URF prints whose CRCs must match the host build; the web UI on port 80 (page, gzip asset, 304, `/scan` redirect), `/api/state` and the first `/events` event;
- scans through the emulated scanner: streamed 150 dpi A4 and 300 dpi Letter (ring wraps) byte-identical to the host build; a kept scan refused cleanly;
- debug server: `/info`, `/log`, the live log; OTA: a non-image and a truncated image refused, an update rebooted before it confirmed itself rolled back by the bootloader, an update through `remote.py upload` confirmed; a deliberate crash: reset reason, crash summary in the log with the board's own function names (`panic_cb+0x...`), `/symbols` is the running build's table, core dump decoded by `remote.py crash --symbols` (the board's table: `panic_cb`, `StoreProhibited`) and by `remote.py crash` with the ELF kept in `.pio/elf` (finds `panic_cb`), erased;
- no display on the emulated I2C bus: reported, screen disabled, no `oled` task in `/info`.

QEMU setup: builds are at https://github.com/espressif/qemu/releases (`esp-develop-9.2.2-20260417`, `qemu-xtensa-softmmu-...-aarch64-apple-darwin`). That build only needs `/opt/homebrew/lib` (pixman, libgcrypt, SDL2); older builds also needed Homebrew's `libslirp` (`brew fetch libslirp`, unpack, add its lib dir to `QEMU_LIB_PATH`). macOS strips `DYLD_*` variables before they reach scripts, so the script sets them itself. Host ports forwarded: 18631 (IPP), 18000 (web), 18080 (debug), 12323 (log). A QEMU left running by an aborted run keeps those ports: kill it before the next run.

To try things on the Mac: `cd host && ./airprint_host` (port 8631), then http://localhost:8631/ (the web UI) or the eSCL endpoints; `pkill -USR1 airprint_host` presses the button. `FAKE_SCANNER_KBPS` (0: no delays, default 800) and `SCAN_BUF_KB` (default 7680) vary the emulated USB rate and the buffer size. To try macOS Image Capture against it, announce it: `dns-sd -R "MG2500 Test Scanner" _uscan._tcp local 8631 txtvers=1 vers=2.0 rs=eSCL "ty=Canon MG2500 series" pdl=image/jpeg cs=color is=platen duplex=F UUID=<uuid> adminurl=... representation=...` (use a name that cannot be mistaken for the real printer).

Reference CRC-32s (any change to these must be intentional):

| stream | CRC-32 |
|---|---|
| test page 300 dpi (`DRY RUN` info line) | `ff7b1f0b` |
| test page 600 dpi | `b10887b8` |
| macOS `document-a4.pdf` -> URF 600 dpi, 4 pages | `7e989e74` |
| macOS `onepage-a4.pdf` -> URF 600 dpi | `fa541aca` |
| macOS `onepage-a4.pdf` -> URF 300 dpi | `537df0da` |

Emulated scanner JPEGs (quality 85, test page): 150 dpi A4 158071 bytes, 300 dpi A4 376798, 300 dpi Letter 367685.

## The MG2500 on USB (observed)

```
04a9:176d "Canon" "MG2500 series"
  interface 0 alt 0: class ff/00/ff        scanner (pixma protocol)
    endpoint 0x07 bulk OUT, 0x88 bulk IN, 0x89 interrupt IN, max packet 64
  interface 1 alt 0: class 07/01/02        printer, bidirectional
    endpoint 0x01 bulk OUT, 0x82 bulk IN, max packet 64
IEEE 1284 ID: MFG:Canon;CMD:BJL,BJRaster3,BSCCe,IVEC,IVECPLI;MDL:MG2500 series;
  CLS:PRINTER;DES:Canon MG2500 series;VER:2.050;STA:10;FSI:00;HRI:D;...
port status 0x18 (selected, no error)
```

- The ESP32-S3 USB OTG port is full-speed only (12 Mbit/s, 64-byte bulk packets); the MG2500 falls back to it.
- Plugging in and out works at any time: new devices are queued (`pending`: several devices behind a hub can arrive between two looks; with hub support on, ESP-IDF never reports the hub itself to clients) and each one with a printer-class interface takes the first free slot (`USB_PRINTER_SLOTS` = 2, `s_slot[]`): two printers at once behind a hub. A device that arrives while both slots are taken (or being torn down) stays queued until one is free. `DEV_GONE` tears that slot down and a re-plug waits for that. Every `usb_printer_*` call takes the slot; logs say `[slot]`. The client's event queue holds 16 (ESP-IDF drops events beyond it). Hubs: `CONFIG_USB_HOST_HUBS_SUPPORTED` is on for the supermini env only; seen working on hardware 2026-12-13 (the Brother HL-2140 behind a powered hub that also powers the board).
- USB host channels: the S3 has 8 (`OTG_NUM_HOST_CHAN`), held for good by every device's EP0 (even unopened), every endpoint of a claimed interface and the hub (EP0 + interrupt). Running out is not recovered by ESP-IDF 5.5 (the device does not enumerate). Hub 2 + MG2500 6 (printer 2, scanner 3 incl. its interrupt endpoint, EP0) = 8: an MG2500 leaves no room for a second printer. Hub 2 + Brother 3 + HP 3 (EP0, bulk OUT, bulk IN each) = 8. The scanner interface is claimed only on Canon devices (`CANON_VID`): HP's vendor scan interface would otherwise cost 3 channels.
- Error recovery: a failed bulk OUT transfer leaves ESP-IDF's pipe halted (every later transfer refused): `recover_out` halts, flushes and clears it at the end of the job (and before the next), plus CLEAR_FEATURE(ENDPOINT_HALT) after a STALL. A printer that takes no data for 120 s without reporting paper out or an error (port status) ends the job (`log_stall`, `stalled`): its transfers are aborted at the end of the job, and the job (or test page) is reported failed, as is one whose last bytes did not reach the printer (`usb_printer_job_end`, the `job_close` hook's return). The end of a job waits for transfers still in flight. Control transfers: 5 s, one at a time per slot (`ctrl_inflight`: a timed-out one still on EP0 blocks the next instead of being mistaken for it), and the teardown takes the slot's control mutex and waits for EP0 before closing the device. OUT transfers are 2 x 4 KB per printer (internal DMA RAM).
- Back channel: only Canon printers are read (IVEC status, `back_channel`); a read posted to another maker's printer (seen with a Brother laser and an HP inkjet) never completes and kept polling the bus the page data shares, and their sync points no longer wait 5 s for a reply.
- `usb_printer.c` logs the descriptors and reads the IEEE 1284 ID over EP0 (no claim needed), then asks `print_job_accept` (`printer_driver_match`): only a printer a driver takes gets its interface (and a Canon's scanner interface) claimed and its transfers allocated (two 4 KB OUT transfers per slot, internal DMA RAM). An unknown printer keeps its slot as "unsupported" (shown, never printed to, only EP0 used). One client; per slot, print jobs and scans share the `job_active` claim (`claim_device()`), so they exclude each other on that device; the two slots print independently. The scanner API is not per slot: it uses the first slot with a claimed scanner (`usb_scanner_slot()`). The printer's status polling pauses during a scan (`scan_active`).
- USB-OTG VBUS: a spec-compliant printer only appears on the bus when 5 V is on VBUS, so the board's USB-OTG pads must be bridged.

## Printer drivers (`printer_driver.h`, `components/printers/`)

- A driver is a `printer_driver_t`: id, make and model, IEEE 1284 MFG/MDL, USB VID:PID (0 when unknown), colour, whether the device has a pixma scanner, resolutions (the last is the default), papers (the first is the default), margins in 1/100 mm, `model` (the driver's own data); then the job (`job_begin(driver, io, dpi, paper)`, `page_begin(src_w, src_h, bytes_pp)`, `page_line(y, px)`, `page_end`, `job_end`, optional `job_stats`), an optional `test_page(driver, io, dpi, label)` and an optional `status(state, detail, data, st)` that maps the back channel's last status reply into IPP reasons, message and supplies.
- The driver writes through a `printer_io_t`: `write`, `sync(what)` (flush, then wait for the printer's reply to `what`; the platform waits 5 s, 180 s for "EndJob" if the printer answered "StartJob" (else 5 s), and carries on without a reply) and `progress` (test page: yield every 64 lines).
- `airprint.c` takes everything printer-specific from `airprint_config_t.driver`: IPP media, margins, resolutions, colour attributes, the URF string (`printer_driver_urf`, also in the mDNS TXT record), the paper of a job (`printer_driver_paper_for`: the driver's paper closest in height to the first page), the conversion. The host server picks the driver with `PRINTER_DRIVER=<id>`.
- Choice of driver on the board (`print_job_driver(slot)`, per slot): when a printer is plugged in, `printer_driver_match` looks for a driver with its USB VID:PID, then one with its IEEE 1284 MFG and MDL (case and a " series" suffix ignored); that driver stays until another printer is plugged in to that slot (a printer switched off keeps it). Before any printer, and for an unknown one, `CONFIG_PRINTER_DRIVER` names the queue, but an unknown printer is not printed to (IPP answers "Printer not supported"). When a driver changes or printer 1 comes or goes, `airprint_esp_driver_changed()` updates the IPP make and model and device id, the eSCL make and model (the scanner slot's model, else printer 0's) and the mDNS records (removed and announced again, so `Scan=T` and `_uscan` follow).
- Two printers (`airprint_esp.c`, one `slot_t` per USB slot; printer 1 added with `airprint_add_printer`, `absent` while its slot is empty: hidden in the web UI, refuses jobs, not in mDNS). A queue's identity follows the printer's model, not its slot (which printer gets which slot depends on the order the hub reports them, and iOS keeps a queue by name and UUID): the built-in model (`CONFIG_PRINTER_DRIVER`) is `PRINTER_NAME` at `/ipp/print` with the board's old UUID; any other model is `<model> @ <PRINTER_NAME>` at `/ipp/<driver id>` (e.g. `/ipp/brother-hl2140`), UUID from a CRC of that path (with the RFC 4122 variant bits: with `0c51` / `38d8` there, iOS listed neither printer, 2026-12-14); a second printer of the same model gets ` 2` / `-2`; the name is the one the slot-based build gave the model: iOS finds a saved printer again by its service name and takes the path from the TXT record; with names it no longer found (`<model> @ <hostname>`, `<model> (<hostname>)`), iOS kept printing to the saved `/ipp/print` / `/ipp/print2` (404) and offers no Forget for them, 2026-12-14; the model paths are reserved for slots with a supported printer attached: a slot without one (empty, unsupported, being torn down) keeps its last path unless an attached printer holds it now, else gets a placeholder `/ipp/print<n>` (printer 1's empty slot: `/ipp/print2`). `airprint.c` reads each printer's resource live (`prn_resource`), and the names, paths and UUIDs are double-buffered (`ident_t`). Seen on hardware 2026-12-13 before this: with slot-based names, the queues swapped printers after a reboot. Each has its own job (one job per printer, so both can print at once), status cache, cancel timer and hooks (`ctx` = its slot). The LED shows busy while any job or scan runs. The button's test page goes to the first supported slot (none: a dry run of slot 0); a long press cancels everything. MODE=dev has printer 0 only. `/events` and `/api/state` carry `printers` (an array: id, path, present, supported, device, name, model, color, scanner, resolutions, papers, margins, connected, state, message, reasons, supplies, active, jobs) instead of `printer`. Printer-only models without a known USB id (iP2700, iP2800, P200) are matched by name only; their MDL strings are inferred from Canon's naming, not seen.
- Still Canon-specific outside the driver: `usb_printer.c` reassembles back-channel replies as IVEC XML (`</cmd>`) and fills `state`, `detail`, `data` from `GetStatusResponse`; the scanner is Canon's pixma protocol; the web UI's print dialog has A4/Letter at 300/600 dpi with canon_bjl's printable area (`web/src/lib/layout.ts`).
- The TP732H (`tp_label.c`, below) is the one non-Canon driver: gray only, 203 dpi, one 80 x 130 mm label, no test page, no status.
- A model whose Device ID is only known for some of its modes can set `usb_mdl_prefix`: any device whose MDL starts with `usb_mdl` (and does not go on with a letter or digit) is taken, whatever its MFG; an exact match of another driver wins. A device whose ID names no model, or that has no ID, is matched by its USB manufacturer and product strings instead (`match()` in `print_job.c`).
- Adding one: a Canon model whose stream is one of the `canon_bjl` variants is a `CANON_PIXMA(...)` line in `canon_pixma.c` plus its entry in `printers.c`. Another printer: a new source file in `components/printers/`, listed in `printers.c`, `components/printers/CMakeLists.txt` and `PRINTERS` in `host/Makefile`. Try it with `PRINTER_DRIVER=<id> host/airprint_host` (jobs land in `host/out/job-N.prn`); set `.scanner = false` unless the device is a Canon pixma scanner. The board picks it by USB id or model name; `CONFIG_PRINTER_DRIVER` in `sdkconfig.defaults` only sets the default.
- `bjl_host selftest` checks that every Canon driver's test page is byte-identical to the direct `canon_bjl` test page of its model at every resolution; the reference CRCs below go through the driver on the host (AirPrint prints) and in QEMU (dry runs and prints, `canon-mg2500`, the default with no printer).

## Printer protocol (MG2500 series)

- No page description language: Canon BJ raster commands wrapped in IVEC XML. Sources: Gutenprint 5.3.5 `print-canon.c` (the MG2500 series is the "PIXMA MG2400" model there, model 8002400) and Canon's cnijfilter 4.00 (model 423), which uses the same IVEC operations.
- Job: `StartJob` XML, `ModeShift` XML. Then per page: `ESC [K` reset (first page only), page setup (`ESC (b (q (d (t (c (p (P (T (l (v`), multiraster mode (`ESC (I`, `(J` 8 lines per block, `(L` "CMYK"), and `ESC (F` blocks of PackBits lines, each line terminated by `0x80`, one block per ink per 8 lines. A page ends with FF and `ESC (b 0`. The job ends with `ESC @` and the `EndJob` XML.
- Modes (Gutenprint's MG2400 table):
  - `600x600dpi`: C/M 2 bits per pixel with 3 levels, Y/K 1 bit
  - `300x300dpi`: CMYK all 1 bit
- Paper: A4 (`ESC (P` size `0x03`, 4961×7016 in 1/600") and Letter (`0x0d`, 5100×6600). Borders are 10/10/9/15 pt (left/right/top/bottom).
- Our streams are byte-identical to Gutenprint's, except Gutenprint drops a page's last 8 lines when the height is a multiple of 8 (`canon_write_multiraster` never flushes that block).
- Other models (`bjl_model_t` in `canon_bjl.h`, found by rendering every Canon family in Gutenprint 5.3.5 and comparing it with the MG2500's stream): these send the same XML, modes, inks and raster blocks, and differ only in the page setup. Gutenprint's caps behind each difference: `ESC_P_len`, the `ESC (P` tray byte (`0xff` for these models), `ESC_l_len`, `CANON_CAP_v`, `CANON_CAP_w` (`ESC (w 00`, first page only) and the `control_cmdlist` (an `ESC [K 00 1f` + `BJLSTART\nControlMode=Common\n<cmd>\nBJLEND\n` block before the first reset).

  | variant | `ESC (P` | `ESC (l` | `(v` | `(w` | BJL | series |
  |---|---|---|---|---|---|---|
  | MG2400 | 9 bytes, last `00` | 3 | yes | | | MG2400, MG2500, P200 |
  | MG2900 | 9, last `ff` | 2 | yes | | | MG2900, MG3000, E470, E460 |
  | iP2800 | 9, last `ff` | 3 | yes | | | iP2800 |
  | E3100 | 9, last `ff` | 2 | yes | yes | | E3100, TS3100 |
  | MP230 | 9, last `00` | 3 | | | | MP230 |
  | iP2700 | 6 | 3 | | | `SetSilent=OFF` | iP2700, MP250, MP270, MP280, MP490, MP493, MP495, MX340, MX350, MX360, MX410, MX420 |
  | G1000 | 9, last `ff` | 3 | yes | | | G1010 |

  The G1000 variant also differs in two commands the others share: no `ESC (T` (Gutenprint's G1000 caps lack `CANON_CAP_T`: ink tanks, no cartridge selection) and an `ESC (t` with 7 ink slots in K,C,M,Y order (its `7_K2C3M3Y2` / `7_K2C2M2Y2` inksets: same bits and levels per ink, 24 bytes instead of 42); `ESC (L` stays "CMYK" and the raster blocks are unchanged (`bjl_model_t.no_esc_T`, `ink7_kcmy`).

  Tried on paper: the MG2500 and the G1010 (below). Whether the older ones (iP2700 variant, 2010) answer the IVEC status requests is unknown. Next candidates (2-bit black at 600 dpi, otherwise header bytes): MX370/430, MX390/450, MX470, MX510, MX520, MX530, E500, E510, E560, E600, E610, MG3500.
- Canon G1010 (2026-11-19, a user's printer): `04a9:183c "Canon" "G1010 series"`, printer interface only (07/01/02, bulk OUT 0x01, bulk IN 0x82, 64-byte packets), `MFG:Canon;CMD:BJRaster3,IVEC;MDL:G1010 series;CLS:PRINTER;DES:Canon G1010 series;VER:1.050;STA:10;PSE:KNUJ17904;CID:CA_BJR523_IJP;`. Not in Gutenprint 5.3.5; the G1000 is. The MG2400, MG2900, iP2800 and E3100 streams were all taken (status processing, then idle) and nothing printed; the G1000 stream prints (600 dpi test page, AirPrint from iOS, Mopria from Android). 300 dpi not tried yet. It never answers `StartJob`, `ModeShift` or `EndJob` (with the `bidi 0` StartJob), though `GetStatusResponse` works, so jobs end 5 s after the last byte, before the page is out.
- Back channel: when read, the printer answers with about 1 KB of `GetStatusResponse` XML (status, `status_detail` such as `MarkerSupplyAttention`, Canon fields such as `CIR:CL=000,BK=UK` for ink), e.g. `idle (MarkerSupplyAttention) BST:04;...;CTK:CL,LOW,/,BK,SETZ; CIR:CL=000,BK=UK;...`. Poll it at most every 2 s when idle and every 250 ms during a job, and reassemble replies from the 512-byte reads. Like Canon's driver, we wait up to 5 s for the `StartJob`/`ModeShift` replies and up to 180 s for `EndJob` (the page is done), and carry on if a reply never comes.
- Cancel: stop at a line boundary, finish the page (eject) and end the job. If the printer stops accepting data, after 8 s abort the transfer and send the printer-class SOFT_RESET. The SOFT_RESET also comes from `usb_printer_job_end`, before the device is released (a scan could take it after), when the job's data did not all reach the printer: a failed or stalled transfer, a cancel that cut bytes off, or a driver whose `job_end` / `job_abort` failed. A job whose raster failed (bad data, client gone) but whose driver finished the stream cleanly (the Canon pads and ejects the sheet) gets no reset.

## Printer protocol (Brother HL-2140, host-based laser)

Printed on paper (2026-12-14, an HL-2140 behind a USB hub on a Super Mini): AirPrint from iOS and Windows, A4 and Letter test pages (solid black, 25/50/75 % gray, black and gray text, a large bold title, thin lines).

- Source: brlaser (https://github.com/pdewacht/brlaser, GPL-2.0-or-later), which lists "HL-2140 series" with the Device ID `MFG:Brother;CMD:PJL,HBP;MDL:HL-2140 series;CLS:PRINTER;`. Our encoder (`brother_hbp.c`, MIT) is written from the format; `tools/compare_brlaser.py` builds brlaser's own encoder from a pinned download (`tools/brlaser_ref/build_ref.sh`, never in the firmware) and must get the same bytes for the same 1-bit pages (document, noise, blank, Letter, 2 pages, 1200 dpi): identical on all six (run 2026-12-13). The format is described in `brother_hbp.h`.
- Job: 128 NUL bytes, PJL `JOB NAME`, then once per job the PJL page settings (`RAS1200MODE`, `RESOLUTION`, `ECONOMODE OFF`, `SOURCETRAY AUTO`, `MEDIATYPE PLAIN`, `PAPER A4|LETTER`, `PAGEPROTECT AUTO`, `ORIENTATION PORTRAIT`), `ENTER LANGUAGE = PCL`, `ESC E`, `ESC &l1X`. A page: `ESC *b1030m`, blocks `<n>w NUL <lines>` (under 16350 bytes, a new block every 64 lines), `1030M FF`. Lines are 1 bit per pixel, each coded as edits against the line above (replace / repeat, at most 254 edits), the first line of a block on its own; blank = `0xFF`. PJL `EOJ` at the end.
- The driver: 600 dpi always (brlaser only trusts 300 dpi mode on some models): a 300 dpi page has its pixels doubled, so the web UI's 300 dpi and AirPrint clients that pick 300 still print. Lines span the whole paper up to A4's width (A4 4960 x 7015, Letter 4960 x 6600 at 600 dpi: on Letter, 5100-dot lines printed only the start of each object, up to the next 64-line block, as if the first line of every block, sent whole, were dropped; A4 printed right, 2026-12-14; Letter loses its rightmost 6 mm); a short page is padded white, a wider one cropped. Gray (RGB through `(77 R + 150 G + 29 B) / 256`) becomes toner through an 8 x 8 clustered-dot screen at 45 degrees (two dots per cell, 106 lpi, 65 levels): pure black and white stay solid. No tone curve yet: mid-tones may print dark (toner spreads), to be tuned on paper.
- No status from the printer (no IVEC); out of paper comes from the USB port status as for every printer. USB id 04f9:0033 (seen), else the MDL. 1200 dpi (HQ1200, `RAS1200MODE = TRUE` with 1200 x 1200 data) is in the encoder, not offered by the driver.
- Margins as brlaser's (8 pt, 16 pt at the top), but 5.93 mm on the right: lines stop at 4960 dots, so Letter loses its rightmost 5.93 mm (A4 0.3 mm).
- Differences from brlaser's framing that do not change the driver's output: the page settings are sent once per job (brlaser repeats them when they change between pages; ours never change within a job), and `ESC *b1030m` / `1030M FF` are always sent (brlaser skips them for a page with no lines; the driver always sends the full height).
- Each page is spooled whole (PSRAM, grown in 64 KB steps, 192 KB of PSRAM left free) and sent at its end: the engine starts once a page begins and does not wait for data. Seen 2026-12-14: a Letter page from iOS that came in at 20 KB/s printed with most of it missing (the bottom of the title and of a button, text lines cut), while an A4 job from Windows that arrived at once printed fine. Without the memory the rest of the page streams (logged in the job's stats). An aborted page still in the spool is dropped: the printer gets the job header and the PJL end of job only. A page that had to stream (no memory) cannot be taken back: its bytes already sent stay sent, then the end of job; what the printer makes of that is not established.
- The IPP job completes when its bytes are sent, not when the sheet is out: there is no back channel to wait on (the Canon waits for `EndJob`).
- The 16 KB block buffer is allocated from PSRAM (`HBP_MALLOC_BULK`); the halftone only runs over each line's inked span. The test page frame sits 1 mm inside the driver's margins and has no text (no font outside canon_bjl's test page).

## Printer protocol (HP Deskjet 2540, PCL3GUI)

Written from HPLIP's source; printed on paper (2026-12-14, a Deskjet 2540 behind a USB hub on a Super Mini, next to the Brother): AirPrint from iOS.

- Source: HPLIP 3.26.10 hpcups (`prnt/hpcups`: Pcl3Gui2.cpp, Encapsulator.cpp, PrinterCommands.h, Mode10.cpp, Job.cpp, HPCupsFilter.cpp; BSD-3-clause, "Copyright (c) 1996 - 2015, HP Co."). models.dat `[deskjet_2540_series]` (2540 to 2546R): USB 03f0:c211, tech class Pyramid/K10, `hpPrinterLanguage pcl3gui2`, io-mode raw on interface 1 (7/1/2), status type LEDM, scan type LEDM. The PPD's 1284 ID is a dummy (`MFG:HP;MDL:deskjet 2540 series;`); the real one is unknown: the board matches the USB id first. `hp_pcl3gui.c` (encoder: a port of Mode10::Process and the framing, HP's notice kept in the file) and `hp_deskjet.c` (driver). ErnieFilter (GPL, lossy, hpcups runs it only to compress better) is not used.
- No halftoning: 24-bit RGB rows, the printer converts and screens. Job: `ESC E`, UEL, `@PJL SET STRINGCODESET=UTF8`, `@PJL JOBNAME="AirPrint"`, `@PJL ENTER LANGUAGE=PCL3GUI` (hpcups adds comment, JOBATTR, TIMESTAMP and USERNAME lines; left out). Every page: `ESC &l7H` (auto tray) `ESC &l0M` (plain) `ESC &l26A` (A4; Letter 2) `ESC *o<q>M` (300 dpi Draft -2, 600 dpi Best 1), `ESC *o5W 0D 03 00 00 00` (media subtype 0), `ESC *g12W 06 07 00 01 <h> <v> 0A 01 20 01` (colour only, mode 10, 32 bits), `ESC &u<dpi>D ESC *t<dpi>R ESC *r<width>S ESC &l-2H ESC *r1A ESC *p<top>Y`. Rows `ESC *b<n>W` + mode 10 (`W0`: same as the seed row); white rows (all 0xFF) are counted and sent as `ESC *b<n>Y` before the next data row (the seed row goes back to white), and dropped at the end of a page; a white page sends one `ESC *b0W`. Page end `ESC *rC FF`; job end `ESC E` UEL (no PJL EOJ). Cancel in hpcups: 4096 bytes, zeros ending in UEL (`pcl3gui_job_cancel`: the driver's `job_abort`, for a job that ends early).
- Mode 10: commands against the seed row (the row sent before), blue's LSB ignored; literal / run, source of the first pixel new / west / north-east / cached colour, seed-copy and count fields with VLI extensions, 2-byte delta or 3-byte pixels: described in `hp_pcl3gui.h`. One deliberate difference: hpcups' last-pixel sentinel search can overflow 24 bits into a colour equal to its neighbour (e.g. a white last pixel on a white seed with pure blue before it) and its scans then read past the row; ours stop at the last pixel.
- The driver: 300 dpi (Draft) and 600 dpi (Best); the PPD's default Normal is 600 x 300 dpi, not offered (square dpi only), 1200 dpi is Photo paper only. Geometry from the PPD (HWMargins 9 41.04 9 4.32 pt, HPMechOffset 60): raster column 0 is 1/8 in from the left edge, rows are the ImageableArea's width (A4 4812 / 2406 px, Letter 4950 / 2475), the first row is 60/1000 in from the top (ESC *p0Y, the mech offset is the top margin), rows stop at the bottom margin (A4 6636 / 3318, Letter 6222 / 3111). hpcups would send ESC *p5Y (A4/Letter at 600 dpi) because CUPS rounds the top margin to 5 pt; unverified which is right on paper. Gray pages are sent as RGB. Buffers (2 rows + 1.5 rows of output, 51 KB at 600 dpi) from PSRAM (`PCL3GUI_MALLOC_BULK`).
- Sizes: the test page 39 KB at 600 dpi; a text-and-gradient A4 page 3.8 MB at 600 dpi, 0.6 MB at 300 dpi (gray). A photo page at 600 dpi can be tens of MB (raw RGB is 96 MB): over full-speed USB that is about a minute per page.
- No status: the printer reports LEDM XML over HTTP on interface 2 (ff/04/01, `/DevMgmt/ProductStatusDyn.xml`, `ConsumableConfigDyn.xml`), not read; out of paper comes from the USB port status. The scanner (LEDM over HTTP on interface 0, ff/cc/00) is not supported and not claimed. Each interface has an IPP-over-USB alternate (7/1/4): untested.
- Tests: `bjl_host selftest` (mode 10 round trip against a decoder written from the format on 6000 rows, every command kind covered; the job frame byte for byte; the driver's test page frame position; a gray page cut short; matching by USB id and MDL); `run_tests.sh` decodes the test page at 300 and 600 dpi. `tools/pcl3gui_decode.py job.prn --png out.png` decodes a stream (framing, header order, mode 10, skips), prints the settings and where the ink lands, renders the pages on their paper. `HPLIP=1` runs `tools/compare_hplip.py` (after `tools/hplip_ref/build_ref.sh`, which downloads HPLIP and builds hpcups' Job + Pcl3Gui2 + Mode10 with ErnieFilter off): same bytes from `bjl_host pcl3gui` as from hpcups for the same pages, our two extra PJL lines removed. Not run yet (needs the user's go-ahead).

## Grozziie TP732H label printer

A Grozziie 80 mm thermal label printer (die-cut A6 labels, 80 x 130 mm printed), added by a contributor who could only print from a Windows VM: its only driver is for Windows (delivered through a separate finder/installer program), none for macOS or iOS. Its Windows driver: SangYi/ANKUI `tp518w201.inf`, Unidrv with the `OEM640dots` render plugin; every GPD command is empty, the plugin builds the whole stream.

- USB `4c4a:c200`, composite: interface 0 mass storage (likely the driver CD), interface 1 printer class. No IEEE 1284 Device ID (Windows: "UnknownPrinter"). Whether it answers on a back channel is unknown.
- How the stream was found: a second Windows queue on the same driver with a Standard TCP/IP port to `nc -l -p 9100` on another machine, printed from PowerShell with `System.Drawing.Printing` (known shapes, then run-length edge cases and two pages), with the real queue's DEVMODE copied in. A local file port did not work (jobs stuck in "Error"), and Ghostscript's `mswinpr2` hung when run through the QEMU guest agent.
- Stream, per page (each page repeats everything): 50 zero bytes; `@SMS 02 d5 \r\n`, `@S~~E`, `@SGS 02 \r\n`, `@STPZ\n` + 14 bytes (`14`x6 `5a 64` `50`x6, likely the density for the driver's 6 speed modes) + `\r\n`, `@SPP 00`; then `@<`, u32 big-endian N, u16 little-endian row count; per row `#<` runs `#>`; `@>\r\n`. N = the bytes from after the row count to the end of `@>\r\n`, minus 92 (checked on 4 pages; the 92 is unexplained). The settings are the driver's defaults as sent; their meaning is not decoded.
- Rows: 640 dots (80 mm at 203 dpi). Runs: `0x80 | level, n` = n + 1 dots (2..256), a single dot is the level byte alone; longer runs are split into 256s. Levels: 0 white, 1 black, 2 black with white directly above it (true for every dot of the captures; probably more heat for a cold dot).
- The driver sends a page down to its last black row plus 24 white rows, not the label's full length; the printer finds the next label gap itself (seen on paper). Gray: the driver dithers (50 % is a checkerboard); ours uses an 8x8 ordered dither, which keeps 0 and 255 exact.
- On paper (2026-11-06, through CUPS): placement right (80 x 130 mm centred on the A6 label), the 10-step gray scale distinct, stops at the label gap. The printer prints while it receives: a page sent at 8 KB/s, slower than it prints the dense rows, came out garbled from that point, then fed two labels with dashes, and every later job came out as blank labels until the printer was switched off and on. So pages must arrive at full speed (the driver and the filter write a page in one go). Labels printed before that restart also lost small bits (tops of letters, pieces of thin lines), as the contributor had seen with the Windows driver; after the restart the same data printed clean with the driver's mixed levels, all level 1 and all level 2 (level 2 slightly darker). If labels lose details or come out blank, switch the printer off and on.
- Our driver keeps the page as a 1-bit bitmap (80 bytes per row, 83 KB for a label) and encodes it twice at `page_end`: once to count the bytes for N, once to send them. The encoded rows themselves are about 10 bytes each for text but up to 644 for dense dithering (670 KB for a gray label), more than the PSRAM left beside the shared buffer (about 570 KB). A cancelled page prints nothing.
- On the board: the printer stalls GET_DEVICE_ID and GET_PORT_STATUS (so no paper status; `usb_printer.c` stops asking after the first stall, which the USB host stack logs as an error each time). The driver flushes the USB buffers at the end of each page (`sync(ctx, NULL)`): otherwise a page's last partial 16 KB buffer would wait for the next page or the job's end, and the printer would garble the page. iOS renders at 203 dpi for `RS203` and the `om_label_80x130mm` medium.
- Without a board, verified on paper the same way: CUPS (queue with `tools/cups/tp732h.ppd`, `print-scaling-default=fit`) -> `socket://<host>:9100` -> the printer's host (`tools/cups/` udev rule and socket units) -> USB. Gotcha: gstoraster writes PWG raster only when `FINAL_CONTENT_TYPE` contains "pwg"; for a PPD queue it writes CUPS raster v3 (`3SaR`, little-endian, uncompressed), so the filter reads that format itself. `cupsfilter -m printer/foo` did not reach the PPD's filter (it chose PostScript): test with a real queue sending to `nc`.
- On a board (2026-11-06): prints from an iPhone and from `ipptool` verified on paper.

## Printer protocol (Rongta RP425, TSPL and ZPL labels)

Written from TSC's TSPL and Zebra's ZPL II as label printers of this kind speak them. On hardware (2026-12-30, an RP425 in ZPL mode behind a USB hub on a Super Mini): a label printed from the web UI in ZPL, and one from Windows (its IPP class driver sent PWG raster at 203 dpi). **TSPL has not been tried on the printer** (the same label sent as TSPL to the printer in ZPL mode printed nothing, as expected). Seen on the board: USB `0fe6:8800` "RONGTA" "RP425", interface 0 alt 0 class 07/01/02, bulk OUT 0x02, bulk IN 0x81, IEEE 1284 ID `MFG:;CMD:ZPL;MODEL:RP425(ZPL 203DPI);COMMENT:4Inch;CLS:PRINTER;ACTIVE COMMAND:ZPL;` (the user's unit is in ZPL mode; vendor driver listings also name "RP425(TSPL 203DPI)"). The USB ids are the same in both modes, so the drivers carry none: the language comes from the model string. Two drivers in `tspl_label.c`: `rongta-rp425` (TSPL; `usb_mdl_prefix`, any MDL starting with "RP425") and `rongta-rp425-zpl` (the exact ZPL model string, which wins over the prefix).

- ZPL: the whole label is kept (PSRAM, up to 3248 rows = 16 in) and sent at the page's end as `^XA^PW<w>^LL<h>^LH0,0`, then per 32-row band with ink `^FO0,<y>^GFA,<n>,<n>,<bytes per row>,<hex>^FS`, then `^XZ`; a 1 bit is black. Nothing is sent for a label cut short. Everything else below (sizes, bands, gray) is shared.

- 4 inch direct thermal, 203 dpi (8 dots/mm), head 832 dots (104 mm). `tspl_label.c` is the encoder and the driver.
- A label: `SIZE <w> mm,<h> mm`, `GAP 3 mm,0 mm`, `DIRECTION 0,0`, `REFERENCE 0,0`, `CLS`, then `BITMAP 0,<y>,<bytes per row>,<rows>,0,<data>` and `PRINT 1,1`, each ending in CR LF (the bitmap data too). In the data a 0 bit is a black dot, MSB first; padding bits are 1.
- The size is the page's own (its pixels at 203 dpi, in tenths of a mm; wider than the head: cropped on the right), so any label a client sends prints at its size. Papers offered: 4 x 6 in (default), 100 x 150 mm, 4 x 4, 4 x 3 and 4 x 2 in; margins 0 (labels print to the edge, and a client scaling a shipping label to fit margins would blur its bar code).
- The page goes out as it arrives in bands of 32 rows, each trimmed to its inked rows; white bands send nothing. The printer holds the image until `PRINT`, so a slow client is no problem, and a job that ends early sends `CLS` instead of `PRINT`: no half label (`job_end` does this; there is no `job_abort`).
- Only 203 dpi is offered (`URF ... RS203`): a 300 dpi page scaled down would not keep bar codes readable. Whether iOS accepts a printer whose only resolution is 203 dpi is untested; a page at another resolution is refused (document-format-error).
- Gray: `(77 R + 150 G + 29 B) / 256`, a contrast stretch (20 % and lighter white, 80 % and darker black), then an 8 x 8 ordered dither: text and bar edges stay solid, pictures are screened.
- Still to check on the printer: in TSPL the 3 mm gap (die-cut labels; the printer's own calibration may override it), `DIRECTION 0,0` (which end of the picture comes out first) and the bit polarity; printing from iOS (203 dpi is the only resolution offered). No status is read; density and speed are left at the printer's settings.
- Tests: `bjl_host selftest` (two labels read back dot for dot, a gap in the lines, a page wider than the head, blank bands skipped and bands trimmed, a label cut short, the gray stretch, the test label's frame, a failing link, matching by model prefix and by the ZPL model string), all of it for both languages; `run_tests.sh` decodes the test label in TSPL and ZPL (`tspl_decode.py` reads both) and compares the two pictures; `AIRPRINT=1` prints a 203 dpi URF of two label sizes through the host server (`PRINTER_DRIVER=rongta-rp425`, then `rongta-rp425-zpl`) and compares each stream dot for dot with `gen_label_urf.py`'s reference, and checks that a 300 dpi document is refused.


## Printer protocol (MF220 series)

`components/printers/canon_ufr2.c`, driver `canon-mf220`: Canon's mono lasers of the MF220 Series (MF221d), USB `04a9:27a8`, IEEE 1284 `MFG:Canon;MDL:MF220 Series;CMD:LIPSLX,CPCA;CLS:PRINTER;DES:Canon MF220 Series;CID:CA UFRII BW OIP;` (seen on the MF221d). Its back channel does not answer like the PIXMAs' (`bulk IN failed`, back channel disabled): no printer status. Written from what Canon's macOS driver (`/Library/Printers/Canon/CUPS_MF_Printer`, PPD `CNPZBMF220ZB`, "Standard" quality, simplex) sends; captured by pointing a CUPS queue with that PPD at `socket://127.0.0.1:19100` and `nc -l` on the port.

- CPCA packets: `CD CA 10 TT`, op (16 bit), `00 01`, payload length (16 bit), `FF FF`, 8 zero bytes, payload. The job ticket (op `0x6b`: document, user, host names), the settings (ops `0x12`-`0x18`: copies, paper `07ed..`, simplex `07df01`, 600 dpi `003a`), then the UFR data in op `0x1a` packets (`TT` = 2, payload `01` + at most 4075 bytes; an empty one after each band, and an empty one with `TT` = 0 ends the data), then the trailer (`0x19`, `0x15`/`0x12` with the page count, `0x12 07d6` with the length of the whole stream, `0x13`).
- UFR II LT (byte code, values before attributes): job `01 c1 ... c3 <paper: 00 A4, 64 Letter> c5 <duplex> ... f2 00`; page `03 e7 85 <w> <h> ... e6 80 02 e5 00` (page at 600 dpi: A4 4958 x 7016, Letter 5100 x 6600); bands; `13` ends a page, `12 11` the job.
- A band: `62 e3 85 <width, multiple of 32> <lines> e8 <y: a1 00 00 for 0, else a5 0000 y> e1 05 d7 <length: a0 i8 | a4 i16 | a8 i32> <length again: 9c u8 | 9d u16 | 9e u32> <data>`.
- The page is one JBIG image (T.82): 1200 x 600 dpi dots (two across per 600 dpi pixel), one layer, `LRLTWO | TPBON`, `L0` = 128, BIH in the first band's data. Bands of 256 lines = two stripes, `SDNORM` then `SDRST` (the page's last stripe always `SDRST`). Details that matter for byte equality: the two-line template is `x-3..x+2` above and `x-4..x-1` on the line, the typical prediction bit uses context `0x195`, a stripe after `SDRST` sees white above it and starts its typical prediction afresh (otherwise it continues from the lines above), trailing `0x00` of each stripe are dropped.
- Duplex (2026-11-27, captures with Duplex=DuplexNoTumble / DuplexTumble of `document-a4.pdf`, 4 and 3 pages): the job header's `c5` byte is 1 (0: simplex), the settings `07df04` (simplex `07df01`) and `07e0` binding 04 long edge / 03 short edge (also 04 in simplex); the page data is the same, except that for the long edge Canon's driver turns the back (even) pages by 180 degrees before screening them. A page cannot be turned on the board (a 600 dpi A4 page is 35 MB of gray), so the driver says `duplex` and the server announces `sides-supported` one-sided/two-sided-long-edge/two-sided-short-edge, `pwg-raster-document-sheet-back` `rotated`, URF `DM3` and the `Duplex=T` TXT key: the client turns long-edge backs itself. Checked: our streams for those captures are byte for byte Canon's (`recode`), and macOS (a driverless "everywhere" queue on `host/airprint_host`) sends back pages turned for the long edge (correlation 0.994 with Canon's back page) and unturned for the short edge (0.988). On the MF221d (2026-11-27): two-sided long edge (4 pages) and short edge printed right.
- Its scanner: see Scanner protocol (MF220 series).
- Gray becomes dots with an 8 x 4 clustered-dot screen (a 4 x 4 cell at 600 dpi). 300 dpi jobs (macOS queues made before the driver existed ask for them) are scaled up: 4 x 2 dots per pixel. No test page (button) for this printer yet; no back channel handling.
- `host/ufr2_host`: `selftest` (round trips through its own T.82 decoder, bands over 64 KB, a gray ramp), `decode in.prn out` (pages as PBM), `recode canon.prn` (decodes a Canon capture, encodes its pages with our driver, compares). On 2026-11-27, captures of `onepage-a4.pdf`, `onepage-letter.pdf`, `document-a4.pdf` (4 pages), a photo and a page of random noise: UFR data byte for byte identical to Canon's, settings packets identical; the decoder agrees with jbigkit's `jbgtopbm` on all of them.

## Scanner protocol (MG2500 series)

Verified on the real scanner (2026-10-03): the first scan worked unchanged.

- Source: SANE's pixma backend, `backend/pixma/pixma_mp150.c` (sane-backends master). The MG2500 (`MG2500_PID 0x176d`) is a "generation 5" flatbed there: CIS sensor, `DEVICE("Canon PIXMA MG2500 Series", ..., 0, 600, 0, 0, 638, 877, PIXMA_CAP_CIS)`: 75-600 dpi (75 x 2^n), 638 x 877 units of 1/75 in (8.5 x 11.69 in), no ADF. SANE uses interface 0.
- The other all-in-ones with a driver (MG2400, MG2900, MG3000, E470, E460, E3100, TS3100, MP230: generation 5; MP250, MP270, MP280, MP490, MP493, MP495, MX340, MX350, MX360, MX410, MX420: generation 4) take the same path in SANE for a flatbed scan up to 600 dpi: the pixel reordering of generation 4 only applies above 600 dpi, and the rest that differs is the ADF. Some of them go to 1200 dpi; we stop at 600. Untested.
- Command: u16be code, 10 zeros, u32be payload length (+ expected reply data length) at offset 12, payload whose last byte makes its sum 0 (mod 256). Reply: u16be status (`0x0606` ok, `0x1414` busy (byte 3 = 0x21), `0x1515` failed / canceled), 6 zeros, data whose last byte makes its sum 0. A failed command may answer with the bare 8-byte header. XML commands (IVEC, servicetype `scan`) go raw on the same endpoints; the reply contains `<ivec:response>OK</ivec:response>`.
- Commands: `0xdb20` start session, `0xee20` gamma, `0xd820` scan parameters, `0xd920` start scan, `0xda20` status (8 bytes), `0xd420` read image, `0xef20` abort session, `0xff20` error info (16 bytes).
- Scan sequence:
  1. XML `StartJob` (jobID 00000001, bidi 1) and `VendorCmd/ModeShift` (ijmode 1).
  2. Start session; while busy retry every second up to 10 times; if still busy or timing out, drain bulk IN, abort session, wait 500 ms, retry once.
  3. Gamma table three times: payload 2056 bytes, `[0] = 0x10`, u16be `0x0804` at 2, then 1024 x u16le of `65535 * (i/1023)^(1/2.2)`.
  4. Parameters, 0x38 bytes: `[0]=1` (flatbed), `[1]=1`, `[2]=1`, `[5]` calibrate, u16be dpi `| 0x8000` at 8 and 0xa (x = y), u32be x - xs at 0xc (xs = x mod 32), y at 0x10, raw width `ALIGN(w + xs, 32)` at 0x14, height at 0x18, `[0x1c]=0x08` colour, `[0x1d]=24` bpp, `[0x1f]=1`, `[0x20]=0xff`, `[0x21]=0x81` (0x83 + `[3]=1` would be the scanner's own JPEG, which SANE only uses for ADF models), `[0x23]=2`, `[0x24]=1`, `[0x30]=1`.
  5. Start scan; poll status every second until byte 0 bit 0 or 1 (calibrated), at most 120 s; wait 1 s (SANE; Canon's driver 1.5 s).
  6. Read image: command `0xd420` with u32be `512 KB + 8` at 12 (`32 + 8` once flags had 0x20). Reply: 8-byte header, flags at 8 (0x08 end of scan, 0x10 no more paper, 0x20 no more data), u32be length at 12, then raw data. Repeat until `flags & 0x28 == 0x28`. Length 0 = not ready: sleep 10 ms. A failed block: read error info, stop.
  7. Always: abort session, then XML `EndJob`. Otherwise the scanner reports `PCScanning` and may need a power cycle. (SANE skips `EndJob` when `ModeShift` fails; we send it whenever `StartJob` succeeded.)
- Image data: 8-bit RGB lines of the raw width (padded to 32 pixels), not aligned to blocks; we assemble lines and crop `xs` on the left. No pixel reordering at 600 dpi on generation 5.
- Transfers: we read blocks in 8 KB pieces (`PIXMA_READ_CHUNK`), so nothing block-sized is held. Timeouts as SANE: 1 s per transfer, 8 tries for a reply. Zero-length packets after replies that are a multiple of 64 bytes are skipped (whether the MG2500 sends them is unknown; harmless either way). IN transfers are rounded up to the max packet size (an ESP-IDF requirement); a read never asks for more than the reply has left except at its end.
- Calibration on every scan (`scanimage` reopens the device each run, so SANE's "once" default means every scan).
- Measured: 150 dpi A4 takes 15.2 s, about 6 s of it warm-up and calibration; 394 KB of JPEG for a printed A4 document; 2 s of encoding.
- The interrupt endpoint `0x89` (button events in SANE) is not read.

## Scanner protocol (MF220 series)

`components/scanner/iclass_scan.c`, used when the driver says `PRINTER_SCANNER_ICLASS` (`printer_driver_t.scanner` is the protocol: none, PIXMA or imageCLASS; `scan_config_t.protocol` asks the platform for it on every scan, so web, button and eSCL scans all follow the attached printer).

- Source: SANE's pixma backend, `backend/pixma/pixma_imageclass.c` (sane-backends master): `MF220_PID 0x27a8`, "Canon i-SENSYS MF220 Series", 600 dpi, 637 x 1050 units of 1/75 in (877 on the flatbed), "untested" there; PID >= 0x2707 makes it "generation 2". The MF221d has no ADF; we scan the glass only.
- Command: u16be code, 5 zeros, u16be data length (out + expected in) at 7, a zero, then the payload whose last byte makes its sum 0. Reply: u16be status (`0x0606` ok, `0x1414` busy, `0x1515` failed), then the data whose last byte makes its sum 0; a bare `0x0606` where data was expected means the command was cut short.
- Commands: `0xf320` status (12 bytes), `0xdb20` start session, `0xdd20` select source (10 bytes, `[0]=1` flatbed), `0xde20` scan parameters (0x2e bytes: dpi `| 0x1000` at 4 and 6, u32be x, y, raw width (`ALIGN(w, 32)`), height at 8/0xc/0x10/0x14, `[0x18]=0x08` colour, `[0x19]=24`, `[0x1f]=0x7f`, `[0x20]=0xff`, `[0x23]=0x81`), `0xd460` read image, `0xef20` abort session, `0xff20` error info (16 bytes).
- Sequence: status (2 s, then once more), start session, select source, parameters, a first image request (flags 0, header only), image requests (11 bytes: `d4 60`, flags 4 at 8, `0x06` at 10) until the info byte has 0x28 (0x38: and the ADF is empty). A block reply is at most 512 bytes: status, info at 2, u32be block length at 4, then the block's first 504 bytes; the rest follows as raw bulk data. Length 0: not ready yet (we wait 100 ms; SANE waits on the interrupt endpoint). Then abort session, status twice, and abort again when the status shows no ADF paper (always, here).
- Image data: RGB interleaved lines of the raw width; we crop to the requested width. Requests wider than the glass (Letter at 600 dpi: 5100 > 5096 px) get white columns.
- Host: `host/fake_iclass.c` emulates the device side (independently of `iclass_scan.c`, from the same description) and checks every command; `scan_host iclass [format|retry|sequence|lines|abort|pad]` (also failed and cut-short replies, a first status without reply, failures inside the session); `tools/test_scan_drivers.sh` scans through `host/airprint_host` per driver: for `canon-mf220` a stream (A4 150 dpi, card 600 dpi), a kept Letter 300 dpi scan, the button and an eSCL region, all through the imageCLASS emulator; PIXMA for `canon-mg2500`, no scanner for `canon-p200`.
- On the MF221d (2026-11-27): an A4 150 dpi stream scan, 1754 lines, 11.2 s (1.8 s of JPEG encoding), no protocol warnings; a colour page scanned from the web UI, checked by the user ("scan ok": colours, placement, no stripes).
- The web UI's scanner page says "No scanner: is the printer on and connected?" only when no printer is attached; with a printer whose scanner the firmware does not drive (P200, iP2700, iP2800) it says so (`web/src/lib/scanner.ts`).

## JPEG encoder (`jpeg_enc.c`)

- Baseline, YCbCr 4:2:0, standard Annex K tables, libjpeg's quality scaling, JFIF with the dpi. Lines are converted as they arrive: Y into a 16-row strip, Cb/Cr averaged over 2x2 into 8-row strips; each full strip is one row of 16x16 MCUs and is encoded at once. Memory: 1.5 bytes per pixel of width x 16 rows plus small tables.
- Integer only (libjpeg's `jpeg_fdct_islow`, fixed-point colour conversion, 2^18 reciprocals for quantisation), so the output is byte-identical on the host, in QEMU and on the board. Coefficients clamped to the baseline range.
- `jpeg_enc_finish` pads missing lines with white: the header carries the height, so a stream always ends as a complete image.
- Quality on the test page: PSNR 40-47 dB (limited by 4:2:0 on sharp colour edges); about 2 s of CPU for a 150 dpi A4 page on the board.

## Scanning (`scan_service.c`)

- Pipeline: scanner lines -> crop -> `jpeg_enc` (quality 85) -> shared buffer -> HTTP. Colour only (a design decision: no grayscale).
- Every scan has an id, `<boot>-<n>` (`boot` from `esp_random()`), and a source: `web` (kept, from the web UI), `stream`, `button`, `escl`.
- One scan thread at a time (8 KB stack, about 3 KB used). The connection that streams is the ring's consumer; the thread waits for it before giving the buffer back. Statuses: idle, scanning, done, failed, canceled.
- Shared buffer (`shared_buf.c`): all PSRAM but 512 KB, allocated at boot (7.5 MB on the board). Users take turns (scan, dev print capture); whoever wrote it last owns the content until the next user takes it; readers block writers.
- Stream mode (`GET /scan/stream.jpg?dpi=150|300|600&paper=a4|letter`): the buffer is a ring between the scan thread and the connection. Usually the whole JPEG fits. A client that falls behind pauses the scan (the scanner waits); one that stops reading for 60 s cancels it (and the connection's 30 s send timeout ends it); one that disconnects cancels it at once. A stream always ends with a complete JPEG (missing lines white), unless nobody reads it any more.
- Last ("kept") mode (`POST /scan/last?dpi=75|150|300|600&paper=...`, 150 dpi by default; answers `{"ok":true,"id":...}`): kept whole for `GET /scan/last.jpg` until the buffer's next user. A JPEG that does not fit fails the scan (300 dpi A4 documents are a few hundred KB to a few MB, so the web UI keeps scans up to 300 dpi and streams 600 dpi).
- A kept scan can be read while it is scanned: `GET /scan/last.jpg?id=<id>&from=<offset>` returns what was encoded so far from the offset (possibly nothing), with `X-Scan-State: scanning|done|...`; the bytes before `wpos` never change in this mode. The thread keeps the buffer until such readers are done (`S.readers`). `id` not kept -> 404. This is how every browser shows a scan someone else (or the button) started.
- The button (`scan_service_start_button`, from `main.c`): a kept A4 scan at 150 dpi (the user's choice; the web UI also defaults to A4 150 dpi).
- `GET /scan/status` (JSON: scanner, state, mode, id, source, dpi, paper, width, height, lines, bytes, elapsed, recent, error, last, last_id, last_paper, last_dpi, button) is also the `scan` member of the `/events` snapshot. `recent` = ended less than 10 minutes ago (a flag, not an age, so the snapshot does not change every second). `POST /scan/cancel` stops at the next block. A second scan gets 409; a scan while printing gets 503, and print jobs get `server-error-busy` while scanning. Holding BOOT 2 s also cancels a scan. `GET /scan` redirects to `/#/scanner` (the old page is gone).
- Areas: the service scans any `{dpi, x, y, w, h}` (pixels at that dpi); presets in 1/600 in: A4 4961x7016, Letter 5100x6600, and `card` 2400x1700 (4 x 2.83 in from the corner of the glass, room for an 85.6 x 54 mm card: a 300 dpi card scan is about 3 MB of raw RGB instead of 26 MB).

## eSCL / AirScan

- Same server (ports 80 and 631) under `/eSCL`; mDNS `_uscan._tcp` on port 80 with `txtvers=1 vers=2.0 rs=eSCL ty=... note= pdl=image/jpeg cs=color is=platen duplex=F UUID=<printer UUID> adminurl representation=/icon.png`. The IPP record says `Scan=T`. The instance name is `PRINTER_NAME`.
- `GET /eSCL/ScannerCapabilities`: version 2.0, make and model, UUID, admin and icon URIs, platen 16..2552 x 16..3508 (1/300 in), one setting profile (RGB24, RGB, discrete 75/150/300/600, `image/jpeg` as DocumentFormat and DocumentFormatExt), intents Document, TextAndGraphic, Photo, Preview, MaxOptical 600.
- `GET /eSCL/ScannerStatus`: `Idle`, `Processing` (a scan runs) or `Stopped` (no scanner), plus the last 4 jobs (state Pending, Processing, Completed, Canceled, Aborted; reason JobQueued, JobScanning, JobCompletedSuccessfully, JobCanceledByUser, AbortedBySystem).
- `POST /eSCL/ScanJobs` (scan settings XML, read with `airprint_http_read_body`): InputSource other than Platen -> 409; region units other than ThreeHundredthsOfInches -> 409; the resolution becomes the lowest native one at least the requested one; the region is converted to pixels and clipped; ColorMode and format are ignored (always RGB24 JPEG). Answers 201 with `Location: /eSCL/ScanJobs/<id>` (a path, as AirSane). 503 when no scanner or a scan runs.
- `GET .../NextDocument`: starts the scan and streams the JPEG chunked while it is scanned (as AirSane does; macOS accepts it). The next request for the job is 404 (one page per platen job). 503 if the device is busy.
- `GET .../ScanImageInfo` (actual width, height, bytes per line); `DELETE /eSCL/ScanJobs/<id>` cancels (queued: canceled at once; running: the scan stops and the stream ends).
- macOS seen on the real Mac (macOS 26.3, AirScanScanner 63.2): capabilities and icon once, `ScannerStatus` every 3 s while a session is open, then `POST ScanJobs` (`TextAndGraphic`, A4 region 2480 x 3508 with `pwg:MustHonor="true"`, `image/jpeg`, Platen, RGB24, the chosen dpi), `NextDocument`, and a `DELETE` of the finished job. Canceling in Image Capture sends `DELETE` mid-stream. Verified end to end: on the host server through Image Capture, and on the board (150 dpi A4 in 15 s).
- References: AirSane (https://github.com/SimulPiscator/AirSane, works with macOS; its NextDocument is chunked, Location a path, macOS needs power-of-two icon sizes and may need IPv6), sane-airscan.
- Debugging macOS: the driver is `/System/Library/Image Capture/Devices/AirScanScanner.app`; its log messages are `<private>`. The most useful tool was a logging proxy between macOS and the server (see the session history: a 30-line Python TCP proxy on another port, announced with `dns-sd -R`). A scripted ImageCaptureCore client (`ICDeviceBrowser`, `requestScan`) found the scanner and read the capabilities but never got the driver to `POST` (it polled status forever) and crashed in `requestSelect`: test with Image Capture itself. In zsh, `log` is a builtin (use `/usr/bin/log stream --process AirScanScanner`).

## Web UI (`web/`)

- Svelte 5 (runes) + TypeScript, built by Vite into `web/dist`, packed into the firmware by `tools/gen_web.py` (each file gzipped, about 590 KB in all; the firmware is 1.67 MB of the 4 MB slot) and served by `components/webui` with `Content-Encoding: gzip`, an ETag (304 on `If-None-Match`) and `immutable` caching for the hashed `/assets/` files. The app (51 KB gzipped) loads pdf.js (156 KB + the worker, 1.3 MB raw, legacy build for older Safari) only when a PDF is opened. It works with no internet access. Without Node.js and without `web/dist`, the table is empty and the server shows its plain status page at `/`.
- Layout: a left navigation (Printer, Scanner, Files, Process) with live status lines; under 760 px wide the navigation is the first screen and a section opens full screen with a back arrow (hash routes `#/printer` etc., so the phone's back works). Light and dark themes.
- Live state: `EventSource('/events')`. The server keeps one JSON snapshot (`{"printers":[...], "scan":...}`, built every second by `events.c` from `airprint_printers_json` and `scan_service_status_json`) and sends it when it differs from the last one; a keep-alive comment every 15 s. The listener's socket is handed over (`airprint_http_detach`) to one hub thread, so it uses neither a connection slot nor a thread; at most 4 listeners (the oldest is dropped), a listener whose send buffer is full is dropped, and EventSource reconnects (`retry: 2000`). Server-Sent Events rather than WebSockets: the data only flows to the browser (commands are plain requests), and it reuses the HTTP server (no SHA-1 handshake, no framing). The printer status inside costs a USB control transfer, so it is cached for 2 s.
- Files: IndexedDB (`printer-web`, stores `files` and `kv`) in each browser, nothing on the device. Each file keeps its blob, a JPEG thumbnail, its pages (PDF), pixel size and dpi (JFIF / PNG pHYs, below 75 means unknown). The tab groups files by day (local date of `created`, newest first: Today, Yesterday, "Mon, 28 Sep"); Select mode numbers files in the order they are picked (a day's check picks the whole day) for Delete or Save as PDF: every page of the picked files, in that order, through the Process export at their own size ("as cropped", 200 dpi; PDF pages are rasterized).
- Scans reach Files: every open page follows a kept scan as it grows (polling `last.jpg?from=` every 1.2 s), shows it, and saves it as `scan-<id>` with `add()`, which fails for a second tab of the same browser (`ConstraintError`); saved ids are remembered in `kv.importedScans`, so a deleted scan does not come back. A page opened later saves a kept scan only if it is `recent`. 600 dpi scans are streamed to the asking page.
- Printing: the browser renders the pages and sends URF over IPP to the picked printer's path (port 80; the choice is kept by path, which follows the model, in localStorage `printer.v2`; with one printer present the UI looks as before; paper, dpi, colour and printable area follow the printer's entry in `printers`; a black-only printer gets sgray), so the device only sees what AirPrint clients send. A page is drawn in bands of about 2.5 Mpx (phones cap a canvas near 16 Mpx; A4 at 600 dpi is 35 Mpx): pdf.js renders each band with a translation, images are drawn with `drawImage`; bands outside the content are white without drawing. `urf.ts` compresses the lines (line repeats, runs, literals, "rest is white"); pages are kept as Blobs, copies reuse them. The request goes through `XMLHttpRequest` for upload progress (streamed request bodies need HTTP/2 in browsers), whose pace is the printer's since the server prints while it receives; the response comes when the job is done. Sizes seen: the 2 first pages of `document-a4.pdf` at 300 dpi 7.1 MB, a 512 x 768 photo on A4 at 600 dpi 10 MB. Options: copies, page ranges, A4/Letter, fit (inside the printable area) / fill / actual size (a scan of a full page lands where the original was: a copy), orientation (auto turns landscape content a quarter counter-clockwise), colour or gray (sgray), 600 or 300 dpi. Scans default to actual size, everything else to fit.
- Process: a workspace (`kv.workspace`) of items: a page (file, page, rotation, crop normalized in the rotated page) or an ID card (front and back crops, landscape or portrait). The crop editor locks the card's shape and has an auto-detect (`autocrop.ts`: the box of pixels that differ from the border's median, ignoring specks). ID card: "Scan front/back" makes a `card` scan and crops around the card; both go on one A4/Letter sheet at 85.6 x 54 mm, in the upper and lower halves. Export: each sheet is rendered at 150/200/300 dpi, JPEG-encoded and written by `pdfwriter.ts` (pages of DCTDecode images); page size A4, Letter (landscape pages get landscape sheets; real size when known and it fits, else as large as fits) or "as cropped".
- http:// on the LAN is not a secure context: no `crypto.randomUUID`, Web Locks, service workers or clipboard writes. IndexedDB, Blob URLs, workers and EventSource work.

- Printer page: "Print test page" draws a page in the browser (`web/src/lib/testpage.ts`: the 5 mm frame, names, text sizes, gray ramps, fine lines, checkerboards) and prints it like any document (A4, 600 dpi, gray), so every driver gets one, also those without a `test_page` (canon-mf220). Checked on the host: the MF220 job decoded by `ufr2_host decode` shows the whole page.

## AirPrint / IPP and the HTTP server

- One server (`airprint.c`), two listening ports: 631 for IPP (and the pages), 80 for browsers (`web_port`; the mDNS `adminurl` points there). Port 80 also accepts IPP.
- Routing: POST to `/` or `/ipp*` is IPP; other POST and DELETE requests go to the `http_handler` hook (which may read the body with `airprint_http_read_body`; the rest is drained after it), GET/HEAD go to the hook first and then to the built-in pages (`/`, `/icon.png`). Response helpers: `airprint_http_send(_ex)` (extra headers such as `Location`), chunked `airprint_http_stream_begin/write/end` (30 s send timeout; plain close-delimited for HTTP/1.0), `airprint_http_host`, `airprint_http_if_none_match`, `airprint_http_detach` (the socket is the caller's from then on; the connection slot is freed). The platforms chain the hooks: `scan_service_http || events_http || webui_http`.
- mDNS: `_ipp._tcp` on port 631 with the `_universal` subtype (needed by iOS) and `_print` (IPP Everywhere). Instance names are cut to one DNS label (63 bytes, on a UTF-8 boundary, with room for the ` 2` / ` (n)` suffixes); a service or subtype that could not be added is retried at the next refresh (`airprint_esp_driver_changed`). The TXT record follows Bonjour Printing, with `URF=V1.4,CP1,W8,SRGB24,RS300-600,MT1,PQ3-4-5`, `air=none`, `Scan=T`. Plus `_uscan._tcp` (eSCL). `CONFIG_MDNS_MAX_SERVICES=4`.
- Operations: Print-Job, Validate-Job, Create-Job, Send-Document, Cancel-Job, Cancel-My-Jobs, Close-Job, Get-Job-Attributes, Get-Jobs, Get-Printer-Attributes, Identify-Printer (flashes the LED blue).
- Formats: `image/urf` and `image/pwg-raster` (8-bit sRGB or sgray, 300/600 dpi, sniffed for `application/octet-stream`). The page's dpi picks the printer mode, and its height picks the paper (under 11.35 in means Letter).
- A job that ends early (client gone, cancel, bad data) is finished by the driver's `job_end` (the Canon pads and ejects the sheet), or by `job_abort` when the driver has one: the Brother then drops the spooled partial page and sends only the PJL end of job, and the HP sends hpcups' cancel (zeros, UEL), so neither prints a page with a band on it (seen on the HL-2140 before: a sheet with only a band at the top); a Brother page that was streaming for lack of memory has already sent its start. Logged as "ended early".
- The job table is a ring shared by the printers; a new job never takes the entry of another printer's job in progress (all taken: busy). A request for a path no printer has gets HTTP 404 (only `/`, `/ipp`, `/ipp/` mean printer 0), so a stale queue never prints on another printer of another model. The exception: two printers of the same model, the first unplugged: the second takes the unsuffixed path (`/ipp/<id>`) and a queue saved for the first prints on it.
- Pipeline: socket -> raster decoder (one line at a time) -> the printer's driver (`page_begin` / `page_line` / `page_end`) -> `job_write` hook. The Canon: `bjl_render` (crop to the printable area, sRGB -> CMYK with full black generation `C = (c-k)/(1-k)`, dot gain curve, ordered dither) -> `canon_bjl`. The Brother: gray -> clustered-dot halftone -> `brother_hbp` (pages spooled). The HP: RGB rows -> `hp_pcl3gui` (the printer screens). One job at a time per printer; a second one gets `server-error-busy`.
- iOS flow seen on hardware: Validate-Job, Create-Job, then Send-Document with URF at 600 dpi colour. No IPPS was needed.
- HTTP: keep-alive, chunked bodies, `Expect: 100-continue`. Unread document data is always drained before replying: closing early resets the connection, the client loses the response, and libcups retries the whole job.
- iOS keeps several keep-alive connections open while it watches a job, so the limit is 12 connections (8 were not enough with two printers) with a 15 s idle timeout. Their 12 KB stacks are in PSRAM when there is some (`conn_stacks_in_psram`, `esp_pthread_set_cfg` in each listener thread; they never write to flash); in internal RAM, two printers and iOS's connections left the supermini with 4 KB, thread creation failed and the board hung (interrupt watchdog), seen 2026-12-13. Refusals are logged.
- Status mapping: `MarkerSupplyAttention` becomes `marker-supply-low-warning`. The `CIR` field gives ink levels (`UK` means unknown). The port status "paper empty" bit becomes `media-empty-error` (not checked while scanning). The names used for jam and cover open are guesses (never seen on hardware). While scanning, the printer state is "processing" with the message "Scanning".
- Conformance (ipptool): IPP 1.1 and 2.0 pass everything, and IPP Everywhere passes all but `image/jpeg`. Results are the same on the host, in QEMU and on the board.

## Debug mode (`MODE=debug`)

For a board left at the printer without a USB cable: normal printing and scanning, plus (`src/debug.c`, driven by `tools/remote.py`):

- HTTP server (`esp_http_server`, port 8080, 3 sockets, 12 URI handlers; the default of 8 is too few): `GET /` (help), `/info`, `/log`, `POST /ota`, `/reboot`, `GET /coredump`, `POST /coredump/erase`, `GET /symbols`, `POST /loglevel?tag=&level=`, `POST /panic`. Live log on TCP 2323 (one client at a time; `nc <host> 2323`).
- Log: `esp_log_set_vprintf` copies every line (cut at 255 chars) into a 64 KB PSRAM ring (started first thing in `app_main`). The last 3 KB also go to RTC memory (`RTC_NOINIT_ATTR`, survives panics, watchdogs and software resets, not power loss) and open the next boot's log as "end of the previous boot's log", followed by the reset reason. A PSRAM noinit segment is not possible: it conflicts with `SPIRAM_IGNORE_NOTFOUND`, which QEMU needs.
- Crashes: ELF core dump to the `coredump` partition (128 KB at 0x820000, 0x3e0000 on the supermini (`partitions_4mb.csv`); `COREDUMP_CAPTURE_DRAM` does not fit: it adds the whole internal heap, and the write fails with "Not enough space". Variables worth having are `COREDUMP_DRAM_ATTR` instead: the scan service's state `S`); the next boot logs the crashed task, PC and backtrace, each frame named from the symbol table of the build that crashed (either slot). `remote.py crash` downloads the dump; with the build's ELF (`--elf`, else `.pio/elf/<sha>.elf`, else a build here with the same SHA) it decodes it with `esp_coredump` (PlatformIO's Python) and `xtensa-esp32s3-elf-gdb` (found in `~/.espressif/tools`), saves the core as `<dump>.core.elf` and prints the scan state `S` with gdb; without it (or with `--symbols`) it reads the dump itself (exception cause, EXCVADDR, every task's backtrace, unwound through the windowed ABI's base save areas as `esp_backtrace` does) and names the frames with the board's `/symbols?sha=<dump's build>`. `--file dump.bin --table firmware.bin` works offline. `remote.py panic` crashes on purpose (null write in a timer callback).
- Symbol table (`tools/gen_symbols.py`, `src/symtab.c`): after every build, the function names (IRAM, flash, RTC, and the ROM's from the linker scripts; C++ demangled without parameters) are appended to `firmware.bin` after the ESP image (header, segments, checksum padding, SHA-256), so the image is unchanged and the bootloader and `esp_ota_end` ignore the table; USB flashing and OTA both carry it, each slot keeps its own build's. About 6700 functions, 181 KB (sorted u32 addresses, u16 sizes, names), CRC-32 and the ELF SHA-256 in its header; the firmware takes it only if that SHA is its slot's. Names only: no line numbers, inlined functions show as their caller. `GET /symbols[?sha=]` serves it. `gen_symbols.py check` (in `run_tests.sh`) looks up every function of the ELF in the table.
- Cache errors (EXCCAUSE 64 + 7): an illegal access to flash or PSRAM (an unmapped address: MMU entry fault, or a write to flash). ESP-IDF routes that interrupt to both cores, so the crashed task may be a bystander that happened to run on the core that took it: look at what the other running task was doing.
- OTA: `POST /ota` with `firmware.bin` (the image is checked: ESP32-S3, project name, then `esp_ota_end` validation), refused while printing or scanning (409), written to the other slot, then a restart 1 s after the reply. Rollback (`CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE`): a new image stays "pending" until `debug_ota_confirm` sees WiFi and the debug server up for 20 s (run in every mode, so an image that switches mode is confirmed too); any reset before that, or 180 s without, brings back the previous image. The rollback bootloader marks the image it first boots (USB-flashed) valid.
- `/info`: version, `elf_sha256` (first 8 bytes of the image's ELF SHA-256, formatted from `app_elf_sha256`; `esp_app_get_elf_sha256` is limited to 9 chars by `CONFIG_APP_RETRIEVE_LEN_ELF_SHA`), mode, partition, OTA state, next slot, uptime, `boot_id` (random per boot), reset reason, internal and PSRAM heap, RSSI, core dump, task list with stack high-water marks.
- `remote.py upload`: reads the ELF SHA from the image (offset 32 + 144), uploads, waits for a new `boot_id` (uptime comparisons failed in QEMU), then for `ota_state valid`; reports a rollback if the old build comes back. Without an image it takes the one env built; with several (`esp32s3`, `supermini`: different flash and PSRAM, which the board's checks cannot tell apart) it refuses unless `REMOTE_ENV=<env>`. `REMOTE_HTTP_PORT` / `REMOTE_LOG_PORT` redirect it (QEMU tests). An OTA of the 1 MB image takes about 11 s; the whole `pio run -t ota` with the confirmation about 45 s.
- No authentication: anyone on the network can update the firmware. An image built with another MODE has no OTA: the next update needs USB.
- The bootloader and the partition table only change with a USB flash.

## Status screen (`oled.c`, `components/oled`)

- Optional 128x64 I2C OLED: SCL GPIO41, SDA GPIO42 (Kconfig `OLED_*`; GPIO 39-42 are the pad JTAG pins, unused while JTAG goes over USB), 400 kHz, internal pull-ups on top of the module's. SSD1306 by default, `CONFIG_OLED_SH1106` for 1.3" modules (column offset 2), `OLED_FLIP` for a module mounted upside down. Address 0x3C, else 0x3D.
- A task (4 KB stack, priority 2) gathers the state every 250 ms (`airprint_get_activity`: the cached printer status and the running or last job with the page's progress; `scan_service_get_info`; WiFi IP and RSSI), draws it with `oled_ui_render` and sends only the 128-byte pages that changed (page addressing on both controllers).
- Two printers, one screen: it shows the printer with a running job or one that ended less than 60 s ago, else the first slot a driver takes, else the first attached.
- Priority on screen: a scan, a print job, the local test page, a result (printed / scanned / canceled / failed) for 60 s, no printer, UNKNOWN with the USB maker and product when no driver matched the attached printer (`print_job_unknown_printer(slot)`; it is not printed to), a printer problem (paper, jam, cover, ink) as the headline, else READY with the message and ink bars.
- The bus is probed at boot (0x3C then 0x3D, 3 tries 50 ms apart). No display: logged, the I2C bus deleted (GPIO41/42 released) and no task started, so a screen plugged in later needs a reboot. A display found at boot that stops answering (a failed transfer) is probed again every 5 s.
- Sleep (burn-in): off after `OLED_SLEEP_MIN` (10) minutes with the same picture (the WiFi bars don't count); any change or a button press turns it on. `oled_wake()` (at press-down) returns true when the screen was asleep: that press is swallowed (no scan, double press or cancel), so a press on a dark screen never starts anything. Without a display it returns false and the buttons work as usual.

## Buttons (`main.c`)

- All active low with the internal pull-up, polled every 10 ms, 30 ms debounce. BOOT (GPIO0) and `PRINT_BUTTON2_GPIO` (GPIO4) are ORed into one button: press = kept A4 150 dpi scan, double press (400 ms) = test page, hold 2 s = cancel the running print or scan.
- `USER_BUTTON_GPIO` (GPIO5): debounced, wakes the screen, then calls `on_user_button()`, which only logs. Deliberately unassigned, for forks to give it a feature. -1 disables either extra button.
- GPIO4/5: no strapping, PSRAM, flash or other use (the parked SD card plan uses 9-14).
- On the board the display answers at 0x3C; the picture is not yet confirmed by eye.

## Dev mode (`MODE=dev`)

`airprint_esp.c` swaps the printer hooks for a fake printer: always ready, jobs converted and checksummed, the printer data kept in the shared buffer (if it fits) and served at `http://<host>/dev/last-job.prn` (decode with `tools/bjl_decode.py --png`). Scans come from `fake_scanner` at about USB speed (800 KB/s). The USB host still runs.

## Performance and memory (ESP32-S3 @ 240 MHz)

- Printing an A4 page: 300 dpi about 2.2 s, 600 dpi about 8 s (text) or 9 s (photo). The MG2500 needs 7.5 s or more per page. Each job logs its time split (network / output / render / decode) and the CPU cycles per render stage.
- What mattered for printing, in order:
  1. Pass white lines as `NULL` from the decoder and fill runs in bulk.
  2. A tight white-skipping loop, with the CMYK conversion `noinline`. At `-O2` GCC hoisted the conversion above the white test and spilled registers, costing about 50 cycles per white pixel.
  3. Skip dithering inks that have no coverage, skip all-zero groups of 8 pixels, and dither only the inked span.
  4. `-O2` (ESP-IDF defaults to `-Og`), IRAM for hot functions (`BJL_HOT`), 32 KB instruction / 64 KB data caches, QIO flash. Small gains each.
- Scanning: 150 dpi A4 in 15 s; higher resolutions are limited by full-speed USB (raw RGB: 300 dpi A4 is 26 MB, roughly 0.5-1 MB/s expected); the encoder costs about 2 s per 150 dpi page.
- Supermini (2 MB quad PSRAM, two printers): WiFi and lwIP buffers in PSRAM (`CONFIG_SPIRAM_TRY_ALLOCATE_WIFI_LWIP`) and an 11.5 KB TCP receive window (a full 32 KB window of a job paced by USB held about 36 KB of internal RAM per job); the raster line buffer falls back to PSRAM (`AP_MALLOC_FAST`); the status screen task and the events thread have 6 KB stacks. Seen after these: 73-81 KB internal free with both printers attached and idle.
- Memory on the board (debug mode, printer attached, idle): internal 92 KB free (48 KB largest block), PSRAM 573 KB free after the 7.5 MB shared buffer. Per-line print buffers come from internal RAM (`BJL_MALLOC_FAST`), Canon block buffers from PSRAM (`BJL_MALLOC_BULK`). The lowest free internal RAM seen during a 600 dpi job is about 67 KB. A scan adds 12 KB of USB transfers, about 20 KB of protocol buffers and an 8 KB thread stack in internal RAM, and the encoder strip (60 KB at 300 dpi, 120 KB at 600 dpi) in PSRAM. IPP connection threads have 12 KB stacks and use about 3.5 KB.
- The print conversion loop and the scan thread yield every 64 lines (`vTaskDelay(1)`). Without that, the task watchdog fires.

## Gotchas

- QEMU cannot emulate octal PSRAM; `CONFIG_SPIRAM_IGNORE_NOTFOUND=y` lets the firmware boot without it. Its scan buffer is 16 KB of internal RAM. With 48 KB after adding the second printer slot, the 600 dpi print produced no bytes and the 300 dpi scan was truncated. A kept 150 dpi scan must fail cleanly.
- QEMU does not emulate the quad I/O read command: with QIO, direct flash reads (`esp_partition_read`: OTA image check, core dump) return garbage while mmap reads work. The qemu env builds with DIO (`sdkconfig.defaults.qemu`); the board keeps QIO.
- PlatformIO's `board_build.flash_mode` only affects the uploader. QIO is set by `CONFIG_ESPTOOLPY_FLASHMODE_QIO` (the header still reads "dio", which is expected on the S3).
- Symbol clash: the WiFi blob exports `scan_cancel` (and friends), so the scan service's API is prefixed `scan_service_`.
- After renaming or removing a source file, PlatformIO may still build the old one from its cached CMake configuration ("Source ... not found"): delete `.pio/build/<env>/CMakeCache.txt`.
- Sockets: `CONFIG_LWIP_MAX_SOCKETS=32` covers IPP (12 connections + 2 listeners), mDNS, SNTP, the debug server (3 + listener + control), the log stream (listener + client) and 4 event listeners, with a little room.
- The ESP-IDF WiFi driver logs the SSID at info level. Its log level is set to warn so the network name doesn't end up in logs.
- The app partitions start at `0x20000` (OTA layout); the bootloader with rollback is 22.6 KB (limit 32 KB before the partition table at 0x8000).
- A serial port can only be opened by one program: a log reader from another session blocked a USB flash ("device reports readiness to read but returned no data").
- 2026-11-27: on this Mac every AddressSanitizer binary hangs at startup (even a hello world built with `cc -fsanitize=address`), so the host tests built with the Makefile's default `CFLAGS` never finish. Build them with UBSan only until that is fixed: `make -B -C host CFLAGS="-O2 -g -Wall -Wextra -Wno-unused-parameter -fsanitize=undefined -ffp-contract=off"`.
- Shell (zsh) traps when scripting: unmatched globs abort the command (`setopt null_glob`), there is no `timeout`, `log` is a builtin, `$VAR` holding a command with arguments is not split, and macOS `sed` has no `\b` (use perl).

## Investigated and parked

- AirDrop from the board (ESP32Drop, https://github.com/s-iwaki-d/ESP32Drop, 0BSD): a working AWDL + AirDrop implementation for ESP32-S3 with PSRAM, mostly ESP-IDF code (Arduino only in the BLE part). It can list nearby AWDL peers with an average RSSI and leaves the choice to the caller (its example takes the strongest above -30 dBm, "phone in hand"; -43 across the room). Against it here: AWDL cannot share the radio with the WiFi station (and the router is on another channel than AWDL (6)), so every send takes the board off the network for 30-60 s; BLE wake-up needs about 26 KB of internal RAM and TLS two 16.6 KB contiguous internal blocks; only files under 128 KiB are confirmed to reach an iPhone (our 150 dpi scan is about 390 KB); receivers must be in "Everyone" mode and see a preview, and the receiver's name is not decoded yet. The user chose the web page for the iPhone instead.

## Limitations and ideas

- Printing: plain paper only (no photo media, no borderless). A4/Letter only. No copies (clients repeat the pages), duplex only on the MF220 series (the client turns long-edge backs), no JPEG/PDF over IPP (the web UI renders PDFs and pictures itself), no gzip, no IPPS, no authentication, IPv4 only. WiFi settings are compiled in. The colour tuning (dot gain 0.25 CMY / 0.15 K, full black generation) has not been checked on paper yet.
- Scanning: colour JPEG only, platen only, one page per eSCL job. Paper comes out light grey (gamma 2.2, no white point correction): stretching the levels so paper maps to white would make documents cleaner.
- Web UI: printing a photo at 600 dpi sends about 10 MB per page, and a page only starts printing once all pages are rendered (one request). Deskew, multi-page PDF scans and "scan to Process" are not there; pdf.js gets no CMaps or wasm decoders (rare CJK fonts without embedding and JPEG 2000 images will not render).
- Ideas: white point correction; PDF output for eSCL (a JPEG wrapped in a one-page PDF); IPv6 (faster `.local` resolution on macOS; AirSane notes macOS can need it); a token for OTA; the scanner's own JPEG mode (less USB traffic, untried on the flatbed); reading the scanner's interrupt endpoint for the printer's buttons; finishing the iPhone web flow; buffering converted pages in PSRAM so print clients can disconnect early; an SD card for large spools (pinout in `docs/sd_card_pinout.png`).
