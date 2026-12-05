#ifndef UART_COMMANDS_H
#define UART_COMMANDS_H

#include <Arduino.h>
#include <ArduinoJson.h>

// Named commands for the device on Device 1 (GNSS receiver, modem, flight
// controller...), sent from the web page or automatically after the device
// connects.
//
// The list lives in its own file (/uart_cmds.json), not in config.json: it is
// replaced on import without a reboot, and the live config is never touched.
// The full config export carries it as "uart_commands"; the full config
// import restores it from there.
//
// File / import format (a bare array is accepted too):
//   {"uart_commands": [
//     {"type": "nmea", "name": "Save to module", "cmd": "$PQTMSAVEPAR*"},
//     {"type": "nmea", "name": "Jamming report",
//      "cmd": "$PQTMCFGMSGRATE,W,PQTMJAMMINGSTATUS,1,1*", "after_connect": true},
//     {"type": "nmea", "name": "UBX save", "cmd": "hex:B5 62 06 09 0D 00 ..."}
//   ]}
//   type          required: raw, mavlink, sbus, crsf, terminal, nmea or any -
//                 the Protocol Optimization mode the command is shown and
//                 sent in (any = every mode)
//   target        optional, default "device1" - where the command goes.
//                 Only device1 is sent today; commands for other targets are
//                 kept (load / export) but not shown or sent
//   name          required, button label, UTF-8 (cut to MAX_NAME bytes on a
//                 character boundary: ~16 Cyrillic letters, 32 Latin)
//   cmd           required: text; "hex:" + bytes separated by spaces or
//                 commas ("B5 62", "0xB5,0x62"), up to MAX_CMD bytes; or
//                 "break:" + text - a UART BREAK, then the text as is (Linux
//                 Magic SysRq on a serial console: "break:b" reboots)
//   after_connect optional, default false
// List order = button order = after-connect send order.
//
// On the wire: a text command that starts with '$' or '!' and ends with a
// bare '*' gets its NMEA checksum filled in (XOR between the start char and
// '*', the same for every vendor); other text goes out as written; CR LF is
// appended to text. Hex bytes go out exactly as given (no checksum, no CR LF).
// A break goes straight through the UART driver (one CR, the BREAK, then the
// text without CR LF), so it may overtake bytes still in the TX queue.
//
// After connect: the after_connect commands shown in the current mode are
// sent, in list order, 1 s after data from Device 1 appears - at boot and
// after a silence of more than 2 s (the device was restarted or reconnected).
// Device 1 role UART Bridge only.

namespace UartCommands {

constexpr size_t MAX_COMMANDS = 16;
constexpr size_t MAX_NAME = 32;               // Bytes (UTF-8)
constexpr size_t MAX_CMD = 128;               // Text characters or hex bytes
constexpr size_t MAX_TARGET = 15;
constexpr size_t MAX_LINE = MAX_CMD + 4;      // + checksum digits and CR LF
constexpr uint32_t SILENCE_GAP_MS = 2000;     // No Device 1 data this long = disconnected
constexpr uint32_t SETTLE_MS = 1000;          // Wait after data (re)appears before sending

// Load /uart_cmds.json (no file = empty list). Call once at boot
void init();

// Load a list from JSON text ({"uart_commands":[...]} or [...]) and save it:
// replace the current list, or (append) add the new commands after it - the
// whole file is refused if the result would exceed MAX_COMMANDS. On error the
// list stays as it was and err says why
bool importJson(const char* json, size_t len, bool append, String& err);

// Same from an already parsed document (full config import). A document
// without "uart_commands" leaves the list alone and returns true
bool importVariant(JsonVariantConst src, String& err);

// Delete the saved list (factory reset)
void clear();

// The whole list as the file stores it (target / after_connect only when not
// the default), for export and the web page
void toJson(JsonArray out);
size_t count();

// Send command #index (list position) to Device 1. false: no such command,
// not available in the current mode / target, or Device 1 TX unavailable
bool sendIndex(size_t index);

// Send a line typed on the web page (text or "hex:...") to Device 1
bool sendText(const char* text);

// After-connect logic; call from the loop task
void process();

// millis() of the last automatic send (0 = never)
uint32_t lastAutoSendMs();

// Format a text command for the wire: checksum filled in when it ends with a
// bare '*' after a '$' / '!' start, CR LF appended. Returns the length, or 0
// if it does not fit in outSize
size_t format(const char* cmd, char* out, size_t outSize);

}  // namespace UartCommands

#endif  // UART_COMMANDS_H
