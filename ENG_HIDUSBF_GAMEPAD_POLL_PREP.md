# hidusbf: lowering gamepad polling to 250 Hz (preparation) - short English copy

State 2026-11-23. Preparation only, **nothing installed**. Board is on medius (no gamepad support); gamepad unplugged.
Full Russian version: `HIDUSBF_GAMEPAD_POLL_PREP.md`.

- Owner's theory: MAKCU gamepad failures come from the 1000 Hz controller polling rate; 250 Hz should fix them. GameSir has
  no rate switch, so the plan is hidusbf (github.com/lordofmice/hidusbf).
- Downloaded: `C:\Users\gosyp\Downloads\hidusbf_repo\` (commit `8bfc7608`, 2026-10-03), untouched extract in
  `...\hidusbf_extracted\`, install-ready copy with the **NoPatch** driver swapped in at `...\hidusbf_ready\`.
  `DRIVER\AMD64_AS\hidusbf.sys` SHA-256 `2F82CDEB...412D`, signature Valid (Microsoft attestation). Downclocking needs NoPatch only.
- System: Win11 22631 x64, AMD xHCI on Microsoft drivers, Memory Integrity off, hidusbf not installed.
- **Key limit:** hidusbf changes how the PC host polls a device. The dongle sits in board USB3 and is polled by the board
  (`C:8uf` = 1 ms); hidusbf cannot touch that. It can only slow the PC's polling of the board's clone (USB1,
  `VID_3537&PID_1098`). So the test covers "board cannot *send* 1000/s to the PC", not "board cannot *receive* 1000/s from the
  pad". The existing way to slow the pad itself: GameSir Connect open (~225 reports/s, "slower than declared").
- **2026-11-24, the key limit above is REFUTED.** MAKCU 4126, dongle in board USB3: hidusbf 250 on the clone
  (`9&22096A32&0&1`) gives 250/s in Windows AND 250 reports/s on the board (`0x54` `sequence` / `usb_timestamp`); without the
  filter it is 1000 and 1000. The board appears to pull from the dongle when the PC pulls the clone. Direct-to-PC test: 1000 -> 250.
  Service had to be installed by `basics/comport_way/pad_probes/install_hidusbf_service.ps1` (Setup's [Install Service] silently
  did nothing). Steam holds the device, so [Restart] fails: replug board USB1 to apply or remove the filter, then check
  `DEVPKEY_Device_Stack`. Failure runs with the filter: not done yet. Details: Russian file §5a-5b.
- Plan after returning to MAKCU, uninstall steps and risks: Russian file, sections 5-7.
