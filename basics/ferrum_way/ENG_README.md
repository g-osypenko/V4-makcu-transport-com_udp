# Ferrum over COM: reference transport (KM text API), revision 1 - short English copy

Started 2026-12-11. **Ferrum (docs.xferrum.dev) is a separate device, not MAKCU firmware and not medius.** The owner has no
Ferrum. Goal: a COM transport with the medius reference's features. Correctness is checked on an emulator and on MAKCU V4's text
`km.*`; Ferrum-only features only on the emulator. Full details: `README.md` (Russian).

- Ferrum Software API: through the Ferrum App on the input PC (Windows), virtual port at 3,000,000 baud. Legacy API: CP210x,
  115200, very basic. UDP only via KMBox Net / DHZBox styles.
- Same as MAKCU: `km.move`, `km.wheel`, `km.left..side2`, `km.lock_*`, echo, `>>> ` prompt.
- Different: Ferrum release lasts 40-75 ms; wheel clamps to ±127; invalid lines are silently dropped (MAKCU returns `ERR`);
  echo resets to on when the port closes; button events are text `km.<byte>\r\n>>> ` (MAKCU V4: binary `0x53`).
- Ferrum only: `km.scale_*` (physical-mouse scale 0..16), `km.axes` (physical motion stream, before scaling, without injection),
  `km.catch_xy`, `km.click`, `mouse_proxy`, `ferrum.mouse_rendering(0)` (turns off ABCurves humanization, +5-10 ms by default).
- MAKCU only: the binary protocol (`0x69`/`0x6A` 1000 Hz raw stream), `km.screen/getpos/moveto`, `km.device`, `km.stream`.

Owner decision 2026-12-11: do not turn off the ABCurves renderer (`ferrum.mouse_rendering` is read only).

Files: `perfect-transport-ferrum/ferrum_km_transport.h` (reference), `ferrum_emulator.h` (test-only emulator), `selftest_emu.cpp`,
`example_ferrum.cpp` (`--check`, queries and 0.2 s locks only), `controls_ferrum.cpp` (window stand: `--clicks`, `--locks`,
`--move`, `--reconnect`).

Verified: MAKCU 4165 on 2026-12-11 - `--check`, `--clicks`, `--locks`, `--move`, `--reconnect` all OK (README §5).

Doc check 2026-12-20 (README §5.1) against the `ferrum-docs` MCP (`https://mcp.nanoed.net/ferrum`; index synced 2026-12-09, 52
pages; returns structure and links only, no article text for us; Legacy API and Hardware Override are not indexed) plus the
book text from `docs.xferrum.dev/print.html`. Fixed: the emulator echoed `km.echo(0)` (docs: no echo); Legacy has no echo and no
`km.echo` - the transport's `open()` would have failed on a real Legacy port, now Legacy skips echo setup and uses `km.lock_mx()`
as the idle barrier; `km.catch_xy` is a look-back window answered at once (the emulator reset on read); the user's Move
Multiplier (`ferrum.move_multiplier`, 0..1, scales every `km.move`) and the other API Tweaks are now read (read-only:
`moveMultiplier`, `noButtonRelease`, `noBaselineFrame`, `settingsLocked`). Closing the port resets only echo - presses, locks
and scale stay. Also fixed: a query Ferrum does not support (echo only) stole the next query's answer.

Second round (same day, no device): with echo off on Ferrum every query is followed by a sentinel `km.version()`, so a query
with no result fails at once instead of stealing the next answer; writes are paced to 90 % of the line rate (Legacy at 115200
cannot carry 1000 `km.move`/s - moves now merge instead of overflowing; `Options::maxBytesPerSec`); `readinessWarnings()`
(no mouse, Move Multiplier, mouse not moved since connect, ABCurves) and a delivery monitor on `ferrum.output` (beta:
`startOutputMonitor` / `outputTotals`, re-enabled after reconnect); `click()` forgets the held press; on Ferrum presses are no
longer replayed after reconnect (`Options::replayButtons`, MAKCU unchanged). Self-test: 343 checks, 0 failures. Not run on the
board (MAKCU path unchanged).

First report from a real Ferrum, 2026-12-27 (README §5.2): hand scale is exact (0-200 %, per direction), 1000 `km.move`/s for 3 min with no
loss, movement arrives ~7 ms late and buttons ~1 ms, a held button and a lock survive closing the port. Added the same day (README §4,
§5.3; emulator only, 402 checks, 0 failures): `setScale` / `setSensitivity` / `readScale`, the Ferrum App port in `open("auto")` (bus
`FERRUM`, no VID / PID), `Options::resetOnOpen` (clears what a crashed program left), releases lost in a disconnect are sent again.

Since 2026-12-24 the code is shared by all `km.*` devices and lives in `../km_way/perfect-transport-km/km_transport.h`;
`ferrum_km_transport.h` includes it and keeps the `ferrum_ref` name. Self-test after the move: 343 checks, 0 failures; MAKCU 4181: `--check`, `--clicks`, `--locks`, `--move`, `--reconnect` OK.
