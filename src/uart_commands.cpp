#include "uart_commands.h"
#include "device_types.h"
#include "device_stats.h"
#include "logging.h"
#include "uart/uart1_tx_service.h"

extern Config config;

namespace {

// Append "*XX" NMEA checksum to a "$..." or "!..." sentence that has none.
// A bare trailing '*' ("$PQTMVERNO*") is filled in; an existing "*XX" is kept as is.
String withNmeaChecksum(const String& line) {
    if (line.length() < 2 || (line[0] != '$' && line[0] != '!')) {
        return line;
    }
    int star = line.indexOf('*');
    if (star >= 0 && star != (int)line.length() - 1) {
        return line;  // checksum already present
    }
    String body = star >= 0 ? line.substring(0, star) : line;
    uint8_t cs = 0;
    for (size_t i = 1; i < body.length(); i++) cs ^= (uint8_t)body[i];
    char suffix[4];
    snprintf(suffix, sizeof(suffix), "*%02X", cs);
    return body + suffix;
}

// Auto-send timing
constexpr uint32_t kSilenceGapMs = 2000;  // no Device 1 data this long = disconnected
constexpr uint32_t kSettleMs = 1000;      // wait after data (re)appears before sending

uint32_t lastRxBytes = 0;
uint32_t lastRxChangeMs = 0;
uint32_t connectedAtMs = 0;   // when data (re)appeared; 0 = not pending
bool sentForThisLink = false;
uint32_t lastAutoSendMs = 0;

}  // namespace

int sendUartLines(const String& text, bool autoChecksum) {
    Uart1TxService* txService = Uart1TxService::getInstance();
    if (!txService) return -1;

    int sent = 0;
    int start = 0;
    while (start <= (int)text.length()) {
        int end = text.indexOf('\n', start);
        if (end < 0) end = text.length();
        String line = text.substring(start, end);
        line.trim();
        start = end + 1;
        if (line.isEmpty()) continue;
        if (autoChecksum) line = withNmeaChecksum(line);
        line += "\r\n";
        if (!txService->enqueue((const uint8_t*)line.c_str(), line.length())) return -1;
        sent++;
    }
    return sent;
}

String normalizeCommands(const String& text) {
    String out;
    int start = 0;
    while (start <= (int)text.length()) {
        int end = text.indexOf('\n', start);
        if (end < 0) end = text.length();
        String line = text.substring(start, end);
        line.trim();
        start = end + 1;
        if (line.isEmpty()) continue;
        if (!out.isEmpty()) out += '\n';
        out += line;
    }
    return out;
}

void afterConnectProcess() {
    if (!config.afterConnectAuto || config.device1.role != D1_UART1) {
        connectedAtMs = 0;
        return;
    }

    uint32_t now = millis();
    uint32_t rx = g_deviceStats.device1.rxBytes.load(std::memory_order_relaxed);

    if (rx != lastRxBytes) {
        // Data (re)appeared after boot or after a silence: a new link
        if (lastRxChangeMs == 0 || now - lastRxChangeMs > kSilenceGapMs) {
            sentForThisLink = false;
            connectedAtMs = now;
        }
        lastRxBytes = rx;
        lastRxChangeMs = now;
    }

    if (!sentForThisLink && connectedAtMs != 0 && now - connectedAtMs >= kSettleMs) {
        sentForThisLink = true;
        connectedAtMs = 0;
        String cmds = config.afterConnectCmds;  // copy: may be edited from the web task
        int n = sendUartLines(cmds, true);
        if (n > 0) {
            lastAutoSendMs = now ? now : 1;
            log_msg(LOG_INFO, "After connect: %d command(s) sent automatically", n);
        } else if (n < 0) {
            log_msg(LOG_WARNING, "After connect: UART1 TX not available");
        }
    }
}

uint32_t afterConnectLastAutoMs() {
    return lastAutoSendMs;
}
