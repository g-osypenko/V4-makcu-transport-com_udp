# Custom VID/PID for the board's COM port (CH343)

*Short English summary of [`COM_VID_PID.md`](COM_VID_PID.md). Written 2026-12-22. Nothing has been changed or tested: neither the chip nor the code.*

**Closed 2026-12-24: the board has a CH343G (marking read by the owner), so the user cannot change its VID/PID. The port stays
`1A86:55D3`, no code change. The chip-writing notes below apply only to a board with a CH343P.**

- The USB2 COM port is a separate CH343 bridge, so MAKCU / medius firmware does not affect its VID/PID (`1A86:55D3`).
- Only **CH343P** (QFN16) has an EEPROM for VID/PID. **CH343G** (SOP16) and **CH343K** (ESSOP10) are factory-order only.
- The chip's VID/PID cannot change on the fly: EEPROM write, then replug (possibly a full power cycle).
- The pair our code searches for can be made configurable. It is hardcoded in `findMakcuPorts()` (mouse COM reference) and
  `findMakcuComPorts()` (gamepad reference), plus `switch_ch343_driver.ps1` and `pad_drop_watch.ps1`. Proposed, not yet approved:
  a VID/PID parameter in both references, default `1A86:55D3`. An explicit `open("COM7", err)` already works with any VID/PID.
- Writing uses WCH's CH34xSerCfg; CH343P support is unconfirmed. It needs the WCH driver, which caused `0xD1` blue screens here:
  warn the owner, record the old values, return to `usbser` afterwards.
- Expected after a change, unverified: `usbser` binds by CDC class, the COM number changes, medius and mak-suite autodiscovery fail,
  Toolkit may fail too.
