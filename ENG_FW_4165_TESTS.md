# MAKCU firmware V4.165: test log (short English copy of FW_4165_TESTS.md)

Official build 4165, installed by the owner on 2026-11-30. Goal: rerun the tests that failed on 4126 / 4122 / 4133 / 4134 and see
what improved. No changelog available. Order (owner): gamepad first, mouse overnight with increasing load.

Start state (2026-11-30, `pad_probe_info --poll 0`, COM5 on `usbser`): `0x04` = 4165, `kinds 82` (keyboard + XInput pad, no mouse
on the board), GameSir dongle in USB3, ~1000 reports/s (two snapshots 5.6 s apart), smoothing Auto / 8 ms, hidusbf off. Steam running.

Gamepad baselines: G1 `repro_poll54 --rate 2000 --dur 300` - 4126 failed in 4-108 s, 5/5, no self-recovery. G2 injection <= 200/s -
4133 GameSir stalled 7/7. G3 `pad_soak all2-p500` - 4122 died at 190.9 s. G4 4122 rejects SELECT/START/GRIP/EXTRA in `SET 0x40`.
G5 physics stream 0x73/0x74 - never run long. G6 USB2 reconnect kills the pad on 4122. G7 Off + 1000 cmd/s - 4133 failed at 130 s.

Mouse baselines (4126): M1 interpolator ceiling ~634 reports/s. M2 `0x18` 500/s + poll - mouse died in 17 s and 306 s. M3 raw 1000/s
2 h - alive, 13 pauses > 50 ms. M4 stand with hand - not run; owner's app dropped the mouse in 6 min. M5 COM report holes 32 / 98 ms.

Gamepad results (2026-12-01, closed by the owner):
- Safe rate on 4165 is unchanged: hidusbf 250 on the clone + injection 250 cmd/s (Auto) + `0x54` poll 250/s - 300 s clean, left stick alive.
- Without the filter (1000 Hz pad) injection starves the real pad at every rate tried: Off + 1000/s + poll 1000/s - 10-170 pad reports/s
  on the board, failure storm from 121 s, GameSir silent at 184 s; Off + 1000/s + poll 100/s - 13-147/s (poll is not the cause);
  Auto + 250/s + poll 250/s - 145-190/s. Symptom: the non-injected left stick freezes.
- Poll 1000/s without injection - 300 s clean. After a failure restarting GameSir was enough (4126 needed a full board replug).
- Under injection the pad delivers half its reports to the board (125 of 250/s with the filter): left stick / buttons reach Windows
  at 125 Hz. Cause unknown.
- Code: fixed a race in the gamepad transport (`setSmoothing()` right after `open()` could be dropped); `pad_soak --smoothing`;
  `pad_probes/pad_settings_probe.exe` (step-by-step `0x3E/0x1D` write with raw replies).

Mouse: overnight, not started. Details: the Russian file, sections 3-5.
