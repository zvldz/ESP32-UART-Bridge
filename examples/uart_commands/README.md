# Device 1 command lists

Example files for **Configuration Backup → Import Commands** (see "Device 1 Commands" in the main README).
Check the commands against your device's manual before use.

- `quectel_lg290p.json` - Quectel GNSS (`$PQTM...` commands; written for LG290P, other Quectel modules differ)
- `ublox_m8.json` - u-blox M8 (`$PUBX` text commands and UBX binary commands as `hex:`)
- `linux_serial_console.json` - Linux serial console (e.g. Raspberry Pi): Ctrl+C and Magic SysRq over BREAK.
  SysRq needs the port to be the kernel console (`console=serial0,115200` on a Pi) and `kernel.sysrq=1`;
  "sync", "read-only", "reboot" in this order is the safe way to restart a hung system
