/**
 * ESP32 UART Bridge - Alpine.js Application
 *
 * Stores:
 * - app: static configuration, device roles, board info
 * - status: runtime data (uptime, stats, traffic) - polled every 5s
 * - sbus: SBUS routing state - polled every 5s if SBUS active
 */

// Default SBUS text output rate (Hz) - string for x-model compatibility
const DEFAULT_OUT_RATE = '50';

// Fields tracked for dirty checking (used in isDirty and _takeSnapshot)
const TRACKED_FIELDS = [
    'device1Role', 'device2Role', 'device3Role', 'device4Role', 'device5Role',
    'baudrate', 'databits', 'parity', 'stopbits', 'flowcontrol', 'uart1InvertRx', 'uart1InvertTx', 'ledSwapRG', 'gnssJammingLed', 'uartCmdsCard',
    'wifiMode', 'ssid', 'password', 'wifiApMode', 'wifiTxPower', 'wifiApChannel', 'mdnsHostname',
    'wifiNetwork0Ssid', 'wifiNetwork0Pass', 'wifiNetwork1Ssid', 'wifiNetwork1Pass',
    'wifiNetwork2Ssid', 'wifiNetwork2Pass', 'wifiNetwork3Ssid', 'wifiNetwork3Pass',
    'wifiNetwork4Ssid', 'wifiNetwork4Pass',
    'wifiNetwork0Hidden', 'wifiNetwork1Hidden', 'wifiNetwork2Hidden', 'wifiNetwork3Hidden', 'wifiNetwork4Hidden',
    'protocolOptimization', 'mavlinkRouting', 'nmeaUsbInputFilter', 'nmeaTcpInputFilter', 'sbusTimingKeeper', 'rcTextFormat',
    'device4TargetIP', 'device4TargetPort', 'device4SbusFormat',
    'device4AutoBroadcast', 'device4UdpTimeout', 'udpBatching',
    'device2OutRate', 'device3OutRate', 'device4OutRate', 'btSendRate', 'crsfFilter',
    'logLevelWeb', 'logLevelUart', 'logLevelNetwork',
    'usbMode'
];

document.addEventListener('alpine:init', () => {

    // =========================================================================
    // APP STORE - Static configuration (loaded once on init)
    // =========================================================================
    Alpine.store('app', {
        // Loading state
        loading: true,
        error: null,

        // Board info (static)
        boardType: '',
        customBoardName: '',     // set only by a custom board env (CUSTOM_BOARD_NAME)
        // UART pins reported by the firmware; S3-Zero values until /api/config loads
        pins: { d1Rx: 4, d1Tx: 5, d2Rx: 8, d2Tx: 9, d3Rx: 11, d3Tx: 12 },
        version: '',
        arduinoVersion: '',
        idfVersion: '',
        oldFlashLayout: false,   // 1600 KB app slots: reflash over USB for the current layout
        deviceName: '',
        usbHostSupported: false,
        uart2Available: true,
        sbusMavlinkEnabled: false,
        btSupported: false,
        bleSupported: false,

        // Device roles (from saved config)
        device1Role: '0',
        device2Role: '0',
        device3Role: '0',
        device4Role: '0',
        device5Role: '0',

        // Device 4 extended config
        device4TargetIP: '',
        _d4RolePrev: '0',  // Device 4 role before the user's last change (port/IP defaults)
        device4TargetPort: '14550',
        device4SbusFormat: '0',
        device4AutoBroadcast: false,
        device4UdpTimeout: '1000',
        udpBatching: true,

        // USB mode (Device 2 USB role)
        usbMode: 'device',

        // UART config (strings for x-model select compatibility)
        baudrate: '115200',
        databits: '8',
        parity: 'N',
        stopbits: '1',
        flowcontrol: false,  // Boolean for checkbox
        uart1InvertRx: false, // Hardware-invert D1 RX line (D1_UART1 role only)
        uart1InvertTx: false, // Hardware-invert D1 TX line (D1_UART1 role only)
        ledSwapRG: false,     // RGB LED: swap red/green (GRB-wired WS2812)
        gnssJammingLed: false, // RGB LED shows the GNSS jamming status (NMEA)
        uartCmdsCard: false,   // Device 1 command buttons card on the main page
        rgbLed: false,        // Board has an RGB LED (from /api/config)
        _customBaudrate: false,  // User selected "Custom" in baudrate dropdown

        // WiFi config
        wifiMode: '0',
        ssid: '',
        password: '',
        wifiApMode: '',    // Loaded from API
        wifiTxPower: '',   // Loaded from API
        wifiApChannel: '',
        mdnsHostname: '',
        defaultHostname: '',  // MAC-based hostname (read-only, from API)

        // WiFi client networks (5 slots: primary + 4 additional)
        wifiNetwork0Ssid: '',
        wifiNetwork0Pass: '',
        wifiNetwork1Ssid: '',
        wifiNetwork1Pass: '',
        wifiNetwork2Ssid: '',
        wifiNetwork2Pass: '',
        wifiNetwork3Ssid: '',
        wifiNetwork3Pass: '',
        wifiNetwork4Ssid: '',
        wifiNetwork4Pass: '',
        wifiNetwork0Hidden: false,
        wifiNetwork1Hidden: false,
        wifiNetwork2Hidden: false,
        wifiNetwork3Hidden: false,
        wifiNetwork4Hidden: false,

        // Protocol
        protocolOptimization: '0',
        mavlinkRouting: false,
        nmeaUsbInputFilter: true,
        nmeaTcpInputFilter: true,
        terminalAnsi: false,
        sbusTimingKeeper: false,
        rcTextFormat: '0',       // RC text outputs: '0' ESP-Bridge, '1' R2D2

        // Log levels (-1=OFF, 0=ERROR, 1=WARNING, 2=INFO, 3=DEBUG)
        logLevelWeb: '1',
        logLevelUart: '1',
        logLevelNetwork: '-1',

        // Text output rates (Hz, 10-70)
        device2OutRate: DEFAULT_OUT_RATE,
        device3OutRate: DEFAULT_OUT_RATE,
        device4OutRate: DEFAULT_OUT_RATE,
        btSendRate: DEFAULT_OUT_RATE,

        // CRSF text filter (bitmask, 0x3F = all)
        crsfFilter: 63,

        // UI state
        logDisplayCount: 30,

        // Original values snapshot for dirty checking
        _original: null,

        // Computed: is form dirty (has unsaved changes)
        get isDirty() {
            if (!this._original) return false;
            return TRACKED_FIELDS.some(f => this[f] !== this._original[f]);
        },

        // Computed: is any SBUS role active on D1/D2/D3 only
        // Used for Device 4/5 options to avoid circular dependency
        get _isSbusActiveOnD1D2D3() {
            return this.device1Role === '1' ||           // D1_SBUS_IN
                   this.device2Role === '3' ||           // D2_SBUS_IN
                   this.device2Role === '4' ||           // D2_SBUS_OUT
                   this.device2Role === '5' ||           // D2_USB_SBUS_TEXT
                   this.device3Role === '4' ||           // D3_SBUS_IN
                   this.device3Role?.startsWith('5');    // D3_SBUS_OUT (5, 5_0, 5_1)
        },

        // Computed: is any SBUS role active (all devices)
        get isSbusActive() {
            return this._isSbusActiveOnD1D2D3 ||
                   this.device4Role?.startsWith('3') ||  // D4_SBUS_UDP_TX
                   this.device4Role === '4' ||           // D4_SBUS_UDP_RX
                   this.device5Role === '2';             // D5_BT_SBUS_TEXT
        },

        // Computed: is CRSF/ELRS active on Device 1
        get isCrsfActive() {
            return this.device1Role === '2';  // D1_CRSF_IN
        },

        // Computed: show CRSF filter (CRSF active + at least one text output)
        get showCrsfFilter() {
            if (!this.isCrsfActive) return false;
            return this.device2Role === '7' ||   // D2_USB_CRSF_TEXT
                   this.device4Role === '5' ||   // D4_CRSF_TEXT
                   this.device5Role === '3';     // D5_BT_CRSF_TEXT
        },

        // CRSF filter helpers
        crsfFilterHas(bit) { return (this.crsfFilter & bit) !== 0; },
        crsfFilterToggle(bit) {
            this.crsfFilter = this.crsfFilter ^ bit;
        },
        crsfFilterAll() { this.crsfFilter = 63; },
        crsfFilterNone() { this.crsfFilter = 0; },

        // Computed: is RC input active (SBUS or CRSF on Device 1)
        get isRcActive() {
            return this.device1Role === '1' || this.device1Role === '2' || this.protocolOptimization === '1';  // D1_SBUS_IN or D1_CRSF_IN or MAVLink
        },

        // Computed: has SBUS input
        get hasSbusInput() {
            return this.device1Role === '1' ||           // D1_SBUS_IN
                   this.device2Role === '3' ||           // D2_SBUS_IN
                   this.device3Role === '4' ||           // D3_SBUS_IN
                   this.device4Role === '4';             // D4_SBUS_UDP_RX
        },

        // Computed: has SBUS output
        get hasSbusOutput() {
            return this.device2Role === '4' ||           // D2_SBUS_OUT
                   this.device2Role === '5' ||           // D2_USB_SBUS_TEXT
                   this.device3Role?.startsWith('5') ||  // D3_SBUS_OUT
                   this.device4Role?.startsWith('3') ||  // D4_SBUS_UDP_TX
                   this.device5Role === '2';             // D5_BT_SBUS_TEXT
        },

        // Computed: show SBUS config warning
        get showSbusWarning() {
            return this.hasSbusOutput && !this.hasSbusInput;
        },

        // Computed: has UART devices (for UART config visibility)
        get hasUartDevices() {
            // D1: UART is role 0
            // D2: UART2 is role 1
            // D3: UART3 Mirror (1) and Bridge (2) use these settings; Logger runs at a fixed 115200
            return this.device1Role === '0' ||
                   this.device2Role === '1' ||
                   this.device3Role === '1' ||
                   this.device3Role === '2';
        },

        // Computed: is current baudrate a custom (non-standard) value
        get baudrateIsCustom() {
            return this._customBaudrate ||
                !['9600','19200','38400','57600','115200','230400','460800','921600'].includes(String(this.baudrate));
        },

        // Computed: show Device 4 network config
        get showDevice4Network() {
            return this.device4Role !== '0';  // Any role except disabled
        },

        // Message for a reboot after which the device comes up WITHOUT WiFi, or null
        // if WiFi will be up (then the normal reconnect flow applies). Mirrors the boot
        // order in main.cpp detectWiFiMode(): MiniKit Classic BT with Device 5 enabled
        // skips WiFi; otherwise 'At Boot: Disabled' means no WiFi until the button.
        // fromSaved = true uses the stored config (firmware update keeps it), false the
        // form values about to be saved
        noWifiAfterRebootMessage(fromSaved) {
            const src = (fromSaved && this._original) ? this._original : this;
            const reopen = this.boardType.startsWith('minikit')
                ? 'Triple RESET opens a temporary AP'
                : 'Triple-click BOOT opens a temporary network';
            if (this.btSupported && src.device5Role !== '0') {
                return `WiFi stays off while Bluetooth (Device 5) is enabled. ${reopen} to reach the web interface.`;
            }
            if (src.wifiApMode === '0') {
                return `WiFi is off at boot (At Boot: Disabled). ${reopen} to reach the web interface.`;
            }
            return null;
        },

        // Computed: is MiniKit board (any variant)
        get isMiniKit() {
            return this.boardType.startsWith('minikit');  // minikit, minikit_bt, minikit_ble
        },

        // Computed: show Device 5 row (BT Classic or BLE enabled)
        get showDevice5() {
            return this.btSupported || this.bleSupported;
        },

        // Computed: show Auto Broadcast checkbox (Client mode + TX role)
        get showAutoBroadcast() {
            const baseRole = this.device4Role?.split('_')[0];
            return this.wifiMode === '1' && (baseRole === '1' || baseRole === '3');
        },

        // Computed: show USB Mode block (Device 2 is USB)
        get showUsbModeBlock() {
            return this.device2Role === '2';
        },

        // Computed: show RC Text Format (an SBUS or CRSF RC text output is configured)
        get showRcTextFormat() {
            const sbusText = this.device2Role === '5' ||        // D2_USB_SBUS_TEXT
                             this.device3Role === '5_1' ||      // D3_SBUS_OUT, text
                             this.device4Role === '3_1' ||      // D4_SBUS_UDP_TX, text
                             this.device5Role === '2';          // D5_BT_SBUS_TEXT
            const crsfText = this.isCrsfActive && (
                             this.device2Role === '7' ||        // D2_USB_CRSF_TEXT
                             this.device4Role === '5' ||        // D4_CRSF_TEXT
                             this.device5Role === '3');         // D5_BT_CRSF_TEXT
            return sbusText || crsfText;
        },

        // Computed: show SBUS Timing Keeper (Device 4 is SBUS UDP RX)
        get showSbusTimingKeeper() {
            return this.device4Role === '4';
        },

        // Computed: show MAVLink Routing section
        get showMavlinkRouting() {
            return this.protocolOptimization === '1' && !this.isSbusActive;
        },

        // Computed: show NMEA USB input filter option (NMEA protocol + Device 2 = USB)
        get showNmeaUsbFilter() {
            return this.protocolOptimization === '5' && this.device2Role === '2';
        },

        // Computed: show NMEA TCP input filter option (NMEA TCP server role)
        get showNmeaTcpFilter() {
            return this.protocolOptimization === '5' && this.device4Role === '6';
        },

        // Computed: is Terminal protocol active
        get isTerminalActive() {
            return this.protocolOptimization === '4';
        },

        // Terminal WebSocket & xterm.js
        _termWs: null,
        _termWanted: false,  // Terminal section open: reconnect after a drop only while set
        _termLines: [],
        _termPartial: '',
        _termMaxLines: 200,
        _termMaxLineLen: 2000,  // A line with no LF is wrapped here, so the view stays bounded
        _xterm: null,
        _fitAddon: null,
        _resizeObserver: null,
        _xtermLoaded: false,
        _xtermOnDataDispose: null,
        termFullscreen: false,
        termInputEnabled: false,
        termCsiFilter: true,
        termHexMode: false,      // Show incoming bytes as hexdump instead of text
        _hexPartial: null,       // Accumulator for incomplete 16-byte row (Uint8Array)

        // Binary recording (sniffer mode): capture raw WS binary stream into a .bin file.
        // Client-side only — chunks accumulate in RAM until user stops or a safety limit trips.
        // Event-driven via ws.onmessage (not setInterval) so a hidden/minimised tab keeps
        // recording without loss; only the UI timer is throttled in background, that's cosmetic.
        recording: false,
        recChunks: [],           // Array of Uint8Array, one per WS binary message
        recBytes: 0,             // Total captured bytes (matches Blob size at save time)
        recStartMs: 0,           // Date.now() at recording start, for elapsed time display
        recTimer: null,          // setInterval handle for UI tick (1 Hz)
        recTimeStr: '00:00',     // MM:SS display for the toolbar
        _REC_SIZE_HARD: 50 * 1024 * 1024,   // 50 MB — hard stop + auto-save
        _REC_SIZE_WARN: 25 * 1024 * 1024,   // 25 MB — orange badge in the toolbar
        _REC_TIME_HARD: 3600 * 1000,        // 1 hour — hard stop for slow-trickle UART where size never reaches limit

        // /ws/terminal exists only while the SAVED protocol is Terminal
        get termEndpointAvailable() {
            return this._original?.protocolOptimization === '4';
        },

        termConnect() {
            this._termWanted = true;
            // _termWs is set at creation, so a socket still connecting also blocks a second one
            if (this._termWs || !this.termEndpointAvailable) return;
            const proto = location.protocol === 'https:' ? 'wss:' : 'ws:';
            const ws = new WebSocket(`${proto}//${location.host}/ws/terminal`);
            this._termWs = ws;
            ws.binaryType = 'arraybuffer';
            ws.onmessage = (e) => {
                // Binary recording tap: capture raw bytes into chunks array before any
                // formatting — recording is independent of visual mode (text / hex / ANSI).
                // WS message events aren't subject to background-tab throttling.
                if (this.recording && e.data instanceof ArrayBuffer) {
                    this._recPushChunk(e.data);
                }
                // Hex view: format raw bytes as hexdump (XX XX XX ...  |ascii|)
                // Bypasses text decoding entirely — shows exact wire bytes.
                if (this.termHexMode && e.data instanceof ArrayBuffer) {
                    // Hex mode always renders through <pre>/_termLines regardless
                    // of ANSI toggle — xterm.js can't handle the 5x throughput of
                    // hexdump text (200+ KB/s at 40 KB/s UART input) and stalls.
                    const hex = this._formatHex(new Uint8Array(e.data));
                    if (!hex) return;
                    const lines = hex.split('\r\n');
                    for (const line of lines) {
                        if (line.length > 0) this._termLines.push(line);
                    }
                    while (this._termLines.length > this._termMaxLines) {
                        this._termLines.shift();
                    }
                    return;
                }
                const text = (e.data instanceof ArrayBuffer)
                    ? new TextDecoder('utf-8', { fatal: false }).decode(e.data)
                    : e.data;
                // Write to BOTH containers so data survives async xterm init
                // and ANSI on↔off toggles without gaps (v2.20.1 attempted to write
                // only to the visible one for perf — but that hid data in ANSI mode
                // when xterm was mid-init or when the dispose/reinit race left the
                // reference stale).
                if (this._termPartial && this._termLines.length > 0 &&
                    this._termLines[this._termLines.length - 1] === this._termPartial) {
                    this._termLines.pop();
                }
                const lines = text.split('\n');
                for (let i = 0; i < lines.length; i++) {
                    if (i === 0 && this._termPartial) {
                        this._termPartial += lines[i];
                        if (lines.length > 1) {
                            if (this._termPartial.length > 0) this._termLines.push(this._termPartial);
                            this._termPartial = '';
                        }
                    } else if (i < lines.length - 1) {
                        if (lines[i].length > 0) this._termLines.push(lines[i]);
                    } else {
                        this._termPartial = lines[i];
                    }
                }
                // Data without LF (CR-only endings, progress output, binary as text)
                // would grow one line forever: wrap it into finished lines
                while (this._termPartial.length > this._termMaxLineLen) {
                    this._termLines.push(this._termPartial.slice(0, this._termMaxLineLen));
                    this._termPartial = this._termPartial.slice(this._termMaxLineLen);
                }
                if (this._termPartial) {
                    this._termLines.push(this._termPartial);
                }
                while (this._termLines.length > this._termMaxLines) {
                    this._termLines.shift();
                }
                if (this._xterm) this._xterm.write(text);
            };
            ws.onclose = () => {
                // A socket replaced or closed on purpose must not reconnect
                if (this._termWs !== ws) return;
                this._termWs = null;
                // Auto-reconnect after 2 seconds while the section is still open
                if (this._termWanted) {
                    setTimeout(() => { if (this._termWanted) this.termConnect(); }, 2000);
                }
            };
            ws.onerror = () => {};
        },

        termDisconnect() {
            this._termWanted = false;
            if (this._termWs) {
                const ws = this._termWs;
                this._termWs = null;  // Before close(): its onclose then sees a stale socket
                ws.close();
            }
        },

        async termClear() {
            // Drop server-side ring buffer first, so reconnects/new clients won't replay old data
            try { await fetch('/terminal_clear', { method: 'POST' }); } catch(e) {}
            this._termLines = [];
            if (this._xterm) this._xterm.reset();
        },

        termToggleInput() {
            this.termInputEnabled = !this.termInputEnabled;
            if (this._xterm) {
                this._xterm.options.disableStdin = !this.termInputEnabled;
                if (this.termInputEnabled) {
                    this._xterm.options.cursorBlink = true;
                    // Register onData handler to send keystrokes via WebSocket
                    if (!this._xtermOnDataDispose) {
                        this._xtermOnDataDispose = this._xterm.onData(data => {
                            // CSI cursor position report filter (ESC[n;mR) — disabled, not needed with raw parser
                            // if (this.termCsiFilter && /^\x1b\[\d+;\d+R$/.test(data)) return;
                            if (this._termWs && this._termWs.readyState === 1) {
                                this._termWs.send(data);
                            }
                        });
                    }
                    this._xterm.focus();
                } else {
                    this._xterm.options.cursorBlink = false;
                    if (this._xtermOnDataDispose) {
                        this._xtermOnDataDispose.dispose();
                        this._xtermOnDataDispose = null;
                    }
                }
            }
        },

        termCopy() {
            let text;
            if (this._xterm && this.terminalAnsi && !this.termHexMode) {
                this._xterm.selectAll();
                text = this._xterm.getSelection();
                this._xterm.clearSelection();
            } else {
                text = this._termLines.join('\n');
            }
            // selectAll() picks up empty lines past actual content — trim trailing whitespace
            Utils.copyText(text.replace(/\s+$/, ''));
        },

        termToggleAnsi() {
            this.terminalAnsi = !this.terminalAnsi;
            if (this.terminalAnsi) this._termFitDelayed();
        },

        termToggleHex() {
            this.termHexMode = !this.termHexMode;
            this._hexPartial = null;
            // Reset xterm on mode switch to avoid mixing text/hex output
            if (this._xterm) this._xterm.reset();
            this._termLines = [];
        },

        // Format bytes as hexdump: "C8 18 16 E0  03 5F E8 03  ...  |ascii|"
        // Uses _hexPartial to carry incomplete 16-byte rows across WS chunks
        _formatHex(bytes) {
            let buf;
            if (this._hexPartial && this._hexPartial.length > 0) {
                buf = new Uint8Array(this._hexPartial.length + bytes.length);
                buf.set(this._hexPartial);
                buf.set(bytes, this._hexPartial.length);
            } else {
                buf = bytes;
            }
            const fullRows = Math.floor(buf.length / 16);
            let out = '';
            for (let i = 0; i < fullRows; i++) {
                const base = i * 16;
                let hexPart = '';
                let ascPart = '';
                for (let j = 0; j < 16; j++) {
                    const c = buf[base + j];
                    hexPart += c.toString(16).padStart(2, '0').toUpperCase() + ' ';
                    ascPart += (c >= 0x20 && c < 0x7f) ? String.fromCharCode(c) : '.';
                    if (j === 7) hexPart += ' ';
                }
                out += hexPart + ' |' + ascPart + '|\r\n';
            }
            const remaining = buf.length - fullRows * 16;
            this._hexPartial = remaining > 0 ? buf.slice(fullRows * 16) : null;
            return out;
        },

        // Toggle binary recording of the raw WS stream. Start: reset chunks + timer.
        // Stop: build a Blob from chunks, download as .bin, clean up.
        termToggleRecord() {
            if (this.recording) {
                this._saveRecording('user');
            } else {
                this.recChunks = [];
                this.recBytes = 0;
                this.recStartMs = Date.now();
                this.recTimeStr = '00:00';
                this.recording = true;
                this.recTimer = setInterval(() => this._recTick(), 1000);
            }
        },

        // Append one WS binary message to the recording buffer, check the size limit.
        // The Uint8Array view over the incoming ArrayBuffer is safe to keep — WS delivers
        // a fresh buffer per message and no one else holds a reference.
        _recPushChunk(arrayBuffer) {
            const bytes = new Uint8Array(arrayBuffer);
            this.recChunks.push(bytes);
            this.recBytes += bytes.length;
            if (this.recBytes >= this._REC_SIZE_HARD) {
                this._saveRecording('size');
            }
        },

        // 1 Hz UI tick — updates the MM:SS display and enforces the time limit.
        // Throttled in background tabs (up to ~1/min), but that only stales the display;
        // the recording itself keeps going via WS events, and size limit still trips.
        _recTick() {
            const elapsedMs = Date.now() - this.recStartMs;
            const s = Math.floor(elapsedMs / 1000);
            this.recTimeStr = String(Math.floor(s / 60)).padStart(2, '0') + ':' +
                              String(s % 60).padStart(2, '0');
            if (elapsedMs >= this._REC_TIME_HARD) {
                this._saveRecording('time');
            }
        },

        // Finalize recording: build Blob → trigger download → reset state.
        // Reason: 'user' | 'size' | 'time'. Auto-stop reasons show a notification.
        _saveRecording(reason) {
            if (!this.recording) return;
            this.recording = false;
            if (this.recTimer) {
                clearInterval(this.recTimer);
                this.recTimer = null;
            }
            if (this.recChunks.length > 0) {
                // Chromium-based browsers prompt "Insecure download blocked" on HTTP pages
                // for .bin / octet-stream downloads — that's browser policy, not something
                // we can bypass in code without semantic lies (fake MIME / extension).
                // User workarounds are documented in help.html: click Keep in the prompt,
                // toggle chrome://flags/#insecure-downloads-warning, or use Firefox.
                const blob = new Blob(this.recChunks, { type: 'application/octet-stream' });
                const url = URL.createObjectURL(blob);
                const a = document.createElement('a');
                a.href = url;
                a.download = 'terminal_' + new Date().toISOString().replace(/[:.]/g, '-') + '.bin';
                document.body.appendChild(a);
                a.click();
                a.remove();
                setTimeout(() => URL.revokeObjectURL(url), 1500);
            }
            this.recChunks = [];
            this.recBytes = 0;
            if (reason === 'size' || reason === 'time') {
                const msg = reason === 'size'
                    ? 'Recording auto-stopped: 50 MB size limit reached'
                    : 'Recording auto-stopped: 1 hour time limit reached';
                this._recShowToast(msg);
            }
        },

        // Transient toast notification for auto-stop events (orange to signal warning).
        // Kept local to recording — the terminal's toolbar is where the user is looking.
        _recShowToast(message) {
            const el = document.createElement('div');
            el.textContent = message;
            el.style.cssText = 'position: fixed; top: 20px; right: 20px; background: #e5c07b; color: #1e1e1e; padding: 12px 20px; border-radius: 4px; z-index: 10000; font-size: 14px; box-shadow: 0 2px 8px rgba(0,0,0,0.2);';
            document.body.appendChild(el);
            setTimeout(() => {
                el.style.opacity = '0';
                el.style.transition = 'opacity 0.3s';
                setTimeout(() => document.body.removeChild(el), 300);
            }, 3500);
        },

        // Format bytes as "X.X MB" / "X.X KB" for the toolbar display.
        _recFmtSize(bytes) {
            if (bytes < 1024) return bytes + ' B';
            if (bytes < 1024 * 1024) return (bytes / 1024).toFixed(1) + ' KB';
            return (bytes / (1024 * 1024)).toFixed(1) + ' MB';
        },

        termToggleFullscreen() {
            this.termFullscreen = !this.termFullscreen;
            document.body.style.overflow = this.termFullscreen ? 'hidden' : '';
            // Fit xterm after layout update
            if (this._fitAddon && this.terminalAnsi) {
                this._termFitDelayed();
            }
        },

        // Delayed fit — waits for CSS/layout to settle, double fit for reliability
        _termFitDelayed() {
            setTimeout(() => {
                if (this._fitAddon) {
                    try { this._fitAddon.fit(); } catch(e) {}
                    // Second fit after layout fully settles
                    setTimeout(() => {
                        try { this._fitAddon.fit(); } catch(e) {}
                    }, 150);
                }
            }, 50);
        },

        termSave() {
            let text;
            if (this._xterm && this.terminalAnsi && !this.termHexMode) {
                this._xterm.selectAll();
                text = this._xterm.getSelection();
                this._xterm.clearSelection();
            } else {
                text = this._termLines.join('\n');
            }
            // selectAll() picks up empty lines past actual content — trim trailing whitespace
            text = text.replace(/\s+$/, '');
            const a = document.createElement('a');
            a.href = 'data:text/plain;charset=utf-8,' + encodeURIComponent(text);
            a.download = 'terminal_' + new Date().toISOString().replace(/[:.]/g, '-') + '.log';
            a.click();
        },

        async _loadXterm() {
            if (this._xtermLoaded) return true;
            try {
                const link = document.createElement('link');
                link.rel = 'stylesheet';
                link.href = '/lib/xterm.css';
                document.head.appendChild(link);
                await new Promise((resolve, reject) => {
                    const s = document.createElement('script');
                    s.src = '/lib/xterm.js';
                    s.onload = resolve;
                    s.onerror = reject;
                    document.head.appendChild(s);
                });
                await new Promise((resolve, reject) => {
                    const s = document.createElement('script');
                    s.src = '/lib/xterm-addon-fit.js';
                    s.onload = resolve;
                    s.onerror = reject;
                    document.head.appendChild(s);
                });
                this._xtermLoaded = true;
                return true;
            } catch (e) {
                console.error('Failed to load xterm.js:', e);
                return false;
            }
        },

        // Called from x-init when ANSI mode activates (x-if creates new container)
        async termInitXterm(container) {
            // Clean up previous instance if any
            if (this._resizeObserver) {
                this._resizeObserver.disconnect();
                this._resizeObserver = null;
            }
            if (this._xterm) {
                try { this._xterm.dispose(); } catch(e) {}
                this._xterm = null;
                this._fitAddon = null;
            }
            if (!await this._loadXterm()) return;
            this._xtermOnDataDispose = null;
            this._xterm = new Terminal({
                cursorBlink: this.termInputEnabled,
                disableStdin: !this.termInputEnabled,
                scrollback: 1000,
                fontSize: 12,
                fontFamily: "'Consolas', 'Courier New', monospace",
                theme: { background: '#1e1e1e' }
            });
            // In view-only mode: Ctrl+C / Ctrl+Insert copy selection, Ctrl+A selects all,
            // all other Ctrl+... pass to the browser (Ctrl+R reload, Ctrl+F find, etc.) —
            // xterm.js would otherwise preventDefault on them, and in fullscreen the
            // terminal always has focus so those browser shortcuts stopped working.
            // In input mode, pass everything through so xterm behaves as a full terminal
            // (Ctrl+C → SIGINT \x03 to UART, Ctrl+R → \x12 for bash reverse history, etc.)
            this._xterm.attachCustomKeyEventHandler(e => {
                if (!this.termInputEnabled && e.type === 'keydown' && e.ctrlKey && !e.shiftKey && !e.altKey) {
                    if (e.key === 'c' || e.key === 'Insert') {
                        const sel = this._xterm.getSelection();
                        if (sel) {
                            Utils.copyText(sel);
                            return false;
                        }
                    }
                    if (e.key === 'a') {
                        this._xterm.selectAll();
                        return false;
                    }
                    return false;  // any other Ctrl+... in view-only → let the browser handle it
                }
                return true;
            });
            this._fitAddon = new FitAddon.FitAddon();
            this._xterm.loadAddon(this._fitAddon);
            this._xterm.open(container);
            this._termFitDelayed();
            // Replay accumulated lines
            if (this._termLines.length > 0) {
                this._xterm.write(this._termLines.join('\r\n'));
            }
            // Restore input handler if enabled
            if (this.termInputEnabled) {
                this._xtermOnDataDispose = this._xterm.onData(data => {
                    // CSI cursor position report filter — disabled, not needed with raw parser
                    // if (/^\x1b\[\d+;\d+R$/.test(data)) return;
                    if (this._termWs && this._termWs.readyState === 1) {
                        this._termWs.send(data);
                    }
                });
                this._xterm.focus();
            }
            // Auto-fit on container resize
            this._resizeObserver = new ResizeObserver(() => {
                if (this._fitAddon) {
                    try { this._fitAddon.fit(); } catch(e) {}
                }
            });
            this._resizeObserver.observe(container);
        },

        // XIAO GPIO to D-pin mapping
        _xiaoGpioMap: {
            1: 'D0', 2: 'D1', 3: 'D2', 4: 'D3', 5: 'D4', 6: 'D5', 7: 'D6',
            8: 'D8', 9: 'D9', 10: 'D10', 43: 'D6', 44: 'D7'
        },

        // Format GPIO pin with D-pin name for XIAO
        _formatGpio(gpioNum) {
            if (this.boardType === 'xiao' && this._xiaoGpioMap[gpioNum]) {
                return `GPIO ${gpioNum} (${this._xiaoGpioMap[gpioNum]})`;
            }
            return `GPIO ${gpioNum}`;
        },

        // Format GPIO pin pair
        _formatGpioPair(gpio1, gpio2) {
            if (this.boardType === 'xiao' && this._xiaoGpioMap[gpio1] && this._xiaoGpioMap[gpio2]) {
                return `GPIO ${gpio1}/${gpio2} (${this._xiaoGpioMap[gpio1]}/${this._xiaoGpioMap[gpio2]})`;
            }
            return `GPIO ${gpio1}/${gpio2}`;
        },

        // Computed: Device 1 pins text (pins come from the firmware, RX/TX order)
        get device1PinsText() {
            const p = this.pins;
            if (this.device1Role === '0') {
                return this._formatGpioPair(p.d1Rx, p.d1Tx);
            }
            return this._formatGpio(p.d1Rx) + ' (RX)';  // SBUS IN / CRSF IN
        },

        // Computed: Device 2 pins text
        get device2PinsText() {
            const role = this.device2Role;
            const p = this.pins;
            if (role === '1') return this._formatGpioPair(p.d2Rx, p.d2Tx);  // UART2
            if (role === '2' || role === '5' || role === '6' || role === '7' || role === '8') return 'USB';
            if (role === '3') return this._formatGpio(p.d2Rx) + ' (RX)'; // SBUS IN
            if (role === '4') return this._formatGpio(p.d2Tx) + ' (TX)'; // SBUS OUT
            return 'N/A';
        },

        // Computed: Device 3 pins text
        get device3PinsText() {
            const role = this.device3Role;
            const p = this.pins;

            if (role === '1' || role === '2') {  // UART3 Mirror/Bridge
                return this._formatGpioPair(p.d3Rx, p.d3Tx);
            }
            if (role === '3') {  // UART3 Logger
                return this._formatGpio(p.d3Tx) + ' (TX only)';
            }
            if (role === '4') {  // SBUS IN
                return this._formatGpio(p.d3Rx) + ' (RX)';
            }
            if (role === '5' || role?.startsWith('5')) {  // SBUS OUT
                return this._formatGpio(p.d3Tx) + ' (TX)';
            }
            if (role === '6') {  // CRSF Bridge (TX only for Phase 2)
                return this._formatGpio(p.d3Tx) + ' (TX)';
            }
            return 'N/A';
        },

        // Computed: Device 4 pins text
        get device4PinsText() {
            const baseRole = this.device4Role?.split('_')[0];
            if (baseRole === '1' || baseRole === '2' || baseRole === '3' || baseRole === '4' || baseRole === '5') {
                return 'Network';
            }
            return 'N/A';
        },

        // Computed: Device 4 options based on SBUS/CRSF context
        get device4Options() {
            const noSbusIn = !this.hasSbusInput;
            const crsf = this.isCrsfActive;
            const inputMode = this.isSbusActive || crsf;
            return [
                { value: '0', label: 'Disabled', disabled: false },
                { value: '1', label: 'Bridge', disabled: inputMode },
                { value: '2', label: 'UDP Logger', disabled: false },
                { value: '3_0', label: 'SBUS Output', disabled: noSbusIn },
                { value: '3_1', label: 'SBUS Text Output', disabled: noSbusIn },
                { value: '4', label: 'SBUS Input', disabled: crsf },  // UDP is itself an SBUS source
                { value: '5', label: 'CRSF Text Output', disabled: !crsf },
                { value: '6', label: 'NMEA TCP Server', disabled: inputMode }
            ];
        },

        // Computed: Device 5 options based on SBUS/CRSF context
        get device5Options() {
            const inputMode = this.isSbusActive || this.isCrsfActive;
            const noSbusIn = !this.hasSbusInput;
            return [
                { value: '0', label: 'Disabled', disabled: false },
                { value: '1', label: 'Bridge', disabled: inputMode },
                { value: '2', label: 'SBUS Text Output', disabled: noSbusIn },
                { value: '3', label: 'CRSF Text Output', disabled: !this.isCrsfActive }
            ];
        },

        // Computed: show Device 2 text rate selector (USB SBUS/CRSF Text mode)
        get showDevice2OutRate() {
            return this.device2Role === '5' || this.device2Role === '7';
        },

        // Computed: show Device 3 output rate selector (SBUS Text Output)
        get showDevice3OutRate() {
            return this.device3Role === '5_1';
        },

        // Computed: show Device 4 output rate selector (SBUS/CRSF Text Output)
        get showDevice4OutRate() {
            return this.device4Role === '3_1' || this.device4Role === '5';
        },

        // Computed: show Device 5 BT output rate selector (SBUS/CRSF Text)
        get showDevice5OutRate() {
            return this.device5Role === '2' || this.device5Role === '3';
        },

        // Computed: Device 2 role options (some disabled for MiniKit or SBUS context)
        get device2Options() {
            const isCrsf = this.isCrsfActive;
            const noSbusIn = !this.hasSbusInput;
            const d1IsInput = this.device1Role === '1' || isCrsf;  // D1 SBUS_IN or CRSF_IN
            return [
                { value: '0', label: 'Disabled', disabled: false },
                { value: '1', label: 'UART2', disabled: !this.uart2Available || d1IsInput, uart2: true },
                { value: '2', label: 'USB', disabled: d1IsInput },
                { value: '6', label: 'USB Logger', disabled: false },
                { value: '3', label: 'SBUS Input', disabled: !this.uart2Available || isCrsf, uart2: true },
                { value: '4', label: 'SBUS Output', disabled: !this.uart2Available || isCrsf || noSbusIn, uart2: true },
                { value: '5', label: 'USB SBUS Text Output', disabled: isCrsf || noSbusIn },
                { value: '7', label: 'USB CRSF Text Output', disabled: !isCrsf },
                { value: '8', label: 'USB CRSF Bridge', disabled: !isCrsf }
            ];
        },

        // Computed: Device 3 role options
        get device3Options() {
            const d1SbusOrCrsf = this.device1Role === '1' || this.device1Role === '2';
            const isCrsf = this.isCrsfActive;
            const noSbusIn = !this.hasSbusInput;
            return [
                { value: '0', label: 'Disabled', disabled: false },
                { value: '1', label: 'UART3 Mirror', disabled: d1SbusOrCrsf },
                { value: '2', label: 'UART3 Bridge', disabled: d1SbusOrCrsf },
                { value: '3', label: 'UART3 Logger', disabled: false },
                { value: '4', label: 'SBUS Input', disabled: isCrsf },
                { value: '5_0', label: 'SBUS Output', disabled: isCrsf || noSbusIn },
                { value: '5_1', label: 'SBUS Text Output', disabled: isCrsf || noSbusIn },
                { value: '6', label: 'CRSF Bridge', disabled: !isCrsf }
            ];
        },

        // Handle any SBUS role change - auto-set Device 1 to SBUS_IN
        // Uses setTimeout(0) to run after x-model updates the value
        _checkAutoSbusIn() {
            setTimeout(() => this._doCheckAutoSbusIn(), 0);
        },

        _doCheckAutoSbusIn() {
            // Reset SBUS output roles when no SBUS input source exists
            if (!this.hasSbusInput) {
                // Reset D2 SBUS output roles
                if (this.device2Role === '4' || this.device2Role === '5') {
                    this.device2Role = '0';
                }
                // Reset D3 SBUS output roles
                if (this.device3Role?.startsWith('5')) {
                    this.device3Role = '0';
                }
                // Reset D4 SBUS roles
                const d4Base = this.device4Role?.split('_')[0];
                if (d4Base === '3' || d4Base === '4') {
                    this.device4Role = '0';
                }
                // Reset D5 SBUS Text
                if (this.device5Role === '2') {
                    this.device5Role = '0';
                }
            }

            // Reset incompatible roles when D1 is in input mode (SBUS/CRSF)
            if (this.device1Role === '1' || this.isCrsfActive) {
                // Plain USB and UART2 have no data path without telemetry flow
                if (this.device2Role === '1' || this.device2Role === '2') {
                    this.device2Role = '0';
                }
                // Mirror and Bridge need telemetry flow from D1
                if (this.device3Role === '1' || this.device3Role === '2') {
                    this.device3Role = '0';
                }
            }

            // D4/D5 Bridge carry the telemetry flow, which SBUS/CRSF modes do not have:
            // same predicate as the disabled options in device4Options / device5Options
            if (this.isSbusActive || this.isCrsfActive) {
                if (this.device4Role === '1' || this.device4Role === '6') this.device4Role = '0';
                if (this.device5Role === '1') this.device5Role = '0';
            }

            // Auto-set protocol optimization based on active mode
            const isNmeaTcp = this.device4Role === '6';
            if (isNmeaTcp && this.protocolOptimization !== '5') {
                this.protocolOptimization = '5';
            } else if (this.isCrsfActive && this.protocolOptimization !== '3') {
                this.protocolOptimization = '3';
            } else if (this.isSbusActive && this.protocolOptimization !== '2') {
                this.protocolOptimization = '2';
            } else if (!this.isSbusActive && !this.isCrsfActive &&
                       (this.protocolOptimization === '2' || this.protocolOptimization === '3')) {
                this.protocolOptimization = '0';
            }
        },

        // WiFi mode changed by the user: a Device 4 TX target from the client network is
        // unreachable in AP mode, so point it at the AP subnet broadcast (a manually entered
        // 192.168.4.x address is kept)
        onWifiModeChange() {
            const baseRole = this.device4Role?.split('_')[0];
            const isTxRole = baseRole === '1' || baseRole === '3';
            if (this.wifiMode === '0' && isTxRole && !this.device4TargetIP?.trim().startsWith('192.168.4.')) {
                this.device4TargetIP = '192.168.4.255';
            }
        },

        // Handle Device 4 role change - update port and target IP defaults
        onDevice4RoleChange(newRole, oldRole) {
            const baseRole = newRole?.split('_')[0];
            const oldBase = oldRole?.split('_')[0];

            // Only update port when role type changes (strings for consistency)
            if (baseRole !== oldBase) {
                if (baseRole === '1') this.device4TargetPort = '14550';       // Bridge
                else if (baseRole === '2') this.device4TargetPort = '14560'; // Logger
                else if (baseRole === '3') this.device4TargetPort = '14551'; // SBUS TX
                else if (baseRole === '4') this.device4TargetPort = '14552'; // SBUS RX (listen port)
                else if (baseRole === '6') this.device4TargetPort = '10110'; // NMEA TCP server (listen port)
            }

            // Target IP default for TX roles, only when the field is empty: broadcast in AP
            // mode, the browser's own address (usually the GCS host) in Client mode
            if (baseRole !== '0' && baseRole !== '4' && baseRole !== '6' && !this.device4TargetIP?.trim()) {
                if (this.wifiMode === '0') {
                    this.device4TargetIP = '192.168.4.255';
                } else {
                    fetch('/client-ip')
                        .then(r => r.ok ? r.text() : Promise.reject())
                        .then(ip => { if (!this.device4TargetIP?.trim()) this.device4TargetIP = ip.trim(); })
                        .catch(() => { if (!this.device4TargetIP?.trim()) this.device4TargetIP = '192.168.4.255'; });
                }
            }

            this._d4RolePrev = newRole;
            this._checkAutoSbusIn();
        },

        // Load config from API
        async init() {
            try {
                const response = await fetch('/api/config');
                if (!response.ok) throw new Error('Failed to load config');
                const data = await response.json();

                // Board info
                this.boardType = data.boardType || 's3zero';
                this.customBoardName = data.boardName || '';
                if (data.pins) this.pins = { ...this.pins, ...data.pins };
                this.version = data.version || '';
                this.arduinoVersion = data.arduinoVersion || '';
                this.idfVersion = data.idfVersion || '';
                this.oldFlashLayout = data.oldFlashLayout === true;
                this.deviceName = data.deviceName || 'UART Bridge';
                this.usbHostSupported = data.usbHostSupported ?? true;
                this.uart2Available = data.uart2Available ?? true;
                this.sbusMavlinkEnabled = data.sbusMavlinkEnabled ?? false;
                this.btSupported = data.btSupported ?? false;
                this.bleSupported = data.bleSupported ?? false;

                // Device roles
                this.device1Role = String(data.device1Role ?? '0');
                this.device2Role = String(data.device2Role ?? '0');
                this.device3Role = String(data.device3Role ?? '0');
                this.device4Role = String(data.device4Role ?? '0');
                // SBUS output roles are composite in the selects (role_format, e.g. '5_1' =
                // SBUS Text Output); the backend keeps role and format separately. The format
                // is carried over as-is so a save sends back exactly what was loaded
                if (this.device3Role === '5') {
                    this.device3Role = '5_' + String(data.device3SbusFormat ?? '0');
                }
                if (this.device4Role === '3') {
                    this.device4Role = '3_' + String(data.device4SbusFormat ?? '0');
                }
                this.device5Role = String(data.device5Role ?? '0');

                // Device 4 config (strings for x-model number input compatibility)
                this.device4TargetIP = data.device4TargetIp || data.device4TargetIP || '';
                this.device4TargetPort = String(data.device4Port ?? data.device4TargetPort ?? 14550);
                this.device4SbusFormat = String(data.device4SbusFormat ?? '0');
                this.device4AutoBroadcast = data.device4AutoBroadcast ?? false;
                this.device4UdpTimeout = String(data.device4UdpTimeout ?? 1000);
                this._d4RolePrev = this.device4Role;
                this.udpBatching = data.udpBatchingEnabled ?? true;

                // USB mode
                this.usbMode = data.usbMode || 'device';
                if (!this.usbHostSupported) this.usbMode = 'device';

                // UART config (strings for x-model select compatibility)
                this.baudrate = String(data.baudrate ?? 115200);
                this.databits = String(data.databits ?? 8);
                this.parity = data.parity || 'N';
                this.stopbits = String(data.stopbits ?? 1);
                this.flowcontrol = Boolean(data.flowcontrol);  // Convert 0/1 to boolean
                this.uart1InvertRx = Boolean(data.uart1InvertRx);
                this.uart1InvertTx = Boolean(data.uart1InvertTx);
                this.ledSwapRG = Boolean(data.ledSwapRG);
                this.gnssJammingLed = Boolean(data.gnssJammingLed);
                this.uartCmdsCard = Boolean(data.uartCmdsCard);
                this.rgbLed = Boolean(data.rgbLed);

                // WiFi config (strings for x-model select compatibility)
                this.wifiMode = String(data.wifiMode ?? 0);
                this.ssid = data.ssid || '';
                this.password = data.password || '';
                this.wifiApMode = String(data.wifiApMode ?? 1);  // Fallback for migration from old config
                this.wifiTxPower = String(data.wifiTxPower);
                this.wifiApChannel = String(data.wifiApChannel);
                this.mdnsHostname = data.mdnsHostname || '';
                this.defaultHostname = data.defaultHostname || '';

                // WiFi client networks (from array to individual fields)
                const networks = data.wifiNetworks || [];
                this.wifiNetwork0Ssid = networks[0]?.ssid || '';
                this.wifiNetwork0Pass = networks[0]?.password || '';
                this.wifiNetwork1Ssid = networks[1]?.ssid || '';
                this.wifiNetwork1Pass = networks[1]?.password || '';
                this.wifiNetwork2Ssid = networks[2]?.ssid || '';
                this.wifiNetwork2Pass = networks[2]?.password || '';
                this.wifiNetwork3Ssid = networks[3]?.ssid || '';
                this.wifiNetwork3Pass = networks[3]?.password || '';
                this.wifiNetwork4Ssid = networks[4]?.ssid || '';
                this.wifiNetwork4Pass = networks[4]?.password || '';
                for (let i = 0; i < 5; i++) {
                    this[`wifiNetwork${i}Hidden`] = networks[i]?.hidden ?? false;
                }

                // Protocol (convert to string for x-model select compatibility)
                this.protocolOptimization = String(data.protocolOptimization ?? 0);
                this.mavlinkRouting = data.mavlinkRouting ?? false;
                this.nmeaUsbInputFilter = data.nmeaUsbInputFilter ?? true;
                this.nmeaTcpInputFilter = data.nmeaTcpInputFilter ?? true;
                this.sbusTimingKeeper = data.sbusTimingKeeper ?? false;
                this.rcTextFormat = String(data.rcTextFormat ?? 0);

                // Log levels (convert to string for x-model select compatibility)
                this.logLevelWeb = String(data.logLevelWeb ?? 1);
                this.logLevelUart = String(data.logLevelUart ?? 1);
                this.logLevelNetwork = String(data.logLevelNetwork ?? -1);

                // Output rates (convert to string for x-model select compatibility)
                // Use || instead of ?? because 0 is invalid rate (valid range: 10-70)
                this.device2OutRate = String(data.device2OutRate || DEFAULT_OUT_RATE);
                this.device3OutRate = String(data.device3OutRate || DEFAULT_OUT_RATE);
                this.device4OutRate = String(data.device4OutRate || DEFAULT_OUT_RATE);
                this.btSendRate = String(data.btSendRate || DEFAULT_OUT_RATE);

                // CRSF filter: one UI value, loaded from the first device that is a CRSF
                // text output (D2, then D4, then D5)
                // (roles arrive as strings from /api/config)
                this.crsfFilter = (String(data.device2Role) === '7' ? data.device2CrsfFilter
                    : String(data.device4Role) === '5' ? data.device4CrsfFilter
                    : String(data.device5Role) === '3' ? data.device5CrsfFilter
                    : data.device2CrsfFilter) ?? 63;

                // UI
                this.logDisplayCount = data.logDisplayCount ?? 30;

                // Snapshot original values for dirty checking
                this._takeSnapshot();

                // Terminal section remembered as open: connect now that the saved protocol
                // is known (the early restore after alpine:initialized may run before this)
                if (Alpine.store('ui').terminal && this.termEndpointAvailable) {
                    this.termConnect();
                }

                // Sync browser time to ESP (once per boot, fire-and-forget)
                fetch('/api/time?epoch=' + Math.floor(Date.now() / 1000)).catch(() => {});

                this.loading = false;
            } catch (err) {
                this.error = err.message;
                this.loading = false;
                console.error('Failed to load config:', err);
            }
        },

        // Take snapshot of current values for dirty checking
        _takeSnapshot() {
            this._original = {};
            TRACKED_FIELDS.forEach(f => this._original[f] = this[f]);
        },

        // Reset form to original values
        reset() {
            if (!this._original) return;
            Object.keys(this._original).forEach(key => {
                this[key] = this._original[key];
            });
            this._customBaudrate = false;
            this._d4RolePrev = this.device4Role;
        },

        // Convert composite role value to base role and format
        // e.g. '5_1' -> { role: '5', format: '1' }
        _parseCompositeRole(value) {
            if (!value || typeof value !== 'string') return { role: String(value || '0'), format: '0' };
            const parts = value.split('_');
            return {
                role: parts[0],
                format: parts[1] || '0'
            };
        },

        // Build JSON object for save
        _buildJsonData() {
            // Device 3: composite role (5_0 -> role=5, format=0)
            const d3 = this._parseCompositeRole(this.device3Role);
            // Device 4: composite role (3_0 -> role=3, format=0)
            const d4 = this._parseCompositeRole(this.device4Role);

            return {
                // Device roles
                device1_role: parseInt(this.device1Role),
                device2_role: parseInt(this.device2Role),
                device2_out_rate: parseInt(this.device2OutRate),
                device3_role: parseInt(d3.role),
                device3_sbus_format: parseInt(d3.format),
                device3_out_rate: parseInt(this.device3OutRate),
                device4_role: parseInt(d4.role),
                device4_sbus_format: parseInt(d4.format),
                device4_out_rate: parseInt(this.device4OutRate),
                device5_role: parseInt(this.device5Role),
                bt_send_rate: parseInt(this.btSendRate),

                // CRSF filter: one UI value, sent only to the devices that are CRSF text
                // outputs, so the stored filters of the other devices stay as they are
                ...(this.device2Role === '7' ? { device2_crsf_filter: this.crsfFilter } : {}),
                ...(d4.role === '5' ? { device4_crsf_filter: this.crsfFilter } : {}),
                ...(this.device5Role === '3' ? { device5_crsf_filter: this.crsfFilter } : {}),

                // UART config
                baudrate: parseInt(this.baudrate),
                databits: parseInt(this.databits),
                parity: this.parity,
                stopbits: parseInt(this.stopbits),
                flowcontrol: this.flowcontrol ? 1 : 0,  // Convert boolean to 0/1
                uart1InvertRx: this.uart1InvertRx ? 1 : 0,
                uart1InvertTx: this.uart1InvertTx ? 1 : 0,
                ledSwapRG: this.ledSwapRG ? 1 : 0,
                gnssJammingLed: this.gnssJammingLed ? 1 : 0,
                uartCmdsCard: this.uartCmdsCard ? 1 : 0,

                // WiFi config
                wifi_mode: parseInt(this.wifiMode),
                ssid: this.mdnsHostname,  // AP SSID = hostname (unified naming)
                password: this.password,
                wifi_ap_mode: parseInt(this.wifiApMode),
                wifi_tx_power: parseInt(this.wifiTxPower),
                wifi_ap_channel: parseInt(this.wifiApChannel),
                mdns_hostname: this.mdnsHostname,

                // WiFi networks (client mode)
                wifi_networks: [
                    { ssid: this.wifiNetwork0Ssid, password: this.wifiNetwork0Pass, hidden: this.wifiNetwork0Hidden },
                    { ssid: this.wifiNetwork1Ssid, password: this.wifiNetwork1Pass, hidden: this.wifiNetwork1Hidden },
                    { ssid: this.wifiNetwork2Ssid, password: this.wifiNetwork2Pass, hidden: this.wifiNetwork2Hidden },
                    { ssid: this.wifiNetwork3Ssid, password: this.wifiNetwork3Pass, hidden: this.wifiNetwork3Hidden },
                    { ssid: this.wifiNetwork4Ssid, password: this.wifiNetwork4Pass, hidden: this.wifiNetwork4Hidden }
                ],

                // Protocol
                protocol_optimization: parseInt(this.protocolOptimization),
                mavlink_routing: this.mavlinkRouting,
                nmea_usb_filter: this.nmeaUsbInputFilter,
                nmea_tcp_filter: this.nmeaTcpInputFilter,
                sbus_timing_keeper: this.sbusTimingKeeper,
                rc_text_format: parseInt(this.rcTextFormat),
                udp_batching: this.udpBatching,

                // Log levels
                log_level_web: parseInt(this.logLevelWeb),
                log_level_uart: parseInt(this.logLevelUart),
                log_level_network: parseInt(this.logLevelNetwork),

                // Device 4 network config
                device4_target_ip: this.device4TargetIP,
                device4_port: parseInt(this.device4TargetPort),
                device4_auto_broadcast: this.showAutoBroadcast && this.device4AutoBroadcast,
                device4_udp_timeout: parseInt(this.device4UdpTimeout),

                // USB mode
                usbmode: this.usbMode
            };
        },

        // Validate form before submission
        // Returns null if valid, error message string if invalid
        validate() {
            const baud = Number(this.baudrate);
            if (!Number.isInteger(baud) || baud < 300 || baud > 5000000) {
                return 'Baudrate: whole number 300-5000000';
            }
            if (this.device4Role !== '0') {
                const port = Number(this.device4TargetPort);
                if (!Number.isInteger(port) || port < 1 || port > 65535) {
                    return 'UDP port: 1-65535';
                }
            }
            // UDP -> SBUS source timeout (field shown only for that role)
            if (this.device4Role === '4') {
                const timeout = Number(this.device4UdpTimeout);
                if (!Number.isInteger(timeout) || timeout < 100 || timeout > 5000) {
                    return 'UDP timeout: 100-5000 ms';
                }
            }

            // AP mode validation (AP SSID = mdnsHostname)
            if (this.wifiMode === '0') {
                if (!this.mdnsHostname || this.mdnsHostname.trim() === '') {
                    return 'Device name (hostname) required for AP mode';
                }
                if (this.password && this.password.length > 0 && this.password.length < 8) {
                    return 'AP password: min 8 chars';
                }
            }
            // Client mode validation
            else if (this.wifiMode === '1') {
                // Check primary network
                if (!this.wifiNetwork0Ssid || this.wifiNetwork0Ssid.trim() === '') {
                    return 'Primary SSID required';
                }
                // Validate all network passwords
                const passwords = [
                    this.wifiNetwork0Pass,
                    this.wifiNetwork1Pass,
                    this.wifiNetwork2Pass,
                    this.wifiNetwork3Pass,
                    this.wifiNetwork4Pass
                ];
                for (let i = 0; i < passwords.length; i++) {
                    const pass = passwords[i];
                    if (pass && pass.length > 0 && pass.length < 8) {
                        return `Network ${i + 1} password: min 8 chars`;
                    }
                }
            }

            // Device 4 IP validation (only for TX roles when visible and not auto broadcast)
            if (this.showDevice4Network) {
                const baseRole = this.device4Role?.split('_')[0];
                // TX roles need valid IP (unless auto broadcast is enabled)
                // Auto Broadcast counts only where it is offered (Client mode, TX role)
                // NMEA TCP server (6) listens: clients connect to it, no target IP
                if (baseRole !== '4' && baseRole !== '6' && !(this.showAutoBroadcast && this.device4AutoBroadcast)) {
                    const ip = this.device4TargetIP?.trim();
                    if (!ip) {
                        return 'Target IP required';
                    }
                    // Validate IP format (single IP or comma-separated)
                    const ipPattern = /^(?:[0-9]{1,3}\.){3}[0-9]{1,3}$/;
                    const ips = ip.split(',').map(s => s.trim());
                    for (const singleIp of ips) {
                        if (!ipPattern.test(singleIp)) {
                            return `Invalid IP: ${singleIp}`;
                        }
                    }
                }
            }

            return null;  // No errors
        },

        // Save configuration to server
        async save() {
            // Validate before saving
            const validationError = this.validate();
            if (validationError) {
                throw new Error(validationError);
            }

            try {
                const data = this._buildJsonData();
                const response = await fetch('/save', {
                    method: 'POST',
                    headers: { 'Content-Type': 'application/json' },
                    body: JSON.stringify(data)
                });

                if (!response.ok) {
                    // Try to get error message from server
                    const errorData = await response.json().catch(() => ({}));
                    const errorMsg = errorData.message || `Save failed: ${response.status}`;
                    console.error('Server error:', errorData);
                    throw new Error(errorMsg);
                }

                // Nothing applied (e.g. every changed value was rejected): no reboot follows
                const result = await response.json().catch(() => ({}));
                if (result.status === 'unchanged') {
                    return { success: true, unchanged: true };
                }

                // Server will reboot, update snapshot for clean state
                this._takeSnapshot();
                return { success: true };
            } catch (err) {
                console.error('Save error:', err);
                throw err;
            }
        }
    });

    // =========================================================================
    // STATUS STORE - Runtime data (polled every 5s)
    // =========================================================================
    Alpine.store('status', {
        // Polling
        pollInterval: null,

        // System info
        uptime: 0,
        freeRam: 0,

        // WiFi status
        wifiClientConnected: false,
        connectedSSID: '',
        ipAddress: '',
        rssiPercent: 0,
        tempNetworkMode: false,
        apActive: false,

        // Bluetooth (MiniKit)
        btInitialized: false,
        btConnected: false,

        // UART info
        uartConfig: '',
        flowControl: '',

        // Device role names (from status)
        device1RoleName: '-',
        device2RoleName: '-',
        device3RoleName: '-',
        device4RoleName: '-',
        device5RoleName: '-',

        // Device roles (numeric, from status)
        device2Role: 0,
        device3Role: 0,
        device4Role: 0,
        device5Role: 0,

        // Device statistics
        device1Rx: 0,
        device1Tx: 0,
        device2Rx: 0,
        device2Tx: 0,
        device3Rx: 0,
        device3Tx: 0,

        online: true,  // Last /api/status poll succeeded

        // Previous values for activity indicators
        _prev: {
            device1Rx: 0, device1Tx: 0,
            device2Rx: 0, device2Tx: 0,
            device3Rx: 0, device3Tx: 0,
            device4RxBytes: 0, device4TxBytes: 0,
            device5RxBytes: 0, device5TxBytes: 0
        },

        // Device 4 statistics
        device4TcpClients: 0,  // NMEA TCP server role: connected clients
        gnssJamming: null,     // GNSS jamming status: null = feature off, -1 none, 0..3
        device4TxBytes: 0,
        device4TxPackets: 0,
        device4RxBytes: 0,
        device4RxPackets: 0,

        // Device 5 statistics (Bluetooth)
        device5TxBytes: 0,
        device5RxBytes: 0,

        // Total
        totalTraffic: 0,
        lastActivity: 'Never',

        // Protocol stats (raw data from API)
        protocolStats: null,

        // Protocol type (computed)
        get protocolType() {
            return this.protocolStats?.protocolType ?? 0;
        },

        // Protocol name (computed)
        get protocolName() {
            const NAMES = { 0: 'RAW Protocol', 1: 'MAVLink Protocol', 2: 'SBUS Protocol', 3: 'CRSF Protocol', 4: 'Terminal Protocol', 5: 'NMEA Protocol' };
            return NAMES[this.protocolType] || 'Unknown Protocol';
        },

        // SBUS success rate (computed)
        get sbusSuccessRate() {
            const p = this.protocolStats?.parser;
            if (!p) return '0.0';
            const total = (p.validFrames || 0) + (p.invalidFrames || 0);
            const lastActivityMs = p.lastActivityMs || 0;
            if (lastActivityMs >= 0 && lastActivityMs < 5000 && total > 0) {
                return ((p.validFrames || 0) / total * 100).toFixed(1);
            }
            return '0.0';
        },

        // SBUS success rate CSS class (computed)
        get sbusSuccessRateClass() {
            const rate = parseFloat(this.sbusSuccessRate);
            if (rate >= 95) return 'sbus-rate-excellent';
            if (rate >= 80) return 'sbus-rate-good';
            if (rate >= 60) return 'sbus-rate-fair';
            return 'sbus-rate-poor';
        },

        // SBUS activity CSS class (computed)
        get sbusActivityClass() {
            const lastMs = this.protocolStats?.parser?.lastActivityMs ?? -1;
            return lastMs >= 0 && lastMs < 5000 ? 'text-success' : 'text-danger';
        },

        // WiFi signal bars text (computed)
        get wifiSignalBars() {
            const p = this.rssiPercent;
            if (p >= 75) return '●●●●';
            if (p >= 50) return '●●●○';
            if (p >= 25) return '●●○○';
            return '●○○○';
        },

        // WiFi signal CSS class (computed)
        get wifiSignalClass() {
            const p = this.rssiPercent;
            if (p >= 75) return 'wifi-signal-excellent';
            if (p >= 50) return 'wifi-signal-good';
            if (p >= 25) return 'wifi-signal-fair';
            return 'wifi-signal-weak';
        },

        // UDP batching
        udpBatchingEnabled: false,
        udpBatchingStats: null,  // { avgPacketsPerBatch, maxPacketsInBatch, batchEfficiency }

        // Logs
        logs: [],
        logsLoaded: false,
        logsPollInterval: null,

        // =========================================================================
        // UTILITY FUNCTIONS
        // =========================================================================

        // Format bytes to human readable
        formatBytes(bytes, decimals = 0) {
            if (!bytes || bytes === 0) return '0';
            const k = 1024;
            const sizes = ['B', 'KB', 'MB', 'GB'];
            const i = Math.floor(Math.log(bytes) / Math.log(k));
            return parseFloat((bytes / Math.pow(k, i)).toFixed(decimals)) + sizes[i];
        },

        // Format uptime from seconds
        formatUptime(seconds) {
            if (!seconds || seconds === 0) return '0s';
            const d = Math.floor(seconds / 86400);
            const h = Math.floor((seconds % 86400) / 3600);
            const m = Math.floor((seconds % 3600) / 60);
            const s = seconds % 60;
            if (d > 0) return `${d}d ${h}h`;
            if (h > 0) return `${h}h ${m}m`;
            if (m > 0) return `${m}m ${s}s`;
            return `${s}s`;
        },

        // Format last activity time (public for use in templates)
        formatLastActivity(ms) {
            if (ms === undefined || ms === null || ms < 0) return 'Never';
            if (ms < 1000) return `${ms}ms`;
            if (ms < 60000) return `${(ms / 1000).toFixed(1)}s`;
            return `${Math.floor(ms / 60000)}m ${Math.floor((ms % 60000) / 1000)}s`;
        },

        // =========================================================================
        // COMPUTED PROPERTIES
        // =========================================================================

        // Computed: formatted uptime
        get uptimeFormatted() {
            return this.formatUptime(this.uptime);
        },

        // Computed: formatted RAM
        get freeRamFormatted() {
            return this.formatBytes(this.freeRam);
        },

        // Computed: formatted total traffic
        get totalTrafficFormatted() {
            return this.formatBytes(this.totalTraffic);
        },

        // Computed: board name from app store
        get boardName() {
            const app = Alpine.store('app');
            if (app.customBoardName) return app.customBoardName;
            const boardType = app.boardType || 's3zero';
            const names = {
                'xiao': 'XIAO ESP32-S3',
                's3supermini': 'ESP32-S3 Super Mini',
                'minikit': 'ESP32 MiniKit',
                'minikit_bt': 'ESP32 MiniKit BT',
                'minikit_ble': 'ESP32 MiniKit BLE',
                's3zero': 'ESP32-S3-Zero',
                's3zero_ble': 'ESP32-S3-Zero BLE'
            };
            return names[boardType] || 'ESP32-S3-Zero';
        },

        // Computed: WiFi mode text
        get wifiModeText() {
            // Saved config, not unsaved form edits: status describes what the device runs
            const app = Alpine.store('app')._original || Alpine.store('app');
            const tempIcon = this.tempNetworkMode ? ' ⏳' : '';
            // Client mode (unless an AP was started instead, e.g. by quick reset)
            if (app.wifiMode === '1' && !this.apActive) {
                if (this.wifiClientConnected) {
                    return `Client (${this.connectedSSID || 'Unknown'})${tempIcon}`;
                }
                const primaryNetwork = app.wifiNetwork0Ssid || 'N/A';
                return `Client (Searching: ${primaryNetwork})${tempIcon}`;
            }
            // AP mode (SSID = hostname)
            if (this.tempNetworkMode) {
                return `Temporary AP (${app.mdnsHostname}) ⏳`;
            }
            return `Access Point (${app.mdnsHostname})`;
        },

        // Computed: show IP row (client mode connected)
        get showIpAddress() {
            const app = Alpine.store('app')._original || Alpine.store('app');
            return app.wifiMode === '1' && this.wifiClientConnected;
        },

        // Activity indicators
        get device1RxActive() { return this.device1Rx > this._prev.device1Rx; },
        get device1TxActive() { return this.device1Tx > this._prev.device1Tx; },
        get device2RxActive() { return this.device2Rx > this._prev.device2Rx; },
        get device2TxActive() { return this.device2Tx > this._prev.device2Tx; },
        get device3RxActive() { return this.device3Rx > this._prev.device3Rx; },
        get device3TxActive() { return this.device3Tx > this._prev.device3Tx; },
        get device4RxActive() { return this.device4RxBytes > this._prev.device4RxBytes; },
        get device4TxActive() { return this.device4TxBytes > this._prev.device4TxBytes; },
        get device5RxActive() { return this.device5RxBytes > this._prev.device5RxBytes; },
        get device5TxActive() { return this.device5TxBytes > this._prev.device5TxBytes; },

        // Start polling
        startPolling() {
            this.fetchStatus();
            this.pollInterval = setInterval(() => Utils.pollOnce(this, 'fetchStatus'), 5000);
        },

        // Stop polling
        stopPolling() {
            if (this.pollInterval) {
                clearInterval(this.pollInterval);
                this.pollInterval = null;
            }
        },

        // Fetch status from API
        // Poll failed: values on screen are stale - flag it and stop the activity dots
        // (they compare against the previous poll and would stay lit)
        _markOffline() {
            this.online = false;
            for (const key of Object.keys(this._prev)) this._prev[key] = this[key];
        },

        async fetchStatus() {
            try {
                const response = await fetch('/api/status');
                if (!response.ok) { this._markOffline(); return; }
                const data = await response.json();
                this.online = true;

                // Crash badge (count changes only at boot or on clear)
                if (data.crashCount !== undefined) Alpine.store('crash').count = data.crashCount;

                // Save previous values for activity indicators
                this._prev.device1Rx = this.device1Rx;
                this._prev.device1Tx = this.device1Tx;
                this._prev.device2Rx = this.device2Rx;
                this._prev.device2Tx = this.device2Tx;
                this._prev.device3Rx = this.device3Rx;
                this._prev.device3Tx = this.device3Tx;
                this._prev.device4RxBytes = this.device4RxBytes;
                this._prev.device4TxBytes = this.device4TxBytes;
                this._prev.device5RxBytes = this.device5RxBytes;
                this._prev.device5TxBytes = this.device5TxBytes;

                this.uptime = data.uptime ?? 0;
                this.freeRam = data.freeRam ?? 0;

                // WiFi
                this.wifiClientConnected = data.wifiClientConnected ?? false;
                this.connectedSSID = data.connectedSSID || '';
                this.ipAddress = data.ipAddress || '';
                this.rssiPercent = data.rssiPercent ?? 0;
                this.tempNetworkMode = data.tempNetworkMode ?? false;
                this.apActive = data.apActive ?? false;

                // BT
                this.btInitialized = data.btInitialized ?? false;
                this.btConnected = data.btConnected ?? false;

                // UART
                this.uartConfig = data.uartConfig || '';
                this.flowControl = data.flowControl || '';

                // Device role names
                this.device1RoleName = data.device1RoleName || '-';
                this.device2RoleName = data.device2RoleName || '-';
                this.device3RoleName = data.device3RoleName || '-';
                this.device4RoleName = data.device4RoleName || '-';
                this.device5RoleName = data.device5RoleName || '-';

                // Device roles (numeric)
                this.device2Role = parseInt(data.device2Role) || 0;
                this.device3Role = parseInt(data.device3Role) || 0;
                this.device4Role = parseInt(data.device4Role) || 0;
                this.device5Role = parseInt(data.device5Role) || 0;

                // Device stats
                this.device1Rx = data.device1Rx ?? 0;
                this.device1Tx = data.device1Tx ?? 0;
                this.device2Rx = data.device2Rx ?? 0;
                this.device2Tx = data.device2Tx ?? 0;
                this.device3Rx = data.device3Rx ?? 0;
                this.device3Tx = data.device3Tx ?? 0;

                // Device 4
                this.device4TcpClients = data.device4TcpClients ?? 0;
                this.gnssJamming = data.gnssJamming ?? null;
                this.device4TxBytes = data.device4TxBytes ?? 0;
                this.device4TxPackets = data.device4TxPackets ?? 0;
                this.device4RxBytes = data.device4RxBytes ?? 0;
                this.device4RxPackets = data.device4RxPackets ?? 0;

                // Device 5 (Bluetooth)
                this.device5TxBytes = data.device5TxBytes ?? 0;
                this.device5RxBytes = data.device5RxBytes ?? 0;

                // Total
                this.totalTraffic = data.totalTraffic ?? 0;
                this.lastActivity = data.lastActivity || 'Never';

                // UDP batching
                this.udpBatchingEnabled = data.udpBatchingEnabled ?? false;

                // Protocol stats (if present)
                if (data.protocolStats) {
                    this.protocolStats = data.protocolStats;
                    // Extract UDP batching stats
                    if (data.protocolStats.udpBatching) {
                        this.udpBatchingStats = data.protocolStats.udpBatching;
                    }
                }
            } catch (err) {
                console.error('Failed to fetch status:', err);
                this._markOffline();
            }
        },

        // Reset statistics
        async resetStatistics() {
            try {
                const response = await fetch('/reset_stats', { method: 'POST' });
                if (!response.ok) throw new Error('Reset failed');
                const data = await response.json();
                if (data.status !== 'ok') throw new Error(data.message || 'Reset failed');

                // Reset local values
                this.device1Rx = 0;
                this.device1Tx = 0;
                this.device2Rx = 0;
                this.device2Tx = 0;
                this.device3Rx = 0;
                this.device3Tx = 0;
                this.device4RxBytes = 0;
                this.device4TxBytes = 0;
                this.device4RxPackets = 0;
                this.device4TxPackets = 0;
                this.device5RxBytes = 0;
                this.device5TxBytes = 0;
                this.totalTraffic = 0;
                this.lastActivity = 'Never';

                // Clear logs
                this.logs = ['Statistics and logs cleared'];

                // Force immediate update
                setTimeout(() => this.fetchStatus(), 100);
                return true;
            } catch (err) {
                console.error('Reset error:', err);
                throw err;
            }
        },

        // =========================================================================
        // LOGS METHODS
        // =========================================================================

        // Fetch logs from API
        async fetchLogs() {
            try {
                const response = await fetch('/logs');
                if (!response.ok) return;
                const data = await response.json();
                this.logs = data.logs || [];
                this.logsLoaded = true;
            } catch (err) {
                console.error('Failed to fetch logs:', err);
            }
        },

        // Start logs polling (when section opened)
        startLogsPolling() {
            if (this.logsPollInterval) return;  // Already polling
            this.fetchLogs();
            this.logsPollInterval = setInterval(() => Utils.pollOnce(this, 'fetchLogs'), 5000);
        },

        // Stop logs polling (when section closed)
        stopLogsPolling() {
            if (this.logsPollInterval) {
                clearInterval(this.logsPollInterval);
                this.logsPollInterval = null;
            }
        },

        // Copy logs to clipboard
        copyLogs() {
            if (!this.logs || this.logs.length === 0) return;
            const text = this.logs.join('\n');
            if (!text || text === 'Loading logs...' || text === 'No logs available') return;
            Utils.copyText(text);
        }
    });

    // =========================================================================
    // SBUS STORE - SBUS routing state (polled if SBUS active)
    // =========================================================================
    Alpine.store('sbus', {
        // Polling
        pollInterval: null,

        // State
        mode: 0,            // 0=AUTO, 1=MANUAL
        state: 0,           // 0=OK, 1=HOLD, 2=FAILSAFE
        activeSource: 0,
        sources: [],
        framesRouted: 0,
        repeatedFrames: 0,

        // Computed: mode text
        get modeText() {
            return this.mode === 0 ? 'AUTO' : 'MANUAL';
        },

        // Computed: state text
        get stateText() {
            return ['OK', 'HOLD', 'FAILSAFE'][this.state] || 'UNKNOWN';
        },

        // Computed: state CSS class
        get stateClass() {
            return ['sbus-ok', 'sbus-hold', 'sbus-failsafe'][this.state] || '';
        },

        // Computed: configured sources
        get configuredSources() {
            return this.sources.filter(s => s.configured);
        },

        // Computed: show source selection (2+ inputs)
        get showSourceSelection() {
            return this.configuredSources.length >= 2;
        },

        // Start polling
        startPolling() {
            this.fetchStatus();
            this.pollInterval = setInterval(() => Utils.pollOnce(this, 'fetchStatus'), 5000);
        },

        // Stop polling
        stopPolling() {
            if (this.pollInterval) {
                clearInterval(this.pollInterval);
                this.pollInterval = null;
            }
        },

        // Fetch SBUS status
        async fetchStatus() {
            try {
                const response = await fetch('/sbus/status');
                if (!response.ok) return;
                const data = await response.json();

                this.mode = data.mode ?? 0;
                this.state = data.state ?? 0;
                this.activeSource = data.activeSource ?? 0;
                this.sources = data.sources || [];
                this.framesRouted = data.framesRouted ?? 0;
                this.repeatedFrames = data.repeatedFrames ?? 0;
            } catch (err) {
                console.error('Failed to fetch SBUS status:', err);
            }
        },

        // Set SBUS source
        async setSource(sourceId) {
            try {
                const response = await fetch(`/sbus/set_source?source=${sourceId}`, { method: 'POST' });
                const data = await response.json().catch(() => ({}));
                if (!response.ok || data.status !== 'ok') throw new Error(data.message || `HTTP ${response.status}`);
                this.fetchStatus();
            } catch (err) {
                console.error('Failed to set SBUS source:', err);
                alert('Failed to switch SBUS source: ' + err.message);
            }
        },

        // Set SBUS mode (AUTO/MANUAL)
        async setMode(newMode) {
            try {
                const response = await fetch(`/sbus/set_mode?mode=${newMode}`, { method: 'POST' });
                const data = await response.json().catch(() => ({}));
                if (!response.ok || data.status !== 'ok') throw new Error(data.message || `HTTP ${response.status}`);
                this.mode = newMode;
                this.fetchStatus();
            } catch (err) {
                console.error('Failed to set SBUS mode:', err);
                alert('Failed to switch SBUS mode: ' + err.message);
            }
        },

        // Toggle mode
        toggleMode() {
            this.setMode(this.mode === 0 ? 1 : 0);
        }
    });

    // =========================================================================
    // RC STORE - RC channel monitor (polled when section open)
    // =========================================================================
    Alpine.store('rc', {
        channels: new Array(16).fill(0),
        age: -1,
        pollInterval: null,

        // Is data stale (no update for >2 seconds)
        get isStale() {
            return this.age < 0 || this.age > 2000;
        },

        // Bar width percentage for a channel (988-2012 us range)
        barPercent(value) {
            if (!value) return 0;
            return Math.max(0, Math.min(100, (value - 988) / (2012 - 988) * 100));
        },

        startPolling() {
            if (this.pollInterval) return;
            this.fetchChannels();
            this.pollInterval = setInterval(() => Utils.pollOnce(this, 'fetchChannels'), 500);
        },

        stopPolling() {
            if (this.pollInterval) {
                clearInterval(this.pollInterval);
                this.pollInterval = null;
            }
        },

        async fetchChannels() {
            try {
                const response = await fetch('/api/rc/channels');
                if (!response.ok) return;
                const data = await response.json();
                this.channels = data.ch || new Array(16).fill(0);
                this.age = data.age ?? -1;
            } catch (err) {
                // Silently ignore fetch errors
            }
        }
    });

    // =========================================================================
    // CRASH STORE - Crash log state
    // =========================================================================
    Alpine.store('crash', {
        count: 0,
        entries: [],
        loaded: false,
        entriesTotal: 0,  // Crash total the loaded rows belong to
        expandedIndex: null,

        // Computed: badge color
        get badgeColor() {
            if (this.count === 0) return '#4CAF50';  // Green
            if (this.count <= 5) return '#ff9800';   // Orange
            return '#f44336';                         // Red
        },

        // Computed: show clear button
        get showClearButton() {
            return this.count > 0;
        },

        // Fetch full crash data (when section opened)
        async fetchAll() {
            try {
                const response = await fetch('/crashlog_json');
                if (!response.ok) return;
                const data = await response.json();
                this.count = data.total || 0;
                this.entries = data.entries || [];
                this.entriesTotal = this.count;  // Total the rows were loaded for
                this.loaded = true;
            } catch (err) {
                console.error('Failed to fetch crash log:', err);
            }
        },

        // Clear crash history (asks first: the records cannot be recovered)
        async clear() {
            if (!confirm('Clear all crash history?' + String.fromCharCode(10) + 'This action cannot be undone.')) return false;
            try {
                const response = await fetch('/clear_crashlog', { method: 'POST' });
                if (!response.ok) throw new Error('Clear failed');
                const data = await response.json();
                if (data.status !== 'ok') throw new Error('Clear operation failed');
                this.count = 0;
                this.entries = [];
                this.expandedIndex = null;
                return true;
            } catch (err) {
                console.error('Clear crash log error:', err);
                alert('Failed to clear crash history: ' + err.message);
                return false;
            }
        },

        // Toggle expanded panic details for a row
        toggleDetails(index) {
            this.expandedIndex = this.expandedIndex === index ? null : index;
        },

        // CSS class for crash type
        typeClass(reason) {
            if (reason === 'PANIC') return 'crash-panic';
            if (reason.includes('WDT')) return 'crash-wdt';
            return 'crash-other';
        },

        // Format crash reason for display
        formatReason(reason) {
            const map = {
                'PANIC': 'Panic', 'TASK_WDT': 'Task WDT', 'INT_WDT': 'Int WDT',
                'SW_RESET': 'SW Reset', 'POWERON': 'Power On',
                'BROWNOUT': 'Brownout', 'DEEPSLEEP': 'Deep Sleep'
            };
            return map[reason] || reason;
        },

        // Format epoch timestamp
        formatTime(epoch) {
            if (!epoch || epoch === 0) return '\u2014';
            const d = new Date(epoch * 1000);
            const pad = n => String(n).padStart(2, '0');
            return `${d.getFullYear()}-${pad(d.getMonth() + 1)}-${pad(d.getDate())} ${pad(d.getHours())}:${pad(d.getMinutes())}`;
        },

        // ESP32 exception cause description
        getExcauseDescription(excause) {
            const causes = {
                '0x00000000': '(IllegalInstruction)',
                '0x00000001': '(Syscall)',
                '0x00000002': '(InstructionFetchError)',
                '0x00000003': '(LoadStoreError)',
                '0x00000004': '(Level1Interrupt)',
                '0x00000005': '(Alloca)',
                '0x00000006': '(IntegerDivideByZero)',
                '0x00000009': '(LoadStoreAlignmentCause)',
                '0x0000000c': '(InstrPIFDataError)',
                '0x0000000d': '(LoadStorePIFDataError)',
                '0x0000000e': '(InstrPIFAddrError)',
                '0x0000000f': '(LoadStorePIFAddrError)',
                '0x00000014': '(InstrTLBMiss)',
                '0x00000018': '(LoadStoreTLBMiss)',
                '0x0000001c': '(LoadProhibited)',
                '0x0000001d': '(StoreProhibited)'
            };
            return causes[excause] || '';
        },

        // Generate panic details HTML (complex block with backtrace, copy buttons)
        panicDetailsHtml(entry) {
            const panic = entry.panic;
            if (!panic || !panic.pc) return '';

            let html = '<div class="panic-details">';
            html += '<div style="font-weight: bold; margin-bottom: 8px;">\u26A0\uFE0F Exception Details:</div>';

            let exceptionText = '\u26A0\uFE0F Exception Details:\n\n';

            if (entry.version) {
                html += '<div style="margin-bottom: 8px; color: #666; font-size: 11px;">';
                html += `Firmware Version: <strong>${Utils.escapeHtml(entry.version)}</strong>`;
                html += '</div>';
                exceptionText += `Firmware Version: ${entry.version}\n`;
            }

            html += '<div style="margin-bottom: 8px; font-family: monospace; font-size: 11px;">';
            html += `<div>PC (Program Counter): <strong>${panic.pc}</strong></div>`;
            exceptionText += `PC (Program Counter): ${panic.pc}\n`;

            if (panic.task) {
                html += `<div>Task: <strong>${Utils.escapeHtml(panic.task)}</strong></div>`;
                exceptionText += `Task: ${panic.task}\n`;
            }
            if (panic.excause) {
                const causeDesc = this.getExcauseDescription(panic.excause);
                html += `<div>Exception Cause: <strong>${panic.excause}</strong> ${causeDesc}</div>`;
                exceptionText += `Exception Cause: ${panic.excause} ${causeDesc}\n`;
            }
            if (panic.excvaddr) {
                html += `<div>Exception Address: <strong>${panic.excvaddr}</strong></div>`;
                exceptionText += `Exception Address: ${panic.excvaddr}\n`;
            }
            html += '</div>';

            if (panic.backtrace && panic.backtrace.length > 0) {
                html += '<div style="margin-top: 10px;">';
                html += `<div style="font-weight: bold; margin-bottom: 5px;">Backtrace (${panic.backtrace.length} addresses):</div>`;
                html += '<div style="font-family: monospace; font-size: 11px; background: white; padding: 8px; border-radius: 4px; word-break: break-all; line-height: 1.6;">';

                exceptionText += `\nBacktrace (${panic.backtrace.length} addresses):\n`;

                for (let i = 0; i < panic.backtrace.length; i += 4) {
                    const group = panic.backtrace.slice(i, i + 4);
                    html += group.join(' ') + '<br>';
                    exceptionText += group.join(' ') + '\n';
                }

                html += '</div></div>';

                if (panic.truncated) {
                    html += '<div style="margin-top: 10px; padding: 8px; background: #fff3cd; border-left: 3px solid #ff9800; font-size: 11px; color: #856404;">';
                    html += '\u26A0\uFE0F <strong>Warning:</strong> Backtrace was truncated at 16 addresses (ESP-IDF limit). Actual call stack may be deeper.';
                    html += '</div>';
                }
                if (panic.corrupted) {
                    html += '<div style="margin-top: 10px; padding: 8px; background: #f8d7da; border-left: 3px solid #f44336; font-size: 11px; color: #721c24;">';
                    html += '\u26A0\uFE0F <strong>Warning:</strong> Backtrace data is corrupted. Results may be unreliable.';
                    html += '</div>';
                }

                const addresses = panic.backtrace.join(' ');
                const exceptionTextEsc = Utils.escapeHtml(exceptionText.replace(/'/g, "\\'").replace(/\n/g, '\\n'));
                html += '<div style="margin-top: 10px; display: flex; gap: 8px; flex-wrap: wrap;">';
                html += `<button data-exception="${exceptionTextEsc}" onclick="Alpine.store('crash').copyException(this.dataset.exception)" style="padding: 6px 12px; font-size: 12px; cursor: pointer; border: 1px solid #2196F3; background: white; color: #1976D2; border-radius: 4px;">&#128203; Copy Exception</button>`;
                html += `<button data-addresses="${addresses}" onclick="Alpine.store('crash').copyCommand(this.dataset.addresses)" style="padding: 6px 12px; font-size: 12px; cursor: pointer; border: 1px solid #4CAF50; background: white; color: #2E7D32; border-radius: 4px;">&#128203; Copy addr2line</button>`;
                html += '</div>';
            }

            html += '</div>';
            return html;
        },

        // Copy exception details to clipboard
        copyException(text) {
            const decoded = text.replace(/\\n/g, '\n').replace(/\\'/g, "'");
            this._copyToClipboard(decoded, 'Exception details copied to clipboard!');
        },

        // Copy addr2line command to clipboard
        copyCommand(addresses) {
            // MiniKit is a classic ESP32 (WROOM), the other boards are ESP32-S3
            const tool = Alpine.store('app').boardType.startsWith('minikit')
                ? 'xtensa-esp32-elf-addr2line' : 'xtensa-esp32s3-elf-addr2line';
            const command = `${tool} -pfiaC -e firmware.elf ${addresses}`;
            this._copyToClipboard(command, 'addr2line command copied! Replace firmware.elf with your .elf file path');
        },

        _copyToClipboard(text, message) {
            Utils.copyText(text);
            this._showCopyFeedback(message);
        },

        _showCopyFeedback(message) {
            const feedback = document.createElement('div');
            feedback.textContent = message;
            feedback.style.cssText = 'position: fixed; top: 20px; right: 20px; background: #4CAF50; color: white; padding: 12px 20px; border-radius: 4px; z-index: 10000; font-size: 14px; box-shadow: 0 2px 8px rgba(0,0,0,0.2);';
            document.body.appendChild(feedback);
            setTimeout(() => {
                feedback.style.opacity = '0';
                feedback.style.transition = 'opacity 0.3s';
                setTimeout(() => document.body.removeChild(feedback), 300);
            }, 2000);
        }
    });

    // =========================================================================
    // UI STORE - Collapsible sections state (persisted to localStorage)
    // =========================================================================
    // Section states survive reloads via localStorage, which can be unavailable
    // (site data blocked) or hold a foreign value: never let that break the UI
    const uiFlag = (name) => {
        try { return JSON.parse(localStorage.getItem('ui:' + name)) || false; } catch (e) { return false; }
    };

    Alpine.store('ui', {
        // Collapsible section states (true = open, false = closed)
        // Manual localStorage sync (alpine-persist works differently in stores)
        systemStatus: uiFlag('systemStatus'),
        protocolStats: uiFlag('protocolStats'),
        logs: uiFlag('logs'),
        crash: uiFlag('crash'),
        wifiConfig: uiFlag('wifiConfig'),
        advancedConfig: uiFlag('advancedConfig'),
        configBackup: uiFlag('configBackup'),
        rcMonitor: uiFlag('rcMonitor'),
        terminal: uiFlag('terminal'),
        firmwareUpdate: uiFlag('firmwareUpdate'),
        additionalNetworks: uiFlag('additionalNetworks'),
        cmdsCustom: uiFlag('cmdsCustom'),    // Custom command field in the command card
        // Device 1 command card: open unless the user closed it (it is switched
        // on explicitly in Advanced)
        cmdsCard: (() => {
            try { const v = localStorage.getItem('ui:cmdsCard'); return v === null ? true : JSON.parse(v); }
            catch (e) { return true; }
        })(),

        // Toggle section and trigger side effects
        toggle(section) {
            this[section] = !this[section];

            // Persist to localStorage
            try { localStorage.setItem('ui:' + section, JSON.stringify(this[section])); } catch (e) {}

            // Side effects on open
            if (this[section]) {
                if (section === 'logs') {
                    Alpine.store('status').startLogsPolling();
                } else if (section === 'crash') {
                    Alpine.store('crash').fetchAll();
                } else if (section === 'systemStatus' || section === 'protocolStats') {
                    Alpine.store('status').fetchStatus();
                } else if (section === 'rcMonitor') {
                    Alpine.store('rc').startPolling();
                } else if (section === 'terminal') {
                    Alpine.store('app').termConnect();
                }
            } else {
                // Side effects on close
                if (section === 'logs') {
                    Alpine.store('status').stopLogsPolling();
                } else if (section === 'rcMonitor') {
                    Alpine.store('rc').stopPolling();
                } else if (section === 'terminal') {
                    Alpine.store('app').termDisconnect();
                }
            }
        }
    });

    // =========================================================================
    // FIRMWARE STORE - Firmware update progress
    // =========================================================================
    Alpine.store('firmware', {
        progress: 0,
        status: '',
        statusColor: 'black',
        showProgress: false,
        buttonDisabled: false,
        uploading: false,  // Upload in progress, or done and the device is rebooting
        buttonText: 'Update Firmware',

        start() {
            this.showProgress = true;
            this.progress = 0;
            this.status = 'Uploading firmware...';
            this.statusColor = 'black';
            this.buttonDisabled = true;
            this.buttonText = 'Updating...';
        },

        setProgress(percent) {
            this.progress = percent;
            this.status = `Uploading firmware... ${Math.round(percent)}%`;
        },

        setSuccess(message) {
            this.progress = 100;
            this.status = message;
            this.statusColor = 'green';
            this.buttonText = 'Rebooting...';
        },

        setError(message) {
            this.uploading = false;
            this.progress = 0;
            this.status = message;
            this.statusColor = 'red';
            this.buttonDisabled = false;
            this.buttonText = 'Update Firmware';
        },

        reset() {
            this.buttonDisabled = false;
            this.buttonText = 'Update Firmware';
        },

        // Upload firmware file (XHR for progress tracking)
        upload(file) {
            if (!file) return;
            this.start();
            this.uploading = true;  // Pauses all periodic polls (Utils.pollOnce)

            const formData = new FormData();
            formData.append('update', file);

            const xhr = new XMLHttpRequest();

            xhr.upload.addEventListener('progress', (event) => {
                if (event.lengthComputable) {
                    this.setProgress((event.loaded / event.total) * 100);
                }
            });

            xhr.addEventListener('load', () => {
                const contentType = xhr.getResponseHeader('content-type');
                const isJson = contentType && contentType.includes('application/json');

                if (!isJson || xhr.responseText.startsWith('<')) {
                    this.setSuccess('Firmware uploaded! Device is rebooting...');
                    this._reconnect();
                    return;
                }

                try {
                    const response = JSON.parse(xhr.responseText);
                    if (xhr.status === 200 && response.status === 'ok') {
                        this.setSuccess(response.message);
                        const noWifi = Alpine.store('app').noWifiAfterRebootMessage(true);
                        if (noWifi) {
                            // Nothing to reconnect to: say so instead of a doomed countdown
                            this.status = noWifi;
                            this.statusColor = '#ff9800';
                            return;
                        }
                        this._reconnect();
                    } else {
                        throw new Error(response.message || 'unknown error');
                    }
                } catch (error) {
                    this.setError('Update failed: ' + error.message);
                }
            });

            xhr.addEventListener('error', () => {
                this.setError('Update failed: Network error');
            });

            xhr.open('POST', '/update');
            xhr.send(formData);
        },

        _reconnect() {
            let countdown = 12;
            const countdownInterval = setInterval(() => {
                this.status = `Device rebooting... ${countdown}s`;
                countdown--;
                if (countdown < 0) {
                    clearInterval(countdownInterval);
                    this._tryReconnect(0, 30);
                }
            }, 1000);
        },

        _tryReconnect(attempt, maxAttempts) {
            if (attempt >= maxAttempts) {
                this.status = 'Please refresh page manually';
                this.statusColor = '#ff9800';
                return;
            }

            this.status = `Reconnecting... (${attempt + 1}/${maxAttempts})`;

            fetch('/api/status', { cache: 'no-store' })
                .then(r => {
                    if (!r.ok) throw new Error('Not ready');
                    this.status = 'Connected! Reloading...';
                    this.statusColor = 'green';
                    setTimeout(() => window.location.reload(), 500);
                })
                .catch(() => {
                    setTimeout(() => this._tryReconnect(attempt + 1, maxAttempts), 1000);
                });
        }
    });

    // =========================================================================
    // BACKUP STORE - Config import/export and factory reset
    // =========================================================================
    Alpine.store('backup', {
        importStatus: '',
        importColor: '',
        showImportStatus: false,
        resetInProgress: false,
        // The page holds a config the device no longer has (import / factory reset
        // succeeded): Save is locked so the stale form cannot be written back
        configReplaced: false,

        importConfig(file) {
            if (!file) return;
            if (!file.name.toLowerCase().endsWith('.json')) {
                alert('Please select a JSON configuration file');
                return;
            }

            this.showImportStatus = true;
            this.importStatus = 'Importing...';
            this.importColor = 'black';

            const formData = new FormData();
            formData.append('config', file);

            fetch('/config/import', { method: 'POST', body: formData })
                .then(r => r.ok ? r.json() : r.json()
                    .catch(() => ({}))
                    .then(data => Promise.reject(new Error(data.message || `HTTP ${r.status}`))))
                .then(data => {
                    if (data.status === 'ok') {
                        this.configReplaced = true;
                        this.importStatus = data.message;
                        this.importColor = 'green';
                        // Device reboots with the imported config: wait for it and reload
                        // the page (same flow as Save). The status line is store-bound, so
                        // the reconnect helper writes into it through a small adapter
                        // The imported config is not known here: if the device does not
                        // come back, its WiFi may simply be off at boot
                        const reopen = Alpine.store('app').boardType.startsWith('minikit')
                            ? 'triple RESET' : 'triple-click BOOT';
                        const status = {
                            set textContent(v) {
                                Alpine.store('backup').importStatus = v.startsWith('Please refresh')
                                    ? `${v}. If the device does not answer, the imported config may keep WiFi off at boot: use ${reopen} for a temporary network.`
                                    : v;
                            },
                            style: { set color(c) { Alpine.store('backup').importColor = c; } }
                        };
                        Utils.startReconnect({ statusText: status });
                    }
                })
                .catch(error => {
                    this.importStatus = 'Import failed: ' + error.message;
                    this.importColor = 'red';
                });
        },

        // Device 1 command list file (see src/uart_commands.h), imported on the
        // device without a reboot. With commands already there the user picks:
        // add the new ones after them, or replace the list
        pendingCmds: null,      // { name, text } while the add / replace choice is shown

        importCommands(file) {
            if (!file) return;
            file.text().then(text => {
                if (Alpine.store('cmds').list.length > 0) {
                    this.pendingCmds = { name: file.name, text };
                    this.showImportStatus = false;
                } else {
                    this._sendCommands(text, false);
                }
            });
        },

        commitCommands(append) {
            const p = this.pendingCmds;
            this.pendingCmds = null;
            if (p) this._sendCommands(p.text, append);
        },

        _sendCommands(text, append) {
            this.showImportStatus = true;
            this.importStatus = append ? 'Adding commands...' : 'Importing commands...';
            this.importColor = 'black';
            fetch('/api/uart_cmds/import' + (append ? '?mode=append' : ''), {
                    method: 'POST',
                    headers: { 'Content-Type': 'application/json' },
                    body: text
                })
                .then(r => r.json().catch(() => ({})).then(data => {
                    if (!r.ok) throw new Error(data.message || `HTTP ${r.status}`);
                    return data;
                }))
                .then(data => {
                    this.importStatus = data.message || 'Commands imported';
                    this.importColor = 'green';
                    Alpine.store('cmds').load();
                })
                .catch(error => {
                    this.importStatus = 'Command import failed: ' + error.message;
                    this.importColor = 'red';
                });
        },

        factoryReset() {
            if (!confirm('Reset all settings to factory defaults?\n\nThis will erase all configuration including WiFi credentials.\nDevice will reboot after reset.')) {
                return;
            }

            this.resetInProgress = true;

            const app = Alpine.store('app');
            const apName = app?.defaultHostname || app?.mdnsHostname || 'ESP-Bridge-XXXX';

            const onReset = () => {
                this.configReplaced = true;
                alert(`Factory reset complete. Device is rebooting...\n\nReconnect to WiFi: ${apName}`);
            };

            Utils.fetchWithReboot('/config/reset', { method: 'POST' })
                .then(data => { if (data.status === 'ok') onReset(); })
                .catch(error => {
                    if (error.isReboot) { onReset(); return; }
                    alert('Factory reset failed: ' + error.message);
                    this.resetInProgress = false;
                });
        }
    });

    // =========================================================================
    // DEVICE 1 COMMANDS - buttons from the command list file (src/uart_commands.h)
    // =========================================================================
    Alpine.store('cmds', {
        list: [],               // As the file stores it: {type, target?, name, cmd, after_connect?}
        lastAutoSecAgo: -1,
        manualText: '',
        message: '',
        messageColor: '',
        _messageTimer: null,

        // Protocol Optimization values -> command type names
        _TYPES: { '0': 'raw', '1': 'mavlink', '2': 'sbus', '3': 'crsf', '4': 'terminal', '5': 'nmea' },

        async load() {
            try {
                const r = await fetch('/api/uart_cmds');
                if (!r.ok) return;
                const data = await r.json();
                this.list = data.uart_commands || [];
                this.lastAutoSecAgo = data.lastAutoSecAgo ?? -1;
            } catch (e) { /* keep the last list */ }
        },

        // Commands usable now: target Device 1, type = the SAVED protocol mode or
        // "any". Each keeps its list position, which the device sends by
        get active() {
            const app = Alpine.store('app');
            const mode = this._TYPES[app._original?.protocolOptimization];
            const out = [];
            this.list.forEach((c, index) => {
                if ((c.target || 'device1') !== 'device1') return;
                if (c.type !== 'any' && c.type !== mode) return;
                out.push({ index, name: c.name, cmd: c.cmd, afterConnect: !!c.after_connect });
            });
            return out;
        },

        // Main page card: switched on in Advanced (the form value, so the card
        // follows the checkbox at once; Save keeps it), Device 1 is a UART
        // bridge in the saved config, and there is something to show
        get showCard() {
            const app = Alpine.store('app');
            return !!app.uartCmdsCard && app._original?.device1Role === '0' && this.active.length > 0;
        },

        // Terminal toolbar buttons: terminal mode has its own place, no switch
        get showInTerminal() {
            return Alpine.store('app').termEndpointAvailable && this.active.length > 0;
        },

        _show(text, color) {
            this.message = text;
            this.messageColor = color;
            clearTimeout(this._messageTimer);
            this._messageTimer = setTimeout(() => { this.message = ''; }, 4000);
        },

        async _post(body, label) {
            try {
                const r = await fetch('/api/uart_cmds/send', {
                    method: 'POST',
                    headers: { 'Content-Type': 'application/json' },
                    body: JSON.stringify(body)
                });
                const data = await r.json().catch(() => ({}));
                if (!r.ok) throw new Error(data.message || `HTTP ${r.status}`);
                this._show(`Sent: ${label}`, 'green');
                this.load();   // Refreshes the last automatic send time too
                return true;
            } catch (e) {
                this._show(`Not sent: ${e.message}`, 'red');
                return false;
            }
        },

        send(c) {
            return this._post({ index: c.index }, c.name);
        },

        async sendManual() {
            const text = this.manualText.trim();
            if (!text) return;
            if (await this._post({ cmd: text }, text)) this.manualText = '';
        }
    });

});

// =========================================================================
// INITIALIZATION
// =========================================================================
// Alpine fires 'alpine:initialized' during deferred script execution (before DOMContentLoaded)
// Listening at top level ensures we catch the event
document.addEventListener('alpine:initialized', () => {
    // Load config
    Alpine.store('app').init();
    Alpine.store('cmds').load();

    // Start status polling
    Alpine.store('status').startPolling();

    // Crash badge count arrives with every /api/status poll (crashCount); the full
    // crash log is fetched only when its section is opened

    // Back on a hidden tab: refresh at once instead of waiting for the next poll
    document.addEventListener('visibilitychange', () => {
        if (!document.hidden) Utils.pollOnce(Alpine.store('status'), 'fetchStatus');
    });

    // SBUS polling: start/stop reactively when isSbusActive changes
    Alpine.effect(() => {
        const active = Alpine.store('app').isSbusActive;
        const sbus = Alpine.store('sbus');
        if (active && !sbus.pollInterval) {
            sbus.startPolling();
        } else if (!active && sbus.pollInterval) {
            sbus.stopPolling();
        }
    });

    // Restore side effects for persisted open sections
    // Use setTimeout to ensure Alpine x-collapse has finished rendering DOM
    setTimeout(() => {
        const ui = Alpine.store('ui');
        if (ui.logs) {
            Alpine.store('status').startLogsPolling();
        }
        if (ui.crash) {
            Alpine.store('crash').fetchAll();
        }
        if (ui.rcMonitor) {
            Alpine.store('rc').startPolling();
        }
        if (ui.terminal && Alpine.store('app').isTerminalActive) {
            Alpine.store('app').termConnect();
        }
    }, 300);
});

// Cleanup on page unload
window.addEventListener('beforeunload', (e) => {
    // Warn if binary recording is in progress — closing the tab discards the buffered chunks.
    // Modern browsers show a generic "Leave site?" prompt; the actual returnValue text is
    // ignored but the property must be set for the prompt to appear at all.
    const app = Alpine.store('app');
    if (app && app.recording) {
        e.preventDefault();
        e.returnValue = '';
    }
    if (Alpine.store('status')) {
        Alpine.store('status').stopPolling();
        Alpine.store('status').stopLogsPolling();
    }
    if (Alpine.store('sbus')) {
        Alpine.store('sbus').stopPolling();
    }
    if (Alpine.store('rc')) {
        Alpine.store('rc').stopPolling();
    }
    if (app) {
        app.termDisconnect();
    }
});

