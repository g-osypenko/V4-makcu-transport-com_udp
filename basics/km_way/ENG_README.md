# Shared km.* reference over COM - short English copy

Started 2026-12-24. One transport for the text `km.*` protocol: MAKCU V4, Ferrum and simple boards (Arduino 32U4, Raspberry Pi
Pico, ESP32-S2/S3) running any sketch that understands `km.move(x,y)\r\n`. **Simple boards were checked only on an emulator: no
real Arduino, Pico or ESP32 has been used.** Full details: `README.md` (Russian).

- `perfect-transport-km/km_transport.h` - the reference, one header, namespace `km_ref`. `open("auto", 0, err)` finds the port, baud
  rate and dialect. The Ferrum reference includes this file.
- A board that is neither MAKCU nor Ferrum becomes `Dialect::Generic`. Its features are probed with queries (`caps()`); calls it
  cannot serve return `false`.
- No echo on such boards, so a `km.version()` check follows the commands. A late answer lowers the number of unconfirmed commands and
  `move()` merges the rest: the path is kept. Steps above 127 are split (the stock Arduino `Mouse.move` clips silently).
- Board limits, taken from the core sources: 32U4 polls HID every 1 ms with a 64-byte receive buffer; the Pico core defaults to
  **10 ms (100 reports/s)** unless the sketch sets `usb_hid_poll_interval = 1`; ESP32-S2/S3 1 ms. Boards with their own USB stay silent
  without DTR. Uno, Nano and the plain ESP32 cannot act as a USB mouse.
- `firmware/km_board/` - sample firmware. Compiled for Leonardo, Pico and ESP32-S3, never flashed.
- Self-tests: `selftest_km.exe` 232 checks, `selftest_emu.exe` (Ferrum / MAKCU) 343 checks, 0 failures.

MAKCU 4181 on the board, 2026-12-24: `auto` found it, `--check`, `--clicks`, `--locks`, `--move`, `--reconnect` and a 10-minute `--soak`
all OK, nothing lost, exact path.

Not checked: real simple boards, MAKCU runs over 10 minutes on the shared header.
