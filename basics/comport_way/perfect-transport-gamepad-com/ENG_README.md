# perfect-transport-gamepad-com (short English copy of README.md)

State 2026-11-25. Transport revision 5, renderer revision 4. MAKCU firmware now official 4122 (before: 4126; custom dev
builds 4133 / 4134 earlier). The controller clone has the `hidusbf` filter at 250 Hz: Windows and the board both get
250 reports/s instead of 1000. The Russian README.md is authoritative; full history in `HANDOFF_GAMEPAD_COM.md` (repo root).
One test controller: GameSir in XInput mode (`kinds 0x82`), via its 2.4 GHz receiver in the board's controller port (USB3).

## Now (2026-11-25, 4122 + hidusbf 250)

- Use the defaults: commands 200/s (every 5 ms), `GET 0x54` 250/s, unchanged command re-sent every 250 ms, release = one
  zero packet (MAKCU advice 2026-11-20). `pad_controls_test --buttons --stick` on 4122: all pass (buttons and triggers
  arrive with exact duration, 8 stick directions bit-exact, 1.5 s / 3 s holds without gaps, clean release).
- With hidusbf 250 the board survived loads that dropped the controller within minutes without it (4126, 2026-11-24):
  2000 polls/s for 8 h; 250 polls + 200 commands/s for 3 h + bursts for 3 h - no drops, no freezes. Not yet tested:
  heavy injection (500-1000/s) with the filter, a same-day control run without it.
- Physical stream `0x73`/`0x74` over COM works on 4122 (first live run 2026-11-25; enabled, 0x54 drops to 4/s).
- **4122 rejects (`FF`) a `SET 0x40` containing SELECT 18 / START 19 / GRIP 21-22 / EXTRA 23+** - the whole command,
  stick included. Rev 5 learns such bits on the first `FF` and strips them (`controlRejected(id)`, `rejectedControls()`);
  before, the GET 0x40 verify re-sent the rejected state every 5 ms (14 rejects per 80 ms tap). Circle + tap(START):
  stick in Windows stalled at most 8.1 ms.
- Stick mixing with the hand (`setStickMix`, rev 5): code only, not run live.

## History (why the defaults)

- COM load dropped the controller (USB3 failure): 2000 `GET 0x54`/s (4126: 5/5 within 4-108 s), 500 reads + ~325
  commands/s (4133: at 987 s), 100 reads + 1000 commands/s (4126: 9.8 s; 4133: 130 s). On 4133 GameSir froze under any
  injection (100-250 commands/s), 7 of 7 runs.
- Best texture: board smoothing Off + 1000 commands/s + `presetOff()`: W1 3.49 - but that rate dropped the controller.
  At 250/500 commands/s Fixed with 1 ms buffer is best (W1 5.70 / 4.29-4.37). 200/s texture not measured.
- Read the COM port only without waiting (WCH CH343 driver bluescreens); COM5 runs on inbox `usbser.sys`.

## Transport (`makcu::GamepadRawTransport`)

- Right stick: `setRightStick(rx, ry)` (board Y points DOWN; Windows `sThumbRY = -ry - 1`), `releaseRightStick(waitMs)`
  (zeros = handoff; `(0, 0)` is "release", centre is `(0, -1)`), `waitCommand()`, `commandCount()`.
- Buttons / triggers: `setButton`, `setTrigger` (0..1023, Windows /4), `tap(id, holdMs)`, `releaseButtons`. The program can
  press but cannot un-press a button held by the hand. 4122 button latency 13-20 ms, triggers 24-26 ms (Auto, hidusbf, radio;
  was 2.3-5.4 ms at Off / cable / 1000 Hz).
- Periods: commands 5000 us in every mode, never shorter than `padCadenceUs()`; poll max(4000 us, cadence). Note: with
  hidusbf the board still reports `cadence` 1 ms, `padReportRate()` shows ~250.
- Survival (rev 4): `padAbsent()` / `commandsSuspended()` (drop: commands paused, resume by themselves), `stormActive()`
  (poll capped at 100/s), `padStalled()` (sequence stuck > 300 ms: tell the user to power-cycle the controller).
- **Stick mixing (rev 5):** `setStickMix(StickMix::Replace | Weighted, w | Add)`: Replace = target (default); Weighted =
  hand + w * (target - hand); Add = hand + (rx, ry). The board does not mix by itself (while commands flow the hand is cut
  off), so the transport uses the latest hand snapshot (0x54 or 0x75 - both hand-only). Cost while active: hand reaches
  the game with snapshot age + 5 ms command period + board path.
- Blend in/out (`setBlendMs`, default 16 / 24 ms at Off), board smoothing by code (`setSmoothing`, no SAVE, `close()`
  restores), physical stream (`setPhysicalSource(Stream, ms)`).

## Tools

`example_pad` (`--check`, `--stream`, `--buttons S`, circle), `pad_bench_com` (latency, texture W1), `pad_soak` (load
ladder; `--keep-going`, `--release-on-stall`, `--stream [MS]`), `pad_controls_test` (self-test against XInput:
`--buttons`, `--stick`, `--hand S`, `--mix S`, `--reconnect S`, `--soak MIN`).

## Not done

With the owner's hand: `pad_controls_test --hand`, `--mix`, `--reconnect`. Stream over COM under motion and long runs;
injection at the old heavy rates with hidusbf + same-day control without it; texture / renderer at 200 commands/s;
hand-opposition weight; watchdog and hand-yield at Off; real 125/250/500 Hz controllers and other models.

## Revision 6 (2026-11-28): right-stick tuning as in MAKCU Toolkit

`setStickTuning(StickTuning)` writes strength, inertia, micro, limit, magnitude / angle variance, curve (enabled,
center deadzone, anti-deadzone, change deadband, 3 middle points) of the right stick and the common timing variance;
`kKeep` (-1) leaves a field as on the board. Same write path as `setSmoothing` (no SAVE), `close()` restores the
controller section; a legacy shared profile (profile_count < 4) is split into 4 channels first, like the SDK
`behavior()`. Layout from mak-suite `python/makxd/settings.py`. Checked on 4126 with `example_pad.exe --tune`
(write 13 ms, restored exactly after close). What these fields do to injected motion is not measured.
