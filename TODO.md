# TODO / Roadmap

## ACTIVE TASKS 🔄

### 2.30 beta: hardware checks still open 🟡

Everything else in 2.30 has been run on hardware; these have not (or only synthetically):
- [ ] **USB Host** on the `espressif/usb` component: connect, data both ways, re-plug, pipe recovery
- [x] **SBUS**: rate limits, UDP batching, text output after reload (MiniKit, D3 input -> UDP text)
  - [ ] Failover away from a failsafe source and UDP-input Timing Keeper - Wokwi/native only,
    on hardware when a second SBUS source is at hand
- [ ] **Upgrade from 2.20 with the web flasher** (new 4 MB flash layout) and **web OTA**
- [ ] **WebSocket terminal** under load with several clients; **config import** of a real export
- [ ] **NMEA with a real GNSS receiver** (so far ArduPilot's NMEA output and a load generator): TCP server, filters,
  jamming LED, Device 1 commands
- [ ] **MiniKit: `break:` command** - same UartDMA code and IDF call as S3, only the chip's UART block below IDF
  differs; low risk
- [ ] **MiniKit BT: SPP throughput / CPU** after going back from `-Os` to `-O2` (`ca1be21`)

Smaller leftovers from the platform step:
- [ ] S3 BLE memory: `BT_CTRL_BLE_MAX_ACT` 6 -> 2
- [ ] Flash-size trade-offs: `SBUS_MAVLINK_SUPPORT` (feature decision, measure its cost); debug envs have only
  130-170 KB margin (zero_ble_debug 91.5 %, minikit_bt_debug 93.3 %)

### 2.30.0-beta2 plan 🟢

- [x] **Custom pins for non-standard boards, step 1** (details: "Custom UART pin assignment" under UART Improvements):
  `extra_configs = platformio_local*.ini` (gitignored), `#ifndef`-guarded pin defines, `custom_sdkconfig_env`
  (a missing sdkconfig now stops the build), `examples/platformio_local.example.ini` (CYD), README "Unsupported
  Boards". The web UI shows the pins from `/api/config` (`pins`) and `CUSTOM_BOARD_NAME`. Checked: `cyd` and
  `zero_production` build, native `test_board_pins`, web UI tests
- [x] **R2D2 RC text format** (details: "R2D2 RC text format support" under Advanced Protocol Management):
  `rc_text_format.h` (no snprintf: CRSF formats every RC frame, up to 500 Hz), `config.rcTextFormat`
  (`protocol.rc_text_format`), SBUS via `SbusRouter::getRcTextFormat()`, web dropdown under the device table.
  Tests: native byte-for-byte vs the LUA line, rate limit on R2D2 lines (CRSF, USB, UDP), config, web UI.
  Hardware: SBUS input (MiniKit D3) -> UDP text in R2D2 -> RC-Connector, rates 10/50/70 Hz, switch back to
  ESP-Bridge. CRSF input -> R2D2 shares the formatter, checked by native tests only. The MP
  plugin (`RcOverride_v2_BLE.cs`) detects both formats, not run with R2D2 from the ESP yet
- [x] **TX line inversion** (`uart1InvertTx`, `uart.invert_tx`, one `uart_set_line_inverse()` mask with RX;
  tests: config round-trip, web load/save). Hardware loopback on S3 Zero (jumper D1 TX -> D1 RX, Terminal):
  no invert -> text back intact; TX invert only -> nothing received (line idles low, framing errors);
  TX + RX invert -> intact again

### 2.30.0-beta3 plan 🟢

- [ ] **USB Host hardware check** (if the setup is at hand; see the hardware checks above): external 5V, flight
  controller on USB, jumper D1 TX -> D1 RX returns its data, Device 1/2 counters show both directions
- [ ] **AP mode: connected clients** (preliminary; details: "Show connected clients info in AP mode" under Web
  Interface Improvements): number of stations and their IPs (`esp_wifi_ap_get_sta_list` + the DHCP server's
  leases) in System Status. Check: connect a phone and a laptop to the bridge's AP

### FUTURE PROTOCOLS & FEATURES 🔵

#### Web Interface Improvements

- [ ] **Show connected clients info in AP mode**
  - Number of connected stations
  - List of client IP addresses
  - IP of current web interface user

- [ ] **Dynamic UDP connect button in terminal window** 🔵 LOW — add a small connect widget near the terminal (target IP + port fields, connect/disconnect toggle) that opens a UDP session on the fly without touching the persistent Device 4 config. Useful for quick one-off inspection sessions.

- No status/logs polling -> WebSocket migration (decided 2026-12-05): polling (status / logs every 5 s, RC monitor
  every 0.5 s while open) causes no problems, and on MiniKit a persistent WebSocket per open tab costs more heap
  than a short request every 5 s. If real-time data is ever needed (RC monitor, telemetry), move only that feature.

#### Network Improvements

- [ ] **UDP MTU setting in the web UI** 🔵 LOW - only if users ask: the default is 1200 since 2.30 (safe under
  tunnels, RFC 8085); a Device 4 "UDP MTU" field (512-1472) would let pure-LAN setups go back to 1400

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

- [x] **R2D2 RC text format support** — wire-compatibility with EdgeTX LUA scripts (Apachi Team)

  **Implemented in 2.30.0-beta2** (see the beta2 plan at the top), checked on hardware over SBUS. The notes below are the
  original design.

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
  - [x] New `rc_text_format.h` with two formatters over `us[16]`:
    - `formatEspBridge(us[16], buf)` → "RC ..." (current behavior)
    - `formatR2D2(us[16], buf)` → "$..." (24 fields, last 8 = 0, trailing comma)
  - [x] Switch in `sbus_text.h::sbusFrameToText` and `crsf_parser.h::formatRcChannels` based on global flag
  - [x] `Config.rcTextFormat` field + load/save/migration in `config.cpp` (default ESP_BRIDGE)
  - [x] Web UI: single dropdown "RC Text Format: ESP-Bridge | R2D2" near Protocol Optimization
  - [x] `help.html` — describe both formats and when to pick each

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

#### Testing Without Hardware

Tier 1 and Tier 2 are in place: `pio test -e native` (host unit tests, Unity), `python test/wokwi/run_all.py`
(MiniKit boot / data scenarios in Wokwi), `node --test test/webui/*.test.js` (web UI store logic).

- No Tier 3 (QEMU in CI, decided 2026-12-05): it emulates neither WiFi nor BT nor USB, where the bugs are; boot
  and logic are covered by Wokwi and the native tests.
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
- [ ] **NMEA TCP: ride out longer WiFi stalls** 🔵 LOW - only if needed. The sender queues one packet per sentence
  (48 on S3 / 32 on MiniKit, ~0.3 / 0.2 s at 150 sentences/s, capped by the 128 B / 64 B packet pools). A byte
  ring with whole-sentence writes (as PR #4's 8 KB SpscRing: ~110 sentences, ~0.7 s) holds more per KB
- [ ] **Device 1 commands, later if needed**: a `"checksum"` field for `hex:` commands (UBX Fletcher, CRSF CRC8 -
  today refused with a clear error), targets other than `device1` (Device 2/3 UART), a per-command confirm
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

  **Reference**: BLE GATT NUS + Just Works pairing + bond persistence + WiFi coexistence - implemented; client
  writes work since 2.30 (encryption required, no MITM). Current heap figures: `/api/heap` and the 2.30 CHANGELOG.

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

- [x] **TX line inversion (per-device)** 🟢 SMALL — Device 1 done in 2.30.0-beta2 (Device 3 only if a use case
  appears). Mirror the existing RX inversion added in v2.20.1 for the TX direction. Enables full raw-passthrough of inverted UART protocols without going through a protocol-specific role.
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
  - **Step 1 (beta2) - done**: custom pins only - see "2.30.0-beta2 plan" at the top
  - [ ] **Step 2 - other chips (single-core, RISC-V: C3 / C6 ...), later**. No support promised: the goal is that
    someone can experiment without forking. What it takes, from fork `0xD34D` (`576bcbb`, XIAO ESP32-C6 on v2.19.0)
    and our code:
    - `#error` for `CONFIG_FREERTOS_UNICORE` skipped only with an explicit `-D ALLOW_UNSUPPORTED_BOARD`
    - core numbers fall back to 0 on one core: `UART_TASK_CORE`, `UART_DMA_TASK_CORE`, `WEB_TASK_CORE`
      (`defines.h`), `USB_HOST_TASK_CORE` (`usb_host.h`)
    - crash log: `crashlog.cpp` reads Xtensa fields of the core dump summary (`ex_info.exc_cause`, the
      backtrace); RISC-V has `mcause` / `mtval` and no backtrace - needs an `#if` per architecture or the panic
      details compiled out (otherwise it does not compile). The web page's addr2line hint names Xtensa tools
    - sdkconfig: the user brings their own `sdkconfig.<env>.defaults` (ours pin NimBLE to core 1, which is invalid
      on one core)
    - features the chip lacks: no USB OTG on C3/C6 (D2 USB only through USB-Serial/JTAG, no USB Host), no Classic
      BT (MiniKit SPP code), fewer UARTs (D3 may be missing), no PSRAM on most - the env must leave those off
    - README: one core = the web / WiFi tasks preempt the bridge, lower throughput; never tested by us

#### Memory Optimization (MiniKit) 🔵 LOW PRIORITY

  Done in 2.30: with Device 5 off (and in the temporary AP on MiniKit BT) all Bluetooth memory is released
  (~118-124 KB free idle); MiniKit BLE runs WiFi + BLE + the web page at ~48 KB free idle. Further options:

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

#### New Protocol Support 🔵 LOW PRIORITY

- [~] **CRSF Protocol** - RC channels and telemetry for ELRS/Crossfire systems
  - Phase 1-2: ✅ DONE (text / binary outputs via USB, UART3, UDP, BLE)
  - [ ] Phase 3, telemetry back to the ELRS RX: never worked - see "CRSF reverse channel" under Platform Testing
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


