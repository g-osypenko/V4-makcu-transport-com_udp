# Flashing MAKCU to V3 (old terrafirma line) with AIO - short English copy of MAKCU_V3_FLASH.md

State 2026-11-27 ~23:55: board runs **V3.2 LEFT + V3.7 RIGHT TESTING**, verified working. V3 is neither V4 (4076..4134) nor medius;
keep facts separate. V4 reference transports do not work on V3 (V3 speaks text `km.*`).

## What goes where
| Board port | ESP32-S3 chip of this board (USB serial = MAC) | File |
| --- | --- | --- |
| USB1 (left, to PC, mouse clone) | `58:8C:81:DF:30:74` | `V3.2_LEFT.bin` |
| USB3 (right, mouse receiver) | `58:8C:81:DF:30:70` | `V3.7_RIGHT_TESTING.bin` |

- AIO source: key `left` = "USB1", `right` = "USB3". The button only opens the file dialog; the chosen file plus the board port the
  PC cable is plugged into decide the result. AIO does not check LEFT goes to USB1.
- "Flash Top Right / Bottom Right" are Devkit-mode labels (MAKCM devkit), not MAKCU. In MAKCU mode: "USB1 Flash / USB3 Flash".
- Chip in download mode shows as `USB\VID_303A&PID_0009\<MAC>`; the MAC tells the port.

## History 2026-11-27
1. 23:42-23:44 swapped: RIGHT went to `…30:74` (USB1), LEFT to `…30:70` (USB3). Symptoms: COM5 silent at 115200 and 4 Mbaud,
   nothing on board USB1, mouse in USB3 not detected.
2. 23:51-23:54 reflashed correctly (AIO online mode, files from Gitee, byte-identical to reference).
AIO runs `erase_flash`, then writes the .bin at `0x0` (921600 baud); the previous V4 is gone.

## Verification
Clone `046D:C547` present under the Realtek hub (board USB1); COM5 on `usbser`; `km.version()` at 115200 -> `km.MAKCU\r\n>>> `;
silent at 4 Mbaud (normal: V3 starts at 115200). Owner: mouse seems fine (not tested in detail).

## Files (`C:\Users\gosyp\Downloads\MAKCU_V3_flash\`)
AIO 2.9 (`6492E7C21006`), pair A V3.2 LEFT (`CA7A71B40A74`, May 4 2025) + V3.7 RIGHT TESTING (`95940086ECED`, Sep 1 2025, 7d19c5c) -
last pair referenced by the official config.json, now on the board; pair B V3.8 BETA LEFT/RIGHT (`FCEE57A2E90F` / `401AD2AD0741`,
Oct 2025, commit 1f28db9) - newest V3 by metadata, never in config.json, not tried. Do not install `CH343SER.EXE` (WCH BSOD).
Back to V4: MAKCU Toolkit.

## Open
Purpose and measurement plan on V3 not written yet; hand mouse, clicks, `km.move` not tested; pair B not tried.
