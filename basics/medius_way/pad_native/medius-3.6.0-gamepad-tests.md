# Medius v3.6.0 test build: game pad results

Tests run on 2026-12-26 on one box with one pad, over the native protocol (protocol 12), because there is no 3.6.0 host library yet. The results of `Controller_test.bat` are sent separately and are not repeated here.

## Summary

- **No firmware fault found.** Every value, button and lock tested reached Windows as the docs describe.
- **Delay:** about 1.1 ms median from the serial write to XInput with `NOW`, 1.73 ms at worst in 300 steps.
- **Stability:** 10 min at 1000 stick commands/s with no pad dropout and no drops in `STATS`. An earlier 10.7 min run also kept the pad, but its sender was uneven (see [Soak](#soak)).
- **Beyond the documented rate:** 4000 commands/s across all controls worked for 5 s. The docs say about 1 command/ms.
- **A 2.4 GHz dongle works** as an `XINPUT` pad. The docs list XInput pads as simulated only.
- **Two questions** about `SPREAD` and replaced values, and one request: the 3.6.0 library. See [Questions](#questions).

## Setup

| Item | Value |
| --- | --- |
| Firmware | 3.6.0, protocol 12. Device chip `3.6.0+90dbd7d6`, host chip `3.6.0+c31d30fc` (from `LOG`) |
| Pad | GameSir on its 2.4 GHz dongle, dongle in USB3. `3537:1098`, product "XBOX 360 For Windows" |
| `CAPS` | `pad_kind` 2 (`XINPUT`), `pad_buttons` `0x7FFF`, `pad_axes` `0x3F`, `pad_motion` 0, `pad_touch` 0, `pad_out` `0x0203` |
| `RATE` | native period 1000 us, poll period 1000 us, confident |
| Options | `SPREAD` 100 %, `EXACT_POLL` on, `IMPERFECT` off |
| PC | Windows 11 Pro 22631. USB1 and USB2 on the same PC. COM port on Microsoft `usbser.sys` |
| Client | Own C++ client, 6 Mbaud, `QUERY(HEALTH)` after 250 ms without a frame |

## How it was measured

- **What Windows got** is read with `XInputGetState` in a busy loop, each change stamped with QPC. XInput's Y sign is flipped to match Medius (+y = down).
- **Delay** runs from just before the serial write to the first XInput state with the expected value. It includes the wait for the next 1 ms report.
- **Arrived exactly** means the sent value appeared in Windows within ±2 units. The time limit was 30 ms in the rate and soak tests, and 15 ms in the all-controls test.
- **Drops** are the sum of `tx_drops`, `link_rx_drops`, `host_rx_drops` and `relay_drops` from `STATS`, before and after.
- Stick values below are in the native range, -32768 to 32767.

## Idle relay

Nothing injected, 3 s of `CATCH(VEND_INTR)` and `CATCH(EMIT)`: 1004 packets/s in from the pad and 1004/s out to the PC. The longest gap was 1.02 ms. No events lost by `SEQ`, no bad CRC.

## Injection, pad untouched

| Test | Result |
| --- | --- |
| Both sticks, 8 positions each: both signs, a diagonal, `±65535`, back to 0 | 16 of 16 exact, 0.7-1.6 ms. `65535` reads 32767 in Windows |
| Both triggers at 65535, 32768, 8192, 0 | 8 of 8 correct (within 1 step of XInput's 8 bits), 0.6-1.7 ms |
| 14 buttons, all in `CAPS` except `GUIDE` | 14 of 14. Median 1.19 ms to press, 1.06 ms to release |
| Press and release sent back to back, 20 times | Windows saw all 20 presses |
| Stick step with `NOW`, 300 steps | median 1.10 ms, p99 1.60, max 1.73, none missed |
| The same with the default `SPREAD`, a step every 12-13 ms | median 16.0 ms to the final value, max 19.2 |
| `RESET` while a stick and `SOUTH` are held | released in 0.72 ms |
| No frames sent while a stick and `SOUTH` are held | the box released them after 1023 ms (docs: 1000) |

`GUIDE` was not injected because it opens Game Bar.

### Command rate

Right stick on a circle of radius 14000, one turn a second, 4 s per row. Windows received about 1000 reports/s in every row, with 0 drops.

| Commands/s | Mode | Arrived exactly | Median delay | Distinct positions/s | Median step, units |
| --- | --- | --- | --- | --- | --- |
| 125 | `NOW` | 100 % | 1.04 ms | 123 | 704 |
| 250 | `NOW` | 100 % | 1.52 ms | 246 | 352 |
| 500 | `NOW` | 100 % | 1.29 ms | 493 | 176 |
| 1000 | `NOW` | 100 % | 0.99 ms | 985 | 88 |
| 125 | `SPREAD` | 0.2 % | not meaningful | 985 | 90 |
| 250 | `SPREAD` | 0.1 % | not meaningful | 985 | 105 |
| 500 | `SPREAD` | 19.2 % | not meaningful | 985 | 107 |
| 1000 | `SPREAD` | 0.1 % | not meaningful | 981 | 88 |

With `SPREAD` the box emits points between the commands, so an exact match is mostly chance and its delay says little. The 1000/s row is the one we ask about below.

### All controls at once

Each tick sends both sticks, both triggers, all with `NOW`. Buttons are pressed one after another, 50 ms down and 50 ms up. 5 s per row.

| Commands/s, without buttons | Sticks | LT / RT | Buttons | Both sticks of one tick in the same report |
| --- | --- | --- | --- | --- |
| 1000 | 100 % | 100 % / 100 % | 49 of 49 | 100 % |
| 2000 | 100 % | 100 % / 100 % | 49 of 49 | 100 % |
| 4000 | 100 % | 99.9 % / 99.8 % | 50 of 50 | 100 % |

Median delay was 1.4-1.5 ms for sticks and triggers and 1.1-1.2 ms for buttons. Windows stayed at 1000 reports/s, with 0 drops.

## Reading the player's hand

15 s of free play on both sticks, both triggers and 10 buttons, comparing `CATCH(PAD_AXIS)` and `CATCH(PAD_BTN)` with XInput:

- 15,001 of 15,001 Windows reports matched a `CATCH` state. 9,464 events arrived, none lost by `SEQ`.
- `CATCH` reaches the program at the same time as XInput does: median difference 0.03 ms, p5 to p95 within 0.5 ms.
- `BACK`, `START`, `LEFT_STICK` and `RIGHT_STICK` were checked by hand in a later run. The box and Windows both saw them.

## Locks and scales with the hand moving

The player circled the right stick for 5 s per row. The expected value was computed from `CATCH` and compared with XInput.

| `LOCK` on right stick X and Y | Injected X, Y | Median error | p95 error |
| --- | --- | --- | --- |
| none | none | 0 | 1 |
| 50 %, both directions | none | 0 | 0 |
| 25 %, both directions | none | 0 | 0 |
| 0 % | none | 0 | 0 |
| 0 % | 9000, -5000 | 0 | 0 |
| 100 % | 6000, 0 | 0 | 1 |
| 50 % | 6000, 0 | 0 | 0 |
| 100 %, X `against` 40 % | 6000, 0 | 0 | 0 |
| 100 %, X `with` 150 % | 6000, 0 | 0 | 1 |

Errors are in stick units. Each Windows report was compared with the best-fitting hand state of the last 8 ms, so this checks the arithmetic, not the timing.

## Soak

Pad untouched. Right stick on a circle at 1000 commands/s with `NOW`, `RIGHT_TRIGGER` and `RIGHT_SHOULDER` once a second, and `CATCH` on axes, buttons and vendor packets.

| | Run 1, stopped at 10.7 min | Run 2, 10.0 min |
| --- | --- | --- |
| Pad dropouts | none | none |
| Drops, events lost by `SEQ` | 0, 0 | 0, 0 |
| Longest gap between reports in Windows | 4.6 ms | 2.9 ms |
| Reports/s, pad and Windows | not averaged | 999.9 and 999.9; the slowest second was 998 |
| Values that arrived exactly, first 10 min | 530,726 of 599,960 (88.5 %) | 594,960 of 599,960 (99.2 %) |
| Median delay per minute | 1.0-1.2 ms | 1.0-1.2 ms |
| Longest delay | not valid, see below | 2.98 ms |

**Run 1 is not evidence against the firmware.** Between 400 s and 521 s our bench logged 8 "dropouts". Reports in Windows never paused for more than 4.6 ms in that time, so the likely cause is our sending thread stalling and then catching up in bursts. That build didn't measure the stalls directly, and we don't know what caused them. Run 2 measured them, ran the thread at a higher priority, and had none over 20 ms.

**The missing 0.8 % in run 2** is probably two commands falling between two reports, where the newer value replaces the older one. The report rate didn't change. We didn't confirm this per command.

## Questions

1. **Can we get the 3.6.0 library?** We need the C ABI (13) for Windows x64: `medius.h` with the DLL, or a branch to build. Our app uses `medius_capi.dll`, and 3.5.1 refuses protocol 12.
2. **Is `SPREAD` meant to change pad values at 1000 commands/s?** The `SPREAD` page says a loop at the native report rate keeps each command whole. On the stick at 1000/s only 0.1 % of values arrived exactly, against 100 % with `NOW`. Does that rule cover only mouse motion?
3. **Is a replaced value at 1000/s with `NOW` expected?** We read "a new value replaces the last one, with no queue" as yes.

## Not tested

- Runs longer than 11 min, or a long run with a hand on the pad
- A real game
- Unplugging USB2, turning the pad off and on, or replugging the dongle during injection
- `OUTPUT`, `TRANSFORM` and clips
- Any other pad, a wired pad, or a pad with motion sensors or a touchpad
- `with` and `against` in vector mode, or on both axes at once
