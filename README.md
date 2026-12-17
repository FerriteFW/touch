# Ferrite Touch

A remote head for an RM-08 running [Ferrite](https://ferritefw.dev): firmware for a 7" ESP32-P4 touch panel with an
ESP32-C6 for Wi-Fi (Guition JC1060P470 V2 or Waveshare ESP32-P4-WIFI6-Touch-LCD-7B, both 1024×600). The panel is the radio's USB host. It shows the radio's screen,
has a Touch view in Ferrite's look with a keypad and frequency entry, plays receive audio on its speaker, and serves
a web page (and an MCP endpoint) for a phone or computer. The radio runs ordinary Ferrite: nothing is added to it.

**Status: limited beta.** Install it from the web loader link you were given (Chrome or Edge on a desktop).

## What it uses on the radio

The RM-08 needs **Ferrite 0.9.15 or later**; the panel shows "Radio needs Ferrite 0.9.15" when it's older.

| Radio's USB interface | Ferrite Touch uses it for |
| --- | --- |
| HID, the Ferrite link | the screen mirror, keys, the radio's state record, frequency entry, the theme (0 7 1) |
| CDC-ACM serial, Kenwood CAT | passed through to CAT programs on the network (TCP) |
| UAC1 sound card, 16 kHz mono | receive audio to the panel's speaker and the web page |

Ferrite Console can also reach the radio through the panel (`ws://<panel>/bridge`), firmware updates included.

## Access code

Each panel makes its own access code on its first start (the gear, **Connect**). Keys, PTT, settings, updates and
the MCP endpoint need it: `X-Token: <code>`, `Authorization: Bearer <code>`, or `?token=<code>` on a WebSocket.
Reading pages (status, the screen, logs) doesn't. The Connect tab's QR code carries the code to the web page.
It can be turned off on the panel itself.

## Remote transmit and CAT

Both are set only on the panel, under the gear, **Remote**:

- **Remote transmit:** PTT from the web page, MCP and CAT keys only while the radio is in Dry TX, unless **Real RF**
  is on. Off by default.
- **CAT:** hamlib's rigctld protocol on TCP 4532 (WSJT-X, fldigi, gpredict: hamlib model 2, "NET rigctl"). rigctl
  has no way to send the access code, so when CAT is on anyone on the network can tune and key. Off by default.

## Building

Everything builds in Espressif's container (`espressif/idf:v5.5.2`); the Rust part (`rust/head-core`, Ferrite's
link and Live View decoding) needs a Rust toolchain with the `riscv32imafc-unknown-none-elf` target.

    ./head build                  # development build: build/
    ./head flash                  # over the panel's USB-C (esptool via uvx)
    ./head monitor                # serial log; type: wifi <ssid> <password>
    ./head ota | info | log [--prev] | tail | reboot | coredump     # over Wi-Fi (tools/head.py)

`RM08HEAD=<address>` picks the panel (default `rm08head.local`), `RM08HEAD_TOKEN` (or `secrets/token`) its access
code. Optional `secrets/sdkconfig.secrets` (gitignored) bakes defaults into development builds only:

    CONFIG_RM08HEAD_WIFI_SSID="..."
    CONFIG_RM08HEAD_WIFI_PASS="..."
    CONFIG_RM08HEAD_OTA_TOKEN="..."   # accepted besides the panel's own code

## Boards

`main/board.h` holds what changes from one board to the next: the screen and its timing, touch, the speaker and
Ethernet pins. The board is picked in menuconfig (rm08head > Board).

- **Guition JC1060P470 V2** (default): the 7" 1024x600 panel, pre-v3 ESP32-P4.
- **Waveshare ESP32-P4-WIFI6-Touch-LCD-7B**: `./head build waveshare-7b`. 7" 1024x600 (EK79007), the same C6 and
  speaker pins, no Ethernet, ESP32-P4 v3 silicon. It ships its C6 on esp_hosted 1.4.x; the setup image's 2.x host
  speaks to it (same RPC numbers and packet header) and brings it to 3.1.0. Not yet tested on the board.
- **Elecrow CrowPanel Advanced 10.1" ESP32-P4**: `./head build crowpanel-10` (hardware V1.x: pre-v3 ESP32-P4, an
  NS4168 I2S amplifier with no codec, the C6's reset on 54) or `./head build crowpanel-10-v2` (V2.0: ESP32-P4 v3.2,
  an ES8311, the C6's reset on 32). 10.1" 1024x600 EK79007, drawn unturned (`BOARD_ROTATE_180 0`), GT911 touch on
  45/46, the C6's SDIO data lines the other way round (D0=17 .. D3=14), no Ethernet. From Elecrow's own examples
  (V1.2 and V2.0) and its ESPHome configuration. V2.0 tested on the board (Dec 16, 2026); V1.x not yet.
- **No screen**: `./head build headless` (into `build-headless/`). A P4 + C6 board on the radio's USB, used from
  the browser page, CAT and OTA, with Listen in the browser in place of a speaker. The settings that the panel
  only lets you change on its own screen are typed on the USB-C serial console instead (`./head monitor`):
  `code` shows the access code (on that port only, never in the network log), `rf on|off` and `cat on|off`.

Another board: add a block to `board.h`, its choice to `main/Kconfig.projbuild` and, if its C6 sits on other
pins, a `boards/<name>.defaults` (it serves the setup image too: give its esp_hosted 2.12 pin names as well). The
frame buffer is written turned 180 or not (`BOARD_ROTATE_180`); the screens are drawn for 1024x600, and `board.h`
refuses another size until the layouts are reworked (some 7" panels are 800x480). `HOST_CFLAGS=-DCONFIG_RM08HEAD_BOARD_...
tools/host/render.sh` renders as another board.

## Releases

    ./head release 0.1.0-beta.1   # -> dist/0.1.0-beta.1/

A release is built clean (nothing from `secrets/`; `tools/release.py` refuses an image that contains any of its
values) for every board with a screen, and has, per board (`jc1060p470`, `waveshare-7b`, and `crowpanel-10` with
a build for each of its two chips), two images per build and the web loader's `manifest-BOARD.json` (each build
limited to its silicon: the loader writes the one for the chip it finds and refuses any other):

- **`ferrite-touch-VERSION-BOARD-install.bin`**, for the web loader (`site/`, ESP Web Tools), written from 0x2000:
  the bootloader, the partition table, a blank otadata, the **setup image** in `ota_0` and Ferrite Touch in `ota_1`.
  The setup image (`setup/`) starts first. It uses esp_hosted 2.12.12, which talks to the C6 firmware these boards
  ship with, brings the C6 to esp_hosted 3.1.0 from a copy it carries (`firmware/c6/`), and then starts Ferrite
  Touch. Ferrite Touch uses esp_hosted 3.1.0, which can't run Wi-Fi with an older C6.
- **`ferrite-touch-VERSION-BOARD-update.bin`**, Ferrite Touch alone, for updates over Wi-Fi. A new image that doesn't
  reach the network within 90 s rolls back.

The Guition's manifest takes only ESP32-P4 chips before v3 (`chipVariant: rev0`), the Waveshare's only v3
(`rev300`). After publishing a release, `gh workflow run Pages` puts its firmware on the site.

## Layout

| Path | What |
| --- | --- |
| `main/` | the firmware: board pins (`board.h`), display, touch, USB host and the radio link (`radio.c`), the Touch view (`touchview.c`, `drive.c`), web server, MCP, settings |
| `rust/head-core/` | Ferrite's Live View and state record decoding, as a static library |
| `boards/` | settings added for boards other than the default |
| `setup/` | the web loader's setup image |
| `site/` | the web loader page |
| `tools/` | `head.py` (Wi-Fi tools), `release.py`, font and layout generators, `host/` (renders the Touch view on a PC) |
| `firmware/c6/` | the ESP32-C6's esp_hosted 3.1.0 network adapter firmware (Apache-2.0, built by ESPHome) |

## Licence

Required Notice: Copyright 2026 Alex Harvey (https://ferritefw.dev)

Ferrite Touch is part of Ferrite and is licensed under the
[PolyForm Noncommercial License 1.0.0](https://polyformproject.org/licenses/noncommercial/1.0.0). It contains
Espressif's ESP-IDF and esp-hosted (Apache License 2.0), JetBrains Mono and Barlow (SIL Open Font License 1.1,
`assets/OFL-*.txt`), and the web loader uses ESP Web Tools (Apache License 2.0).
