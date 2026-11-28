// Template for build-time UART Bridge (Device 1) command presets.
// Copy to src/uart_cmds_local.h (git-ignored) and edit there.
// These are factory defaults: they apply on first boot / factory reset and
// to the "Defaults" buttons in the web UI. Values already saved on a device
// are kept until reset. Any macro left out uses the default from config.h.
// Several commands: separate them with \n inside the string. The "*XX" NMEA
// checksum may be omitted: it is added when the commands are sent.
#pragma once

#define DEFAULT_AFTERCONNECT_CMDS  "$PQTMCFGRA,W,2*2C"
#define DEFAULT_SAVE_PARAMS_CMDS   "$PQTMSAVEPAR*5A"
#define DEFAULT_RESET_BRIDGE_CMDS  "$PQTMSRR*4B"
#define DEFAULT_AFTERCONNECT_AUTO  false
