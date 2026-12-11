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

Owner decisions 2026-12-11: no physical-mouse scaling (`km.scale_*` - testable only with a real Ferrum), do not turn off the
smoother (`ferrum.mouse_rendering` is read only).

Files: `perfect-transport-ferrum/ferrum_km_transport.h` (reference), `ferrum_emulator.h` (test-only emulator), `selftest_emu.cpp`,
`example_ferrum.cpp` (`--check`, queries and 0.2 s locks only), `controls_ferrum.cpp` (window stand: `--clicks`, `--locks`,
`--move`, `--reconnect`).

Verified: emulator self-test 2026-12-11, 241 checks, 0 failures. Hardware: nothing yet. Plan (README §6): `example_ferrum --check`
on MAKCU V4 (COM5, 4 Mbaud) after the owner reflashes V4, then `controls_ferrum --clicks`, `--locks`, short `--move` (on MAKCU
`km.move` goes through the interpolator, which dropped the mouse on 4126), `--reconnect`.
