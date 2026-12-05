# TODO / Roadmap

## ACTIVE TASKS 🔄

### FUTURE PROTOCOLS & FEATURES 🔵

#### Web Interface Improvements

- [ ] **Show connected clients info in AP mode**
  - Number of connected stations
  - List of client IP addresses
  - IP of current web interface user

- [ ] **Dynamic UDP connect button in terminal window** 🔵 LOW — add a small connect widget near the terminal (target IP + port fields, connect/disconnect toggle) that opens a UDP session on the fly without touching the persistent Device 4 config. Useful for quick one-off inspection sessions.

- [ ] **Migrate status/logs/crash polling to WebSocket** 🟡 LOW-MEDIUM — most of the web UI still polls `/api/status` (which also carries the crash count) and the logs on `setInterval` (~5s each; paused in hidden tabs and during firmware upload since 2.30). Same pattern as `/ws/terminal` — one persistent WS pushes updates when they happen. Wins: less HTTP+mDNS churn (fewer stale-DNS glitches, one resolve per session vs one per poll), no background-tab throttling, near-real-time UI. Cost: new endpoint + server-side broadcaster + client subscribe/reconnect logic; REST endpoints stay for external tools (MP plugin, curl). Not urgent — polling works fine; do when there's a specific reason (e.g. real-time telemetry in UI).

- [x] **pioarduino platform upgrade** — DONE on the audit branch (`95288e5`, 2026-11-29): `61.04.00` = Arduino core 4.0.0 / ESP-IDF 6.1.1, straight from 3.3.5 without a 3.3.x step (user: one hardware test cycle for the final platform). Ships in 2.30 together with the audit fixes, the new 4 MB flash layout and the library upgrades (ESPAsyncWebServer 3.12.1, AsyncTCP 3.6.1, FastLED 3.10.10, TaskScheduler 4.1.1, Alpine 3.17.5)
  - Done in code: `espressif/usb` managed component for the S3 envs (`custom_component_add`), `usb_config_desc_t` without `val[]`, Arduino 4.0 BT memory hooks `bleInUse()` / `btClassicInUse()`, `esp_bt_gap_set_device_name()`, `MODLOG_1` NimBLE workaround dropped. Needs PlatformIO Core >= 6.2.0; on Windows run pio from cmd/PowerShell (the IDF tools installer refuses MSys/Git Bash). The Arduino BLE library stays out without patching the PlatformIO package; no `esp-modbus`, no IPv6
  - Sizes (1920 KB slot): zero 72.5 %, zero_ble 83.3 %, xiao 69.9 %, minikit_bt 77.2 %, minikit_ble 81.6 % (+34..78 KB vs 3.3.5)
  - [x] **Remove the TEMP-DIAG BLE heap logging** - DONE (`5fdd603`, alpha2)
  - [~] **S3 BLE memory**: UART ring/event buffer in PSRAM + driver 4+4 KB + ALWAYSINTERNAL 4096 gave ~46 KB free with BLE + UART bridge + WiFi + web (was ~15). Done since: MiniKit BLE measured and tuned (`934c602` and later), NimBLE host memory in PSRAM on S3, bridge task stack 16 -> 10 KB (`c9763cf`). Still open: BT_CTRL_BLE_MAX_ACT 6 -> 2
  - [~] **Hardware checks for the platform step**: done on hardware - MiniKit BLE NUS pairing + RX/TX (also under load), MiniKit BT SPP start + free heap, S3 BLE, WiFi AP/STA and web UI, LED patterns. Still open: USB Host on the new component (connect, data both ways, re-plug, pipe recovery); WebSocket terminal under load with several clients, web OTA, config import on the beta
  - [ ] **Revisit flash-size trade-offs** now that the slots are 1920 KB: `-Os` on `minikit_bt_production` - DONE, back to -O2 (`ca1be21`, 86.1 %; check BT SPP throughput/CPU on hardware), `SBUS_MAVLINK_SUPPORT` (a feature decision, measure its cost), debug envs fit again (2026-11-30: zero_ble_debug 91.5 %, minikit_bt_debug 93.3 % - the margin is only 130-170 KB)
  - [x] Arduino 4.0 Ethernet components `dm9051`, `ksz8851snl`, `w5500` added to `custom_component_remove` (`3e63d6b`; nothing was linked)
  - [x] "Known Issues & Warnings": 3.3.5-pin BLE note dropped - MiniKit BLE passed on hardware

#### Network Improvements

- [x] **UDP batching MTU: default 1400 → 1200 (safe under any tunnel)** — DONE in 2.30.0-alpha1 (`dc09b4f`; the UI knob stays TBD)
  - `udp_sender.h::MTU_SIZE` is `constexpr 1400` — chosen for max efficiency on direct LAN (MTU 1500 − IP20 − UDP8 = 1472 payload cap, 1400 leaves a ~72 byte cushion). Works everywhere as long as the path is LAN or WiFi direct
  - **Breaks** the moment ESP sits inside any tunnel:
    - WireGuard: outer 1500 − WG header ~60 = 1420 inner MTU. Our 1400 payload + our own UDP+IP 28 = 1428 IP packet → on the boundary, fragmentation risk. WG frequently configured with `MTU 1280` for IPv6 safety — there our 1400 fragments immediately
    - OpenVPN UDP: overhead 50-100 bytes → inner MTU 1400-1450, our packets fragment
    - IPSec / NAT-T: overhead 80-120 bytes, similar or worse
  - UDP fragmentation over lossy links is a killer: **losing one fragment = losing the whole IP packet** = losing multiple MAVLink frames coalesced into it. On 4G/mesh/marginal links the impact multiplies
  - **Fix — change default to `1200`** — per RFC 8085 (UDP Usage Guidelines) 1200 bytes is the recommended safe payload for generic UDP applications, works under practically any tunnel or PPPoE / IPv6 minimum-MTU network. Efficiency loss on direct LAN is minor: overhead ratio 28/1200 = 2.3 % vs 28/1400 = 2.0 %, essentially invisible in throughput
  - **Configurable via UI — TBD, not decided**: the default should be safe out-of-the-box for everyone. An advanced "UDP MTU" field on the Device 4 config (range 512-1472) would let power users push it back up to 1400 for pure LAN deployments. Skip for the first pass — ship the safer default first, add the knob if real users ask
  - Where to change: `udp_sender.h` constexpr, plus the two buffer arrays (`atomicBatchBuffer`, `rawBatchBuffer`) sized off it — recompile only, no protocol change
  - No client / GCS impact — MAVLink is stream-oriented at the receiver, cares about frame boundaries not datagram sizes. Smaller datagrams = same data, just more sendto() calls (still tiny compared to WiFi throughput)

- [ ] **DNS hostname support in UDP target**
  - Currently only IP address accepted, add `WiFi.hostByName()` resolve
  - Cache resolved IP with TTL to avoid per-packet DNS lookup

- [ ] **WiFi network scan button in Client mode** — needs careful implementation
  - Goal: add "Scan" button next to SSID fields, `esp_wifi_scan_start()` → list of visible networks with RSSI/security → click to auto-fill an SSID slot. Avoids silent auth-failures from typos.
  - **First attempt in v2.20.1 was reverted**: blocking `esp_wifi_scan_start(&cfg, true)` from an HTTP handler (running in AsyncTCP task context) caused heap corruption that surfaced as a `LoadProhibited` crash in the mDNS service task on the next outgoing mDNS packet (`mdns_priv_if_write → pbuf_alloc → malloc → tlsf block_next → invalid pointer`). Concurrent WiFi scan + AP+STA + active mDNS is known-fragile on ESP-IDF.
  - Proper implementation needs:
    - Non-blocking `esp_wifi_scan_start(&cfg, false)` + event handler for `WIFI_EVENT_SCAN_DONE`, results cached in a static buffer with a mutex
    - REST split: `POST /api/wifi/scan` starts, `GET /api/wifi/scan` returns `{status, results}` with client-side polling
    - Coordination with existing scan loop in `wifi_manager` (it runs its own scan in Client mode — must not step on each other)
    - Consider pausing mDNS (`mdns_free()` + `mdns_init()` around scan) or scheduling scan on core 1 via `xTaskCreatePinnedToCore` to reduce cross-subsystem races

#### Advanced Protocol Management

- [ ] **R2D2 RC text format support** — wire-compatibility with EdgeTX LUA scripts (Apachi Team)

  **Decision (updated 2026-11-29)**: NOT part of 2.30 - the audit release stays fixes-only. Order:
  audit branch -> library/pio version upgrades -> hardware testing -> merge into main -> R2D2 on a
  branch from that main (the audit rewrote crsf_parser.h, config.cpp, the senders and the web UI, so
  it must start from code that already contains the audit). Land it with tests: native byte-for-byte formatter test against the LUA
  reference, Wokwi scenario injecting CRSF/SBUS and expecting the "$..." line. Prerequisite:
  S5-001/S5-002 (SBUS UDP batching) resolved first — R2D2 lines (~180 B) use the same UDP path.
  **Rate context (user, 2026-10-30)**: the R2D2 LUA script on the radio sends as fast as it can
  (a flood), so R2D2 consumers already rate-limit. The ESP must emit R2D2 through the existing
  per-output rate limits (outRate / udpSendRate / btSendRate, 10-70 Hz) exactly like ESP-Bridge
  text — add a test that the limit applies to R2D2 lines too. Rate-limited text over UDP is the
  common case, so the S5-001 fix (rate-limited frames go out immediately, no batching) is a
  hard prerequisite, not just nice-to-have.

  **Goal**: ESP can pretend to be an EdgeTX radio running the R2D2 LUA script, so any R2D2-aware receiver (RC-Connector, MP plugin, future tools) accepts the ESP stream byte-for-byte.

  **Current state**: ESP only emits ESP-Bridge format `RC val,val,...\n` (16ch, µs 1000-2000) in two places:
  - `sbus_text.h::sbusFrameToText` — SBUS → text path
  - `crsf_parser.h::formatRcChannels` — CRSF → text path

  Used by 8 text-output roles (D2/D3/D4 SBUS_OUT TEXT, D2_USB_SBUS_TEXT, D5_BT_SBUS_TEXT, D2_USB_CRSF_TEXT, D4_CRSF_TEXT, D5_BT_CRSF_TEXT). Input parsing for "RC ..." doesn't exist — text format is output-only.

  **R2D2 wire format** (from `r2d2-usb-vcp.lua`): `$val,val,...,val,\r\n` — 24 fields, raw -1024..+1024, **trailing comma after last value**, conversion `raw = (us - 1500) * 2`. We send all 24 fields (first 16 = real data, last 8 = 0) to match LUA byte-for-byte — guards against any strict R2D2 parser. Overhead is ~16 bytes/frame, negligible.

  **Architecture** — single global setting (no per-device mix needed):
  - New `Config.rcTextFormat: 0=ESP_BRIDGE, 1=R2D2` (extensible enum, not bool)
  - Existing per-device `sbusOutputFormat` (BINARY/TEXT/MAVLINK) stays untouched — orthogonal axis: per-device picks WHAT to emit, global picks HOW the text is shaped
  - 5 hardcoded text-only roles (USB/BT) need no config changes — they just read the global flag

  **Implementation outline**:
  - [ ] New `rc_text_format.h` with two formatters over `us[16]`:
    - `formatEspBridge(us[16], buf)` → "RC ..." (current behavior)
    - `formatR2D2(us[16], buf)` → "$..." (24 fields, last 8 = 0, trailing comma)
  - [ ] Switch in `sbus_text.h::sbusFrameToText` and `crsf_parser.h::formatRcChannels` based on global flag
  - [ ] `Config.rcTextFormat` field + load/save/migration in `config.cpp` (default ESP_BRIDGE)
  - [ ] Web UI: single dropdown "RC Text Format: ESP-Bridge | R2D2" near Protocol Optimization
  - [ ] `help.html` — describe both formats and when to pick each

  **Buffer sizing**: R2D2 line is longer than ESP-Bridge (`$` + 24 fields × up to 6 chars + 24 commas + `\r\n` ≈ 170-180 bytes). `CRSF_TEXT_BUFFER_SIZE = 200` already fits; `SBUS_TEXT_BUFFER_SIZE = 101` (in `sbus_text.h:12`) needs to grow to ~200 (or pick max of both formats).

  **Rate limiting**: existing `outRate` / `udpSendRate` / `btSendRate` (10-70 Hz, decimation) applies to R2D2 unchanged.

  **Synergy with MP plugin v2.3.0**: plugin already auto-detects `$` prefix on input — after this task ESP can talk to MP plugin in either format. Same for RC-Connector (auto-detects via `RcParser.cs`).

- [ ] **Protocol Conversion Features**

  - [ ] **SBUS↔UART Bridge (ESP↔ESP transport)**

    **Use case**: Two ESP devices create a wired/wireless bridge for SBUS transport
    ```
    [SBUS Receiver] → ESP1 (SBUS IN → UART/UDP OUT) ~~~~ ESP2 (UART/UDP IN → SBUS OUT) → [FC]
    ```

    **UDP path — already implemented:**
    - ESP1: D1_SBUS_IN → D4_SBUS_UDP_TX (binary 25 bytes over UDP)
    - ESP2: D4_SBUS_UDP_RX → D3_SBUS_OUT (binary 25 bytes to FC)

    **UART path — implementation needed:**

    **History note (audit 2026-10)**: the mask-based topology "SBUS over plain
    UART1 → D2/D3 SBUS_OUT" (CHANGELOG v2.18.1 "Bridge Flows") silently regressed
    in `f46e599` (2025-10-01) when delivery moved to SbusRouter + fast path, and
    the orphaned senderMask layer (`calculateSbusInputRouting` + dead "SBUS_Output"
    flow) was removed in 2.30.0-alpha (findings S4-007/S4-009). Implementing the
    UART path below = building it properly on SbusRouter (registered source),
    not resurrecting the mask layer.

    - [ ] **Output side (SBUS → UART)** — 80% ready
      - Infrastructure exists: UART 115200 8N1 init (from sbusTextFormat)
      - Need: "Raw binary" mode — passthrough 25 bytes without text conversion
      - Change: Add `sbusRawFormat` flag or modify sbusTextFormat logic
      - In sendDirect(): if raw mode, skip sbusFrameToText(), send binary directly

    - [ ] **Input side (UART → SBUS)** — needs new code
      - Need: Parse SBUS frames from standard UART stream (115200 8N1)
      - Reuse: `SbusParser` already exists for frame detection
      - New role: D2_UART_SBUS_IN or D3_UART_SBUS_IN
      - Flow: UART RX → SbusParser → validate → SbusRouter::feedFrame()
      - Challenge: No inter-frame gaps on standard UART, rely on 0x0F/0x00 markers

    **Implementation steps:**
    1. Add raw binary output mode (skip text conversion, keep 115200 8N1)
    2. Create new roles: D2_UART_SBUS_IN, D3_UART_SBUS_IN
    3. Connect SbusParser to UART input stream
    4. Register parsed frames with SbusRouter as new source
    5. Add web UI options for UART-SBUS bridge configuration

    **Existing code to reuse:**
    - `SbusParser` (protocols/sbus_parser.h) — frame detection
    - `SbusRouter` — source registration and routing
    - `initDevice*SBUS()` — UART configuration with 115200 mode
    - `sendDirect()` — output path in senders

    **ESP as hardware converter replacement:**
    ```
    Scenario A: ESP replaces SBUS→UART converter
    [SBUS Receiver] → ESP (SBUS IN 100000 8E2 INV) → UART OUT (115200 8N1) → [device]
    Role: D1_SBUS_IN + D2_UART_SBUS_OUT (raw binary, no text conversion)

    Scenario B: ESP replaces UART→SBUS converter
    [device] → UART (115200 8N1) → ESP (UART_SBUS_IN) → SBUS OUT (100000 8E2 INV) → [FC]
    Role: D2_UART_SBUS_IN + D3_SBUS_OUT

    Scenario C: ESP paired with external hardware converter
    [SBUS Receiver] → [HW SBUS→UART] → ESP (UART IN 115200) → SBUS OUT (100000 8E2) → [FC]

    Scenario D: Full ESP↔ESP wireless bridge
    [SBUS RX] → ESP1 (SBUS IN → UDP TX) ~~~WiFi~~~ ESP2 (UDP RX → SBUS OUT) → [FC]

    Scenario E: ESP↔ESP wired bridge (long cable)
    [SBUS RX] → ESP1 (SBUS IN → UART OUT 115200) ~~~wire~~~ ESP2 (UART IN → SBUS OUT) → [FC]
    ```
    - ESP can fully replace both SBUS→UART and UART→SBUS hardware converters
    - Compatible with existing hardware converters (direct wiring)
    - socat and ser2net for network transport
    - Any device that can send/receive 25-byte SBUS frames over standard UART

  - [ ] Configurable send rate for binary SBUS output (D2_SBUS_OUT, D3_SBUS_OUT, D4_SBUS_UDP_TX binary)
    - Currently binary SBUS outputs at native 70 Hz (14ms frame timing)
    - Some FC or receivers may benefit from throttled rate (50 Hz typical)
    - D4 binary (format=0) also needs rate control — currently only text format (format=1) has it
    - Reuse existing rate selector UI (10-70 Hz)

#### Testing Without Hardware (2.30 cycle, three tiers by ROI)

**Status (2026-11-29):** Tier 1 and Tier 2 DONE on the audit branch - `pio test -e native` runs 25 suites / 193 tests
(buffers, pool, pipeline flows, all senders, SPP TX gate, UART1 TX service, SBUS router/parser, CRSF/MAVLink parsers
with replayed ArduPilot SITL telemetry, RAW parser, MAVLink router, rate limiter, config clamps, WiFi selection, quick
reset; crash log on an in-memory LittleFS, USB Host pipe recovery on a fake IDF controller, UART3/USB/UDP log output,
config save/load round trip with backup and rollback); `python test/wokwi/run_all.py` runs 7 MiniKit cases; `node --test test/webui/*.test.js` tests the web UI
store logic (app.js loaded in Node with stub Alpine/DOM/fetch: load/save contract, role/port/IP defaults, validation,
terminal socket, polling, crash log). Tier 3 not started.

- [x] **Tier 1 — host unit tests (PlatformIO `native` env + Unity)**. The logic is already
  isolated in classes; the one-time work is thin stubs (FreeRTOS mutexes/portENTER_CRITICAL
  as no-ops, Arduino millis/micros, log_msg, heap_caps). Targets: CircularBuffer
  (SPSC + evict-generation), packet pool, SBUS/CRSF/MAVLink parsers on byte dumps
  (valid/corrupted/fragmented), SbusRouter FSM (failover, priorities, timing keeper with
  mocked millis — settles the R3 repeat question), sender queue caps/eviction, config
  clamps (ArduinoJson compiles natively). Would have caught: S1-007, S2-002, S4-008, S4-012.
- [x] **Tier 2 — Wokwi for VS Code (+ IoT Gateway)** (MiniKit only, see below). Boot-smoke per config matrix
  ("no ERROR / Guru Meditation in boot log") plus LIVE Web UI: WiFi AP/Client comes up with
  a real LAN IP, so config import/export and the S1-003/S1-004 failure paths are clickable.
  Would have caught S4-004 instantly. Unverified: UART line-inversion emulation (SBUS 8E2
  works, inversion needs a probe test).
- [ ] **Tier 3 — QEMU (espressif fork) in GitHub Actions**: automate the Tier-2 boot matrix
  headlessly; GDB when needed. Not a DMA-timing tool — it emulates registers, not GDMA/FIFO
  behavior under load.
- Hardware remains for: USB OTG/Host, BT/BLE, line inversion, DMA/FIFO under load, real races.
- **Wokwi status (2026-10-29) — tier 2 WORKS for MiniKit**: `python test/wokwi/run_smoke.py
  <scenario.json> --env wokwi_diag [--expect "text"]` builds a LittleFS image with the
  scenario config (pio buildfs), merges a full flash image, boots it headless (wokwi-cli,
  token in `.wokwi-token`) and checks the serial log. Verified end-to-end: config applied
  from LittleFS, WiFi client to `Wokwi-GUEST`, our USB-logger output, `setup() complete`,
  web server started. Learned along the way:
  - **S3 boards cannot run at all**: Wokwi models the ESP32-S3 as a SINGLE-core chip, and IDF
    aborts in start_other_core() before app_main because the firmware is built dual-core
    (re-checked 2026-11-29 with xiao_production). Only classic ESP32 (MiniKit) targets work.
    Also not emulated: a reset button on EN (no reboot). `expect-pin` checks GPIO levels.
  - **`minikit_debug` panics at IDF startup** in Wokwi (IWDT in heap_task_info.c, before
    app_main) — emulator artifact of CONFIG_HEAP_TASK_TRACKING; real MiniKit boots fine.
    Hence `[env:wokwi_diag]` = minikit_debug without heap tracking/poisoning, plus -D DEBUG
    for `BOOT_MARK` boot markers (forceSerialLog, compiled out in release builds).
  - **SoftAP is not emulated** — scenarios must use WiFi client mode (`wifi.mode=1`,
    network `Wokwi-GUEST`, no password).
  - **Scenario JSON must use the firmware's real keys** (`"devices": {"device2": 6}`, not
    `"device2": {"role": 6}`) — unknown keys are silently ignored. Best source: a config
    exported from the web UI of a real board, then edited.
  - **Data injection works** (2026-10-30): the serial monitor's TX can drive any RX pin at any
    baud the UART is configured for — verified at 420000 (CRSF) and 100000 8E2 inverted (SBUS);
    jumpers in a per-case `diagrams/*.json` give loopbacks (bridge round trip D2 -> UART1 -> D2).
    Automation scenarios (`scenarios/*.yaml`: wait-serial / write-serial / delay) make PASS
    require every step. Whole matrix: `python test/wokwi/run_all.py`. SBUS failover
    now covered by a custom chip (test/wokwi/chips/sbus-gen: SBUS frames every 14 ms, `value`
    and `enabled` controls toggled from scenarios via set-control; a `failsafe` control raises the
    SBUS failsafe flag) - run_all.py = 7 cases.
    Chip gotcha: a chip UART needs a real RX pin - `rx = NO_PIN` (allowed by the docs) silently
    never transmits. Debug chips with a logic analyzer part + `wokwi-cli --vcd-file`. Still
    text-only: MAVLink binary assertions (wait-serial matches text; use native tests instead).
    Unused CLI options worth trying later: --heap-min-free (fail on low heap), --coverage-file.
  - **Runner always rebuilds the firmware** before packing the image (buildfs alone left a stale
    firmware.bin from a mutation-check build).
  - **One simulation at a time** on the free license: a running VS Code simulation makes
    the headless run fail with "API Error ... code 1006" (runner reports INFRA ERROR).
  - **Web UI not reachable from the PC**: the web server starts inside the simulation, but
    `[[net.forward]]` needs the Private IoT Gateway (VS Code bundles it), which is part of the
    paid **Hobby** plan per Wokwi pricing — our Community license can't use it. Web paths
    (config import/export, role changes via UI) stay on the hardware pass unless the plan is
    upgraded.

#### Deferred from the 2.30 audit

- [ ] **Saturation bench** (S4-015 a/b, F-014): D1 drops the NEWEST bytes on overflow while D2/D3/USB/UDP evict the
  OLDEST; D2-UART/D3-UART/USB reads are gated on UART1 TX free space (pre-pipeline leftover); the bridge task can wait
  up to 5 ms per packet for a sender queue lock held by UdpSender during writeTo. Decide on a high-baud D1 into a slow
  output, then unify
- [ ] **USB Host throughput** (S5-031): the host task loop moves one 64-byte URB per >= 11 ms per direction
  (~5.8 KB/s). Enough for the supported radio modems (<= 57600 baud); fix when a faster host device is a target
  (short lib-event timeout or a separate task, IN transfers of 512+ B, several URBs in flight)
- [x] **`CircularBuffer::writeAll()`** - CLOSED, not needed. Every CircularBuffer has one writer, so a `freeSpace()`
  check followed by `write()` is safe (free space can only grow in between); the input paths evict instead, the USB
  whole-message logic sits above TinyUSB, and the UDP log drain would only gain a tighter fit check. In PR #4 the
  whole-or-nothing write served the NMEA fast path: one 8 KB byte ring (SpscRing) between the UART task and the TCP
  sender, where sentence boundaries had to survive. Our TCP sender queues one packet per sentence instead. Note for
  later: a byte ring is leaner than the packet queue (8 KB held ~110 sentences, ~0.7 s at 150/s, vs our 48 / 32
  pool-limited sentences, ~0.3 / 0.2 s) - if longer WiFi stalls must be ridden out, a whole-sentence byte ring in
  the TCP sender is the way, and then whole-or-nothing writes matter again
- [~] **Ports from external PR #4** (author visilya, credit when porting)
  - [x] NMEA parser + NMEA TCP server - DONE in 2.30.0-beta1 (`c7d8f4c` .. `fba4a08`), reworked and load-tested on
    S3 Zero and MiniKit; USB Serial/JTAG kept alive across boot on S3 - DONE (`2cc5d28`); LED R/G swap - DONE (`c4fc3d7`)
  - [x] **BLE advertising interval 20-40 ms -> 100-150 ms** - DONE (`5280f36`) (`bluetooth_ble.cpp` ble_advertise): the author saw
    WiFi starved on the shared radio while advertising (AP-mode frames > ~1000 B dropped, web UI timeouts).
    Advertising runs only while no BLE client is connected; cost = slightly slower discovery. Take it, own commit
  - [x] **`bleInUse()` by the Device 5 role** - DONE: reads the D5 role from Preferences; MiniKit with D5 off
    releases all Bluetooth memory (`6e71903`)
  - [x] **UART command presets for Device 1 + after-connect auto-send** - DONE as "Device 1 Commands": a command
    list file (/uart_cmds.json; type / target / name / cmd / after_connect; text with NMEA checksum fill-in,
    `hex:`, `break:`) instead of the PR's fixed Quectel presets; buttons per Protocol Optimization mode (main page
    card behind an Advanced switch, Terminal toolbar menu), custom command field, import add / replace without a
    reboot, POST only, no config save per command. Checked on S3 Zero through a USB-UART adapter (text, checksum,
    hex, break, after connect incl. reconnect)
    - [ ] MiniKit: try `break:` during the beta pass (same UartDMA code and IDF call as S3; only the chip's UART
      block below IDF differs - low risk, not a blocker)
    - [ ] Later, if needed: `"checksum"` field for `hex:` commands (UBX Fletcher, CRSF CRC8 - today refused with a
      clear error), targets other than `device1` (Device 2/3 UART), a per-command confirm for destructive commands
- [x] **Config import accepted any JSON** - a non-config file imported as all defaults (= factory reset incl. WiFi).
  FIXED: only a configuration export is accepted (`config_import_check`, native test)
  - [x] **GNSS jamming indication** - DONE (`4db24f6`): Quectel `$PQTMJAMMINGSTATUS` -> RGB LED as in the PR
    (green / yellow / red blinking, normal indication 5 s after the last report), but an Advanced checkbox (off by
    default, shown in NMEA mode), checked on sentences the NMEA parser already validated; status in the NMEA stats.
    Checked on S3 Zero with statuses sent over the Device 1 UART
  - [x] **`/api/heap` boot checkpoints** - DONE (`db1c295`): free internal RAM per boot stage (WiFi, bridge devices,
    network services, web server, tasks, 10 s / 60 s), current heap, task stack headroom; production builds too
  - [x] **Coex `ESP_COEX_PREFER_WIFI`** - CLOSED, not possible: on IDF 6.1 `esp_coex_preference_set()` is a no-op.
    `coex_preference_set` in the closed `libcoexist.a` (esp32 and esp32s3) only returns ESP_OK (checked with
    objdump), so the PR's call did nothing (its log showed ret=0); the WiFi gain the author saw came from the BLE
    advertising interval change (`5280f36`). No replacement: `esp_coex_status_bit_set/clear` only carries BLE mesh /
    A2DP states, the airtime split is decided inside the library
- [ ] **PlatformIO output hang** (S0-008): `pio` hangs silently when its output is redirected on Windows and a build
  script prints `→`/emoji - pio's output thread dies on UnicodeEncodeError (`proc.py` catches only IOError). Not fixed
  in 6.2.0 or develop (same class as platformio-core#5053). Workaround PYTHONUTF8=1; re-check on a PlatformIO update

### Future Considerations (Low Priority)

#### Platform Testing (waiting for hardware)

**Super Mini** — implemented, basic tested (WiFi, web, LEDs, UDP). Needs: UART devices, SBUS inverter, BLE testing.

**XIAO ESP32-S3** — implemented, basic tested (D1 UART + D2 USB with FC/MP). Needs: D3, RTS/CTS, SBUS, external antenna range, BLE testing.

- [ ] **CRSF RX inversion option for D1_CRSF_IN** (prerequisite for the JR bay test below)
  - **Hardware fact learned after v2.20.0**: the TX16S JR module bay outputs CRSF **inverted** — this isn't the TBS spec default (spec says CRSF is standard non-inverted UART), it's a radio-side wiring choice that we only discovered empirically after the CRSF role was already shipped. Most ELRS and standalone Crossfire TX modules stay non-inverted, so keeping non-inverted as the D1_CRSF_IN default remains correct — the invert must be an opt-in flag for the "CRSF via JR bay" (and any other inverted-wired) case
  - Our D1_CRSF_IN role is hardcoded non-inverted in `device_init.cpp:96`. The existing `uart1InvertRx` flag (v2.20.1) applies only to the generic D1_UART1 role, not to CRSF
  - Two implementation paths:
    - **Extend `uart1InvertRx` to cover D1_CRSF_IN too** — cleaner from a config standpoint (one flag, "invert RX on physical UART1"), applies uniformly across all D1 physical-UART roles. Checkbox becomes visible whenever a physical-UART role is selected on Device 1
    - **Add a separate `crsfInvertRx`** — role-scoped flag, tighter semantics but more boilerplate. Only worth it if D1_UART1 and D1_CRSF_IN might reasonably want different values simultaneously (unlikely — physical wiring is fixed per install)
  - Recommend the first path unless a use case for the second appears
- [ ] **Test CRSF input from TX16S JR bay** — ESP in TX module case, D1_CRSF_IN reads channels from radio, text output via BLE/UDP. Radio sends CRSF regardless of receiver link status. Blocked on the invert option above (JR bay wiring is inverted).
- [ ] **CRSF reverse channel (telemetry back to ELRS RX)** — claimed as "Bidirectional Bridge (Phase 3)" in v2.19.0 but NEVER worked: D1_CRSF_IN installs UART1 with tx buffer = 0, so `availableForWrite()` is permanently 0 — the read gating starved the reverse flows and the Uart1TxService ring could never drain (audit finding S4-005). The dead scaffolding (reverse flows, TX ring under CRSF_IN) was removed in 2.30.0-alpha; README no longer advertises the passthrough. To implement for real:
  - UART1 TX buffer for D1_CRSF_IN (~1 KB) + drop the Uart1TxService exemption for CRSF
  - Rework the `availableForWrite()==0` read gating in bridge_processing (pre-pipeline leftover)
  - Decide half-duplex handling (ELRS TX modules share one wire) vs full-duplex receivers
  - Hardware test with FC ↔ ESP ↔ ELRS RX bench (telemetry visible on the radio)

#### BLE Remaining Tasks

  - [ ] **LOW**: Check encryption before sending notifications (`desc.sec_state.encrypted`)
  - [ ] **CHECK FIRST on hardware (audit S5-036 item 8)**: the NUS characteristics require authenticated (MITM) access
    (`bluetooth_ble_gatt.c`: READ_ENC|READ_AUTHEN, WRITE_ENC|WRITE_AUTHEN) while pairing is Just Works (`sm_io_cap`
    NO_IO, `sm_mitm` 0) = encrypted but unauthenticated, so NimBLE may reject RX writes (phone -> bridge) with
    "Insufficient Authentication". Write to RX from a bonded phone and watch UART1 + ATT errors. Pairing area is
    sensitive (many iterations) - change only after this test

  **Reference**: BLE GATT SBUS (NUS + Just Works pairing + bond persistence + WiFi coexistence) — implemented.
  Heap: S3 ~60KB free (min ~38KB), MiniKit ~42KB free (min ~16KB). WiFi + BLE + UDP + WebServer work simultaneously.

#### MP Plugin Improvements

  - [ ] **MEDIUM**: MAVLink telemetry via BLE NUS (MP plugin)

    **Use case**: ESP connected to drone via UART (MAVLink), sends telemetry via BLE to laptop.
    Laptop keeps WiFi for internet (maps, remote access), BLE works in parallel.
    Alternative: DroneBridge and similar use external BLE→vCOM bridge — plugin is cleaner.
    ```
    [Drone] →UART→ [ESP32-S3 BLE] →BLE NUS→ [Laptop: MP plugin]
                                               ↕ WiFi (internet, maps)
    ```

    **Approach**: WinRT `ICommsSerial` in plugin, integration into standard MP dropdown

    **MP API (verified, public, accessible from plugin):**
    - `MissionPlanner.Comms.SerialPort.GetCustomPorts` — `public static Func<List<string>>`
      - Plugin adds BLE devices to port list (appear as "BLE_ESP-Bridge_XXXX")
    - `Host.MainForm.CustomPortList` — `public Dictionary<Regex, Func<string, string, ICommsSerial>>`
      - Plugin registers factory: regex `BLE_.*` → creates `BleNusSerial`
    - User selects BLE port in standard dropdown, clicks Connect — MP works as usual

    **Implementation:**
    - [ ] Class `BleNusSerial : Stream, ICommsSerial` (~200-300 lines)
      - WinRT BLE API (Windows.Devices.Bluetooth) — no external DLLs
      - MemoryStream buffer for incoming data (notification callback)
      - Read() with timeout (deadline pattern, like CommsBLE/UdpSerial)
      - Write() via NUS RX characteristic
      - Open()/Close() — BLE connect/disconnect
      - Thread-safe buffer (lock, notification callback vs MP read thread)
    - [ ] Registration in Init(): GetCustomPorts += GetBleNusPorts, CustomPortList.Add(...)
    - [ ] Device discovery: reuse GetPairedNusDevicesAsync() from current plugin
    - [ ] Handle disconnect (IsOpen=false, exception from Read)

    **Throughput:** BLE NUS MTU 256 → ~15-20 KB/s. MAVLink 57600 baud ≈ 5.7 KB/s — 3x headroom.

    **ESP side:** no changes needed — BLE NUS already implemented, MAVLink data transparent for NUS.

    **Reference**: MP has experimental CommsBLE (since 2020, SimpleBLE, not in releases, BUSL-1.1 license).
    Our approach — WinRT, no license restrictions, no external DLLs.
    MP API: MainV2.cs:522 (CustomPortList), CommsSerialPort.cs:312 (GetCustomPorts).

  - [ ] **LOW**: Auto-reset ESP from bootloader mode (if manual RST checkbox isn't enough)
    - When COM connected but no data for >3s, try RTS toggle (up to 3 attempts with 3s intervals)
    - Reset attempt counter on first valid data line
    - Only when RST checkbox is enabled
    - Complements existing manual RST-on-connect feature (v2.2.5+)

#### UART Improvements 🔵 LOW PRIORITY

- [ ] **Hardware Flow Control CTS/RTS detection**
  - Currently: if flow control enabled in config but CTS/RTS not physically connected, TX blocks waiting for CTS signal
  - Other devices often auto-detect and fall back to no flow control
  - Idea: check CTS pin state before enabling hardware flow control
    - Configure CTS as input with pull-up
    - If CTS stays HIGH (pull-up wins) → likely not connected → disable flow control
    - If CTS is LOW → assume device connected and holding CTS
  - Not 100% reliable (CTS LOW could mean "not connected but grounded" or "connected, wait")
  - Low priority: UI checkbox now works correctly, users can disable manually

- [ ] **TX line inversion (per-device)** 🟢 SMALL — mirror the existing RX inversion added in v2.20.1 for the TX direction. Enables full raw-passthrough of inverted UART protocols without going through a protocol-specific role.
  - **Scope**: any physical UART where our current RX invert applies. Start with Device 1 UART1 (matches the existing `uart1InvertRx` field), extend to Device 3 UART3 later if a use case appears
  - **Not for protocol roles** — CRSF / SBUS / etc. already handle their protocol-defined inversion internally; TX invert flag is meaningful only for raw UART roles (D1_UART1, D3_UART3)
  - **Not for USB** — the USB-CDC transport has no line-inversion concept
  - **Implementation** (mirrors [[uart1InvertRx]] from v2.20.1):
    - `Config.uart1InvertTx` bool field in `device_types.h` + load / save in `config.cpp` + GET / POST in `web_api.cpp`
    - In `device_init.cpp` D1_UART1 init: OR `UART_SIGNAL_TXD_INV` into the `uart_set_line_inverse()` mask alongside the existing RX flag
    - `Invert TX` checkbox next to `Invert RX` in UART Configuration (index.html + app.js state + TRACKED_FIELDS)
    - Log line includes ", TX inverted" suffix, same style as RX
  - Estimate: ~1 hour, mostly boilerplate along the existing RX-invert path

- [ ] **Half-duplex single-wire mode (per-device)** 🟡 MEDIUM-LARGE — one physical pin serves both TX and RX, direction toggled in software. Enables true single-wire bidirectional transports without splitting into two GPIOs.
  - **Use cases** (not exhaustive): CRSF / ELRS proper spec compliance (currently we run CRSF in full-duplex which only works with modified receivers), SmartAudio VTX control, DShot ESC telemetry, RS485-style single-line buses, any bidirectional protocol that shares a wire between two endpoints
  - **Scope**: per-device, offered as a checkbox on roles running on physical UARTs (D1_UART1, D1_CRSF_IN, D3_UART3, D3_SBUS_OUT etc.). For CRSF the flag could default to ON in a later iteration since the spec mandates single-wire, but leave it explicit for v1
  - **Not for USB** — half-duplex has no meaning on USB-CDC
  - **Config**: `Config.deviceNHalfDuplex` per-device bool (or a `line_mode` enum if we later add more line modes like RS485-with-DE-pin); orthogonal to the role selection
  - **Implementation outline** (this is an architectural change, not a one-line flag):
    1. **Pin binding**: at init, route the UART's TX and RX signals to the SAME GPIO through the GPIO matrix (`esp_rom_gpio_connect_out_signal` for TX + `esp_rom_gpio_connect_in_signal` for RX), and start the pad in `GPIO_MODE_INPUT` (hi-Z, line released)
    2. **Direction management** in the pipeline sender for that device:
       - Before writing bytes: switch pad to `GPIO_MODE_OUTPUT`, set drive capability to `GPIO_DRIVE_CAP_3` (single-wire buses are often shared with other pull-down sources, weak drive sags the HIGH level near the receiver's VIH threshold), reattach TX signal through the matrix (direction change detaches it)
       - Feed bytes to `uart_write_bytes()` as usual
       - After the last byte: `uart_wait_tx_done()` to drain the shift register, then `uart_flush_input()` to discard the echo the peripheral captured of our own TX, then switch pad back to `GPIO_MODE_INPUT` (release)
    3. **Line inversion** (if the protocol needs it, e.g. CRSF): keep RX invert on the peripheral (`uart_set_line_inverse(UART_SIGNAL_RXD_INV)`), apply TX invert through the GPIO matrix `inv_out` flag in `esp_rom_gpio_connect_out_signal(..., true, false)` when reattaching each burst. **Do not double-invert** by setting both — peripheral TXD invert + matrix invert cancel out
    4. **Gap detection**: a release-when-idle policy (e.g. no TX bytes for ~300 µs → release the pad). Tune per protocol — CRSF frames are compact, SmartAudio has different cadence
    5. **RX gating**: read RX only while the pad is released (hi-Z). While driving, RX bytes are our own echo — discard
    6. **Standard-UART fallback stays intact**: `halfDuplex == false` uses the current full-duplex code path unchanged, no regressions
  - **Not this**: ESP-IDF's `UART_MODE_RS485_HALF_DUPLEX` — it uses a separate DE (driver enable) pin, doesn't tri-state the actual TX pad. Not what we need for true single-wire
  - **Testing** is the hard part — half-duplex fails subtly: RX enable one bit too early captures the tail of our own TX as an echo frame; too late misses the first byte of the reply. Need real bidirectional hardware in the loop (CRSF RX + telemetry, or SmartAudio VTX + response)
  - **Do not ship blind** — hold until we have a concrete use case on hand with test hardware. Design the config field and pipeline hooks now so the feature can drop in later without touching unrelated code
  - Estimate: several days of implementation + a soak cycle with real hardware for tuning

- [ ] **Custom UART pin assignment for non-standard boards** 🔵 CONSIDERED — DEFERRED — let users run the bridge on boards whose free pins differ from our four supported layouts, without editing source files.
  - **Trigger**: a fork (`voltroninja-ux`, "cyd2usb") ran the bridge on a CYD (ESP32-2432S028R, plain WROOM-32) where almost every GPIO is taken by the display / touch / SD, so the only reachable UART header is the USB-serial pins GPIO1/GPIO3. They forced `UART1_TX_PIN`/`UART1_RX_PIN` via a hack prepended to `config.h` (before the include guard). CYD is MiniKit-class hardware, so the firmware itself runs fine — only the pin numbers differ.
  - **Decision (for now): do NOT implement.** Single data point, the forker solved it himself in 4 lines, and the project's config boundary is deliberately compile-time (board = build env). Revisit only if we notice this is NOT a one-off — i.e. several users land on boards our build envs don't cover.
  - **Why not a web UI knob**: pins currently live as `#define`s, not `Config` fields. Moving them to runtime config means LittleFS persistence + migration + a dropdown per device + **per-board GPIO validation** (strapping pins, SPI-flash pins GPIO6-11, input-only 34-39 on WROOM, pins already owned by display/SD on a given board). Without hard validation a normal user can brick their board from the browser (UART on a flash pin → won't boot) — and then it's our bug report. The ESP32 GPIO matrix routes UART to almost any pin, which makes an unvalidated dropdown *more* dangerous, not less. Too much infrastructure and risk for the current demand.
  - **If revisited, prefer the simpler path over web config**: an easily editable, out-of-source file that overrides pins at build time. Options, cheapest first:
    1. Make `UART1_TX_PIN`/`UART1_RX_PIN` (and peers) `#ifndef`-guarded in their defaults so `build_flags` `-D UART1_TX_PIN=...` cleanly wins — exactly what the fork's first commit did before it got hacked into `config.h`. Zero runtime cost, no bricking risk (whoever edits build flags is already building firmware).
    2. A dedicated user pin-override file (e.g. `pins_local.h` / an ini fragment) that is gitignored and included if present — convenient to edit, lives outside the tracked source, still resolved at compile time.
    3. A `cyd` (or generic) board env in `platformio.ini` — treats a custom board as a new env, consistent with the existing "board = compile-time" model.
  - Reference: fork commit `e007dc525` (the whole diff vs our main is +4 lines in `config.h`).
  - **Second data point: single-core boards** — fork `0xD34D` (commit `576bcbb`, on v2.19.0) added XIAO ESP32-C6 (single-core RISC-V, 160 MHz, no USB OTG): removed our multi-core `#error`, pinned every task to core 0, disabled Device 2 UART / Device 3 / USB Host / brownout tweak, RISC-V crash fields (`mcause`/`mtval`, no backtrace). Worked for the author with light use (web terminal); under load the WiFi/web tasks preempt the bridge on one core - never tested
  - **Direction (user, 2026-11-30): no official support, but buildable "at your own risk" without editing code.** One mechanism for custom pins and unsupported chips:
    - `[platformio] extra_configs = platformio_local*.ini` (glob: no file, nothing loaded) + gitignore it; a user adds their own env there (board, `-D UART1_TX_PIN=...`, LED/button pins) - nothing in the tracked source changes, a project update never overwrites it
    - pin `#define`s `#ifndef`-guarded (option 1 above) so `-D` wins
    - the multi-core `#error` stays, but is skipped with an explicit `-D ALLOW_UNSUPPORTED_BOARD` (so nobody builds for a single-core chip by accident); core numbers in `defines.h` fall back to 0 under `CONFIG_FREERTOS_UNICORE`
    - README: a short "Unsupported boards" note with an example env and the limits (no CI builds, no web flasher images, no testing; single core = lower throughput)

#### Memory Optimization (MiniKit) 🔵 LOW PRIORITY

  Current situation: ~35KB free heap with WiFi+BT+WebServer enabled

  - [ ] **Scenario A: WiFi only (D5_NONE)**
    - Release BT memory: `esp_bt_controller_mem_release(ESP_BT_MODE_CLASSIC_BT)` — frees ~30KB
    - Expected heap: ~65KB — sufficient for stable WiFi+UDP+WebServer
    - Use case: network telemetry without Bluetooth

  - [ ] **Scenario B: BT only (no network)**
    - Release WiFi memory: `esp_wifi_deinit()` + release — frees ~40KB
    - Expected heap: ~75KB — sufficient for stable BT operation
    - Use case: standalone BT serial adapter (SBUS text to phone)
    - WebServer only on quick reset for configuration

  - [ ] **Scenario C: Headless WiFi+UDP+BT**
    - Disable AsyncWebServer in normal operation — saves ~15-30KB runtime heap
    - Keep WiFi for UDP bridge, enable BT simultaneously
    - Expected heap: ~50-65KB
    - WebServer only on quick reset (for configuration)
    - mDNS still needed for quick reset discovery
    - Use case: full bridge functionality (UART↔UDP + UART↔BT)

  Implementation notes:
  - Memory release is one-way (cannot re-enable without reboot) — fits "save = reboot" model
  - Prefer runtime selection based on config (D5 role, D4 role) — avoid separate builds
  - Separate build configs only as last resort
  - Map file analysis: ESPAsyncWebServer ~109KB flash, web_api+web_interface ~97KB flash (static RAM minimal ~65 bytes)

  **Heap reference (MiniKit v2.18.12):**
  - WiFi+BT+WebServer: ~35KB free (BT stack takes ~40KB static)
  - BT only (no WiFi): ~70KB free
  - WiFi only (no BT in sdkconfig): ~76KB free

#### New Protocol Support 🔵 LOW PRIORITY

- [~] **CRSF Protocol** - RC channels and telemetry for ELRS/Crossfire systems
  - Phase 1-3: ✅ DONE (text/binary/bidirectional outputs via USB, UART3, UDP, BLE)
  - [ ] Test bidirectional CRSF with flight controller (Phase 3, telemetry back to ELRS RX)
  - [ ] Per-device filter UI (Phase 4, backend ready — UI currently sets all devices at once)
  - [ ] Telemetry extraction (Phase 4): structured data for web UI (battery, GPS, attitude)
  - [ ] VTX control via MSP-over-CRSF (Phase 5, requires bidirectional wiring)
  - Alternative: direct VTX protocols (SmartAudio by TBS, IRC Tramp by ImmersionRC) — low priority
  - **Reference**: [ExpressLRS crsf_protocol.h](https://github.com/ExpressLRS/ExpressLRS/blob/master/src/lib/CrsfProtocol/crsf_protocol.h), [CRSF wiki](https://github.com/crsf-wg/crsf/wiki), [TBS spec](https://github.com/tbs-fpv/tbs-crsf-spec)
- [ ] **MAVLink 2.1: 32-bit system IDs (SYSID32 / TARGET32)** 🔵 LOW - FUTURE, on demand
  - What: header extensions for more than 255 vehicles in one network (drone light shows; a 32-bit ID can be the vehicle's IPv4 address). RFC: mavlink/rfcs#20 (Tridgell, 2022). pymavlink generator since 2026-09-27 (`312df8c5`, mavlink/mavlink#2622), ArduPilot master since 2026-10-04 (ArduPilot#33734), PRs for MAVProxy / Mission Planner / QGC, PX4 mentions it
  - Backward compatible: the flags are set only when an ID is > 255, so normal networks send plain MAVLink 2 and the bridge is unaffected. A SYSID32 frame is dropped in MAVLink mode (unknown incompat flags; forwarding of unknown message IDs does not help, the header itself is not understood); RAW mode passes it
  - Our headers are generated with pymavlink v2.4.50 (2026-09-24), the last release before SYSID32, on purpose: newer generators widen `mavlink_message_t.sysid` to 32 bits
  - To support it: regenerate with a newer pymavlink; widen sysid in our code (`routing.mavlink.sysId`, MAVLink router tables, the parser's `lastSeq[256]` diagnostics indexed by sysid); take the wide target from TARGET32. Do it when ArduPilot ships it in a stable release and GCS support settles

- [ ] **MSP Protocol** (Betaflight/iNav) 🟡 MEDIUM PRIORITY
  - MSPv1 (`$M`) + MSPv2 (`$X`) frame parsing, CRC validation
  - Passive telemetry extraction from FC responses (no polling needed when GCS is connected)
  - Use cases beyond raw bridge:
    - RC Channel Monitor in web UI (MSP_RC msg 105, same as SBUS/CRSF/MAVLink)
    - Telemetry text output to USB/UDP/BLE (battery, GPS, attitude — like CRSF Text)
    - Arming state detection for LED indication
    - FC status in web UI (flight mode, CPU load, sensor flags)
    - VTX control (band/channel/power) — also available via MSP-over-CRSF (Phase 5)
  - Request-response protocol — FC doesn't push data, needs GCS polling or own polling timer
  - Implementation scope (MAVLink parity analysis):
    1. `MspParser` — MSPv1 + MSPv2 from scratch (two frame formats, two CRC algorithms)
    2. Protocol optimization mode — `MSP = 4` in enum, pipeline integration, web UI
    3. RC channels — MSP_RC (msg 105) → shared `RcChannelData`
    4. Statistics — valid/invalid frames, CRC errors, last activity in web UI
    5. No routing needed — MSP has no addressing (unlike MAVLink sysid/compid)
    6. Text telemetry output — optional, lower priority
  - Reference: [Betaflight MSP](https://betaflight.com/docs/development/API/MSP), [iNav MSP](https://github.com/iNavFlight/inav/wiki/MSP-V2)

#### System Reliability & Memory Management 🔵 LOW PRIORITY

- [ ] **Periodic Reboot System**
  - Configurable interval (12h, 24h, 48h, never)
  - Graceful shutdown with connection cleanup
  - Pre-reboot statistics logging

- [ ] **Emergency Memory Protection**
  - Critical threshold: 20KB (reboot after sustained low memory)
  - Warning threshold: 50KB (log warnings)
  - Heap fragmentation tracking

## Known Issues & Warnings

None open. (The MiniKit BLE note about the old pioarduino 3.3.5 pin was dropped in 2.30: on pioarduino 61.04.00 /
ESP-IDF 6.1.1 MiniKit BLE pairing and data pass on hardware.)


