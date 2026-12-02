# Individual gamepad renderer: hand recording and profile fitting (short English copy)

State 2026-11-25; the Russian `GAMEPAD_INDIVIDUAL_RENDERER.md` is authoritative. One controller (GameSir XInput via its
dongle), MAKCU 4122, one hand recording.

## Gamepad specifics
1. Ideal texture needs board smoothing **Off** (Auto/Fixed smooth and split command steps; Off is a transparent delay).
2. Off needs one command per clone poll. At 1000 Hz that is 1000 commands/s, which dropped the controller on 4126/4133;
   at **250 Hz (250 commands/s) it works: 5750 commands -> 5749 Windows packets**. 500 Hz untested. So: clone <= 250 Hz.
3. 250 Hz: switch the controller itself if it can; GameSir cannot -> **hidusbf 250 on the clone instance in Windows**.
   The board still reports `cadence` 1 ms; the transport measures the real interval (`padOutputIntervalUs()`).
4. **Every user/controller needs their own recording.** Under hidusbf the GameSir dongle delivers reports in 1 ms / 7 ms
   pairs, Windows sees one per 4 ms -> alternating deltas; grid, rest, tremor differ per controller too.
5. Without hidusbf (1000 Hz) there is no Off; best known is Fixed with 1 ms buffer.

Numbers at 250 Hz, Off: old preset 8.21 (sim, worse than the smooth curve 7.70); fitted `presetOffSlowClone` **4.23 on the board**.

## Steps
- Record: `pad_probe_record.exe --out data\rec250 --rest 5 --circle 10 --aim 25 --hold 3` (window-guided; aim phase is the
  key part). Through the board: `GET 0x54` per new `sequence`, polled at least every 1 ms (pairs!); no injection meanwhile.
- Extract: clone rate, pairs (`usb_time` steps 8/56 x125 us), exact-zero rest share, delta_ac_lag1.
- Fit offline: `pad_render_sim ... --period 4000 --src xinput --slowclone`, `sweep_render.ps1 -Rate250`; parameters that
  mattered: `pair_steps` (2 best), `rest_radius` (800), `raw_lsb` (20), `adc_hysteresis_lsb` (0.25). Validate on a second
  recording; differences < ~0.2 W1 are noise (11 windows of 512 reports).
- Board check: `pad_bench_com --period 4000 --off --slowclone --set-smoothing off --no-latency --live ... --from 16 --len 23`.
- Use: `setSmoothing(0)`, wait ~1 s, `loadProfile(user)` or `presetForTransport(..., tx.padOutputIntervalUs())`.
  A profile is tied to controller, connection and clone rate.

Not verified: second recording, other controllers/people, 125/500 Hz clones, long Off + 250/s runs, auto-fitting.
