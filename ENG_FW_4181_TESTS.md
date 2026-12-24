# MAKCU firmware V4.181: test log (short English copy of FW_4181_TESTS.md)

Assigned by MAKCU as the fix for "GET 0x54 at ~2000/s over COM kills USB3". Installed by the owner before 2026-12-19.

## Gamepad over COM (2026-12-19, GameSir 1000 Hz, no hidusbf)

- Poll 2000/s without injection: 2 of 2 runs of 300 s clean (4126 failed 5 of 5 in 4-108 s). The claimed fix holds.
- Off + 1000 cmd/s + 1000 polls/s: 300 s clean, ~794 pad reports/s; a longer run froze the GameSir at 99 s. 500 + 500: froze at 542 s.
  The board stays alive; restarting the GameSir recovers it.

## UDP (2026-12-24)

Release notes of 4123-4185 claim no UDP fix; 4176-4182 say "UDP transports ... unchanged". Reference revision 6 works on 4181 unmodified.

| Test | Result |
| --- | --- |
| Bare `0x63`, 250/s, 300 s | clean |
| Bare `0x63`, 350/s | **hang at 237 s**, 13 reply pauses of ~100 ms before it, no self-recovery, ping still answers |
| Reference, period 0, inject, 5 min | no hang; ~861 Hz, ~14 % merged, 84 of 258 464 reports lost |
| Reference, period 0, inject + track, 5 min | no hang; ~870 Hz inside bursts, 24 reports lost |
| Reference, period 4 ms, inject + track, 5 min | no hang; 119 757 of 119 757 delivered, exact path |
| Reference, period 4 ms, inject + track, 30 min, hand for ~10 min | no hang, no lost receipts, `0x63` 122-130/s |
| Tail after the last `move()`, median | 3.99 ms (period 0), 4.77 (3 ms), 5.79 (4 ms) |
| 50 units planned at 1 unit/ms, stop when Windows has 20 | ~4 more units arrive (period 4 ms); ~2 with `stopMovement()` |
| 50 units given at once (50 calls or one `move(50)`) | cannot be stopped: all 50 have already arrived |

**Decision:** keep the 4 ms period; stop with `stopMovement()` and subtract the returned dropped delta from the caller's path model.
A long 3 ms run was dropped: with `stopMovement()` it gives the same leftover, and ~324 commands/s is close to the rate that hung the board.

**Not tested on 4181:** leftover and tail with a hand on the mouse, `controls_test` over UDP, the game, 4182.

Tools (`basics/udp_way/probes/`): `udp_rate_ladder.ps1`, `udp_variant.ps1`, `stop_test.cpp`.
