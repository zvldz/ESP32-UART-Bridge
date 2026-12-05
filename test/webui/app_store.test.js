// Web UI store logic (src/webui_src/app.js) against the /api/config and /save
// contracts of the backend. Run: node --test test/webui
'use strict';

const test = require('node:test');
const assert = require('node:assert/strict');
const { load, loadWithConfig } = require('./harness');

const saved = h => h.app._buildJsonData();

// ---------------------------------------------------------------- load / save
test('S8-001: D3 SBUS Text Output survives load and save', async () => {
    const h = await loadWithConfig({ device1Role: '1', device3Role: '5', device3SbusFormat: 1 });
    assert.equal(h.app.device3Role, '5_1');
    const d = saved(h);
    assert.equal(d.device3_role, 5);
    assert.equal(d.device3_sbus_format, 1);
});

test('S8-001: D4 SBUS Text Output over UDP survives load and save', async () => {
    const h = await loadWithConfig({ device1Role: '1', device4Role: '3', device4SbusFormat: 1 });
    assert.equal(h.app.device4Role, '3_1');
    const d = saved(h);
    assert.equal(d.device4_role, 3);
    assert.equal(d.device4_sbus_format, 1);
});

test('S8-001: a binary SBUS output stays binary', async () => {
    const h = await loadWithConfig({ device1Role: '1', device3Role: '5', device3SbusFormat: 0 });
    assert.equal(h.app.device3Role, '5_0');
    assert.equal(saved(h).device3_sbus_format, 0);
});

test('S8-002: SBUS Timing Keeper is loaded and saved', async () => {
    const h = await loadWithConfig({ device4Role: '4', sbusTimingKeeper: true });
    assert.equal(h.app.sbusTimingKeeper, true);
    assert.equal(saved(h).sbus_timing_keeper, true);
});

test('F-001 / S8-013: CRSF filter loaded from the CRSF text output (D4), saved only there', async () => {
    const h = await loadWithConfig({
        device1Role: '2', device2Role: '6', device4Role: '5',
        device2CrsfFilter: 63, device4CrsfFilter: 5,
    });
    assert.equal(h.app.crsfFilter, 5);
    const d = saved(h);
    assert.equal(d.device4_crsf_filter, 5);
    assert.ok(!('device2_crsf_filter' in d), 'D2 is not a CRSF text output: its filter is not sent');
    assert.ok(!('device5_crsf_filter' in d));
});

test('S8-004: loading a config keeps the stored UDP port and target IP', async () => {
    const h = await loadWithConfig({ device4Role: '1', device4Port: 15000, device4TargetIp: '192.168.4.20' });
    assert.equal(h.app.device4TargetPort, '15000');
    assert.equal(h.app.device4TargetIP, '192.168.4.20');
});

test('S8-004: an empty stored target IP stays empty (no 192.168.4.2 guess)', async () => {
    const h = await loadWithConfig({ device4Role: '0', device4TargetIp: '' });
    assert.equal(h.app.device4TargetIP, '');
});

// ---------------------------------------------------------- user interactions
test('S8-004: choosing a Device 4 role sets its default port', async () => {
    const h = await loadWithConfig({ wifiMode: 0 });
    const pick = role => { h.app.device4Role = role; h.app.onDevice4RoleChange(role, h.app._d4RolePrev); };
    pick('1'); assert.equal(h.app.device4TargetPort, '14550');
    pick('2'); assert.equal(h.app.device4TargetPort, '14560');
    pick('3_0'); assert.equal(h.app.device4TargetPort, '14551');
    pick('4'); assert.equal(h.app.device4TargetPort, '14552');
});

test('S8-004: TX role with an empty IP gets the AP broadcast in AP mode', async () => {
    const h = await loadWithConfig({ wifiMode: 0, device4TargetIp: '' });
    h.app.device4Role = '1';
    h.app.onDevice4RoleChange('1', h.app._d4RolePrev);
    assert.equal(h.app.device4TargetIP, '192.168.4.255');
});

test('S8-004: TX role with an empty IP gets the browser IP in client mode', async () => {
    const h = await loadWithConfig({ wifiMode: 1, device4TargetIp: '' },
        { routes: { '/client-ip': { text: '192.168.1.77' } } });
    h.app.device4Role = '1';
    h.app.onDevice4RoleChange('1', h.app._d4RolePrev);
    await h.settle();
    assert.equal(h.app.device4TargetIP, '192.168.1.77');
});

test('S8-027: switching to AP points a client-network TX target at the AP broadcast', async () => {
    const h = await loadWithConfig({ wifiMode: 1, device4Role: '1', device4TargetIp: '192.168.1.50' });
    h.app.wifiMode = '0';
    h.app.onWifiModeChange();
    assert.equal(h.app.device4TargetIP, '192.168.4.255');
});

test('S8-027: switching to AP keeps a manual 192.168.4.x target', async () => {
    const h = await loadWithConfig({ wifiMode: 1, device4Role: '1', device4TargetIp: '192.168.4.30' });
    h.app.wifiMode = '0';
    h.app.onWifiModeChange();
    assert.equal(h.app.device4TargetIP, '192.168.4.30');
});

test('S8-027: a hidden Auto Broadcast does not skip the target IP check', async () => {
    const h = await loadWithConfig({ wifiMode: 1, device4Role: '1', device4AutoBroadcast: true, device4TargetIp: '',
        wifiNetworks: [{ ssid: 'Home', password: '12345678', hidden: false }] });
    assert.equal(h.app.validate(), null, 'client mode: auto broadcast replaces the IP');
    h.app.wifiMode = '0';
    assert.match(h.app.validate() || '', /Target IP/);
    assert.equal(saved(h).device4_auto_broadcast, false);
});

test('S8-003: UDP timeout is validated for D4 SBUS Input', async () => {
    const h = await loadWithConfig({ device4Role: '4' });
    h.app.device4UdpTimeout = '50';
    assert.match(h.app.validate() || '', /UDP timeout/);
    h.app.device4UdpTimeout = '500';
    assert.equal(h.app.validate(), null);
});

test('S8-026: D4/D5 Bridge reset when D1 becomes an SBUS or CRSF input', async () => {
    const h = await loadWithConfig({ device4Role: '1', device5Role: '1', bleSupported: true });
    h.app.device1Role = '2';
    h.app._doCheckAutoSbusIn();
    assert.equal(h.app.device4Role, '0');
    assert.equal(h.app.device5Role, '0');
});

test('S8-019: D4 SBUS Input selectable without another SBUS input', async () => {
    const h = await loadWithConfig({});
    const opt = h.app.device4Options.find(o => o.value === '4');
    assert.equal(opt.disabled, false);
});

test('S8-018: UART settings shown for D3 Mirror/Bridge only', async () => {
    const h = await loadWithConfig({ device1Role: '1', device2Role: '0', device3Role: '0' });
    assert.equal(h.app.hasUartDevices, false);
    h.app.device3Role = '2';
    assert.equal(h.app.hasUartDevices, true);
});

test('F-025: MiniKit BLE recognised as MiniKit (Device 3 pins)', async () => {
    const pins = { d1Rx: 4, d1Tx: 5, d2Rx: 8, d2Tx: 9, d3Rx: 16, d3Tx: 17 };
    const h = await loadWithConfig({ boardType: 'minikit_ble', device3Role: '2', pins });
    assert.equal(h.app.isMiniKit, true);
    assert.equal(h.app.device3PinsText, 'GPIO 16/17');
});

// ------------------------------------------------------- UART line inversion
test('Device 1 TX inversion is loaded and saved independently of RX', async () => {
    const h = await loadWithConfig({ uart1InvertRx: false, uart1InvertTx: true });
    assert.equal(h.app.uart1InvertTx, true);
    assert.equal(h.app.uart1InvertRx, false);
    let d = saved(h);
    assert.equal(d.uart1InvertTx, 1);
    assert.equal(d.uart1InvertRx, 0);
    h.app.uart1InvertTx = false;
    assert.equal(h.app.isDirty, true);
    d = saved(h);
    assert.equal(d.uart1InvertTx, 0);
});

// ------------------------------------------------------------ RC text format
test('RC text format R2D2 is loaded and saved as a number', async () => {
    const h = await loadWithConfig({ device1Role: '1', device2Role: '5', rcTextFormat: 1 });
    assert.equal(h.app.rcTextFormat, '1');
    assert.equal(saved(h).rc_text_format, 1);
    h.app.rcTextFormat = '0';
    assert.equal(saved(h).rc_text_format, 0);
});

test('RC text format is shown only with an SBUS or CRSF RC text output', async () => {
    const show = async cfg => (await loadWithConfig(cfg)).app.showRcTextFormat;
    // SBUS text outputs
    assert.equal(await show({ device1Role: '1', device2Role: '5' }), true);                          // D2 USB SBUS text
    assert.equal(await show({ device1Role: '1', device3Role: '5', device3SbusFormat: 1 }), true);    // D3 SBUS out, text
    assert.equal(await show({ device1Role: '1', device4Role: '3', device4SbusFormat: 1 }), true);    // D4 SBUS UDP, text
    assert.equal(await show({ device1Role: '1', device5Role: '2', bleSupported: true }), true);      // D5 BT SBUS text
    // CRSF text outputs
    assert.equal(await show({ device1Role: '2', device2Role: '7' }), true);                          // D2 USB CRSF text
    assert.equal(await show({ device1Role: '2', device4Role: '5' }), true);                          // D4 CRSF text
    assert.equal(await show({ device1Role: '2', device5Role: '3', bleSupported: true }), true);      // D5 BT CRSF text
    // Binary outputs only / no RC
    assert.equal(await show({ device1Role: '1', device3Role: '5', device3SbusFormat: 0 }), false);   // D3 SBUS out, binary
    assert.equal(await show({ device1Role: '1', device4Role: '3', device4SbusFormat: 0 }), false);   // D4 SBUS UDP, binary
    assert.equal(await show({ device1Role: '0', device2Role: '2' }), false);                         // plain UART bridge
});

test('changing the RC text format marks the form dirty', async () => {
    const h = await loadWithConfig({ device1Role: '1', device2Role: '5' });
    assert.equal(h.app.isDirty, false);
    h.app.rcTextFormat = '1';
    assert.equal(h.app.isDirty, true);
});

// ----------------------------------------------------- pins reported by firmware
test('custom board: Device 1/2/3 pin texts come from the firmware pins', async () => {
    const pins = { d1Rx: 27, d1Tx: 22, d2Rx: 40, d2Tx: 41, d3Rx: 35, d3Tx: 26 };
    const h = await loadWithConfig({ device1Role: '0', device2Role: '1', device3Role: '2', pins });
    assert.equal(h.app.device1PinsText, 'GPIO 27/22');
    assert.equal(h.app.device2PinsText, 'GPIO 40/41');
    assert.equal(h.app.device3PinsText, 'GPIO 35/26');

    h.app.device1Role = '1';   // SBUS IN: RX only
    h.app.device2Role = '4';   // SBUS OUT: TX only
    h.app.device3Role = '3';   // Logger: TX only
    assert.equal(h.app.device1PinsText, 'GPIO 27 (RX)');
    assert.equal(h.app.device2PinsText, 'GPIO 41 (TX)');
    assert.equal(h.app.device3PinsText, 'GPIO 26 (TX only)');
    h.app.device3Role = '4';   // SBUS IN
    assert.equal(h.app.device3PinsText, 'GPIO 35 (RX)');
});

test('XIAO keeps its D-pin labels on the firmware pins', async () => {
    const pins = { d1Rx: 4, d1Tx: 5, d2Rx: 8, d2Tx: 9, d3Rx: 44, d3Tx: 43 };
    const h = await loadWithConfig({ boardType: 'xiao', device1Role: '0', device3Role: '2', pins });
    assert.equal(h.app.device1PinsText, 'GPIO 4/5 (D3/D4)');
    assert.equal(h.app.device3PinsText, 'GPIO 44/43 (D7/D6)');
});

test('custom board name replaces the board type name; without it the table name stays', async () => {
    let h = await loadWithConfig({ boardType: 'minikit', boardName: 'CYD ESP32-2432S028R' });
    assert.equal(h.status.boardName, 'CYD ESP32-2432S028R');
    assert.equal(h.app.isMiniKit, true, 'boardType still drives the UI logic');
    h = await loadWithConfig({ boardType: 'minikit' });
    assert.equal(h.status.boardName, 'ESP32 MiniKit');
});

// ------------------------------------------------------------------ save flow
test('S8-003: an unchanged save is reported, no reboot assumed', async () => {
    const h = await loadWithConfig({}, { routes: { '/save': { json: { status: 'unchanged' } } } });
    const r = await h.app.save();
    assert.equal(r.unchanged, true);
});

test('S8-003: a real save is not marked unchanged', async () => {
    const h = await loadWithConfig({}, { routes: { '/save': { json: { status: 'ok' } } } });
    const r = await h.app.save();
    assert.ok(!r.unchanged);
});

test('S8-006: no-WiFi-after-reboot message for At Boot Disabled and MiniKit BT', async () => {
    let h = await loadWithConfig({ wifiApMode: 0 });
    assert.match(h.app.noWifiAfterRebootMessage(false) || '', /At Boot: Disabled/);
    h = await loadWithConfig({ boardType: 'minikit_bt', btSupported: true, device5Role: '1', wifiApMode: 2 });
    assert.match(h.app.noWifiAfterRebootMessage(false) || '', /Bluetooth/);
    assert.match(h.app.noWifiAfterRebootMessage(false), /Triple RESET/);
    h = await loadWithConfig({ wifiApMode: 2 });
    assert.equal(h.app.noWifiAfterRebootMessage(false), null);
});

test('S8-006: firmware update uses the stored config, not unsaved edits', async () => {
    const h = await loadWithConfig({ wifiApMode: 2 });
    h.app.wifiApMode = '0';  // edited in the form, not saved
    assert.equal(h.app.noWifiAfterRebootMessage(true), null);
    assert.ok(h.app.noWifiAfterRebootMessage(false));
});

// -------------------------------------------------------------------- terminal
test('S8-007: closing the terminal section does not reconnect', async () => {
    const h = await loadWithConfig({ protocolOptimization: 4 });
    h.app.termConnect();
    assert.equal(h.sockets.length, 1);
    h.sockets[0].open();
    h.app.termDisconnect();
    h.runTimeouts();
    assert.equal(h.sockets.length, 1, 'no new socket after an intentional close');
});

test('S8-007: a second connect while the first socket is connecting opens no second socket', async () => {
    const h = await loadWithConfig({ protocolOptimization: 4 });
    h.app.termConnect();
    h.app.termConnect();
    assert.equal(h.sockets.length, 1);
});

test('S8-007: a dropped socket reconnects while the section is open', async () => {
    const h = await loadWithConfig({ protocolOptimization: 4 });
    h.app.termConnect();
    h.sockets[0].open();
    h.sockets[0].drop();
    h.runTimeouts();
    assert.equal(h.sockets.length, 2);
});

test('S8-007: no socket until Terminal is the saved protocol', async () => {
    const h = await loadWithConfig({ protocolOptimization: 0 });
    h.app.protocolOptimization = '4';  // selected, not saved
    h.app.termConnect();
    assert.equal(h.sockets.length, 0);
});

test('S8-008: a stream without LF is wrapped, the view stays bounded', async () => {
    const h = await loadWithConfig({ protocolOptimization: 4 });
    h.app.termConnect();
    h.sockets[0].open();
    for (let i = 0; i < 50; i++) h.sockets[0].message('x'.repeat(1000) + '\r');
    const longest = Math.max(...h.app._termLines.map(l => l.length));
    assert.ok(longest <= 2000, `longest line ${longest}`);
    assert.ok(h.app._termLines.length <= h.app._termMaxLines);
});

// ---------------------------------------------------------------- status / poll
test('S8-010: crash badge count comes from /api/status', async () => {
    const h = await loadWithConfig({}, { routes: { '/api/status': { json: { crashCount: 3 } } } });
    await h.status.fetchStatus();
    assert.equal(h.crash.count, 3);
});

test('S8-017: a failed status poll marks the device offline and stops the activity dots', async () => {
    const h = await loadWithConfig({}, { routes: { '/api/status': { json: { device1Rx: 100 } } } });
    await h.status.fetchStatus();
    h.routes['/api/status'] = { json: { device1Rx: 200 } };
    await h.status.fetchStatus();
    assert.equal(h.status.device1RxActive, true);
    h.routes['/api/status'] = new Error('network');
    await h.status.fetchStatus();
    assert.equal(h.status.online, false);
    assert.equal(h.status.device1RxActive, false);
});

test('S8-010: pollOnce skips hidden tabs, firmware uploads and overlapping calls', async () => {
    const h = await loadWithConfig({});
    let calls = 0;
    let release;
    const owner = { work: () => { calls++; return new Promise(r => { release = r; }); } };
    h.context.document.hidden = true;
    await h.Utils.pollOnce(owner, 'work');
    assert.equal(calls, 0);
    h.context.document.hidden = false;
    h.firmware.uploading = true;
    await h.Utils.pollOnce(owner, 'work');
    assert.equal(calls, 0);
    h.firmware.uploading = false;
    const first = h.Utils.pollOnce(owner, 'work');
    await h.Utils.pollOnce(owner, 'work');  // still pending: skipped
    assert.equal(calls, 1);
    release();
    await first;
});

// ---------------------------------------------------------------- crash / misc
test('S8-012: clearing crash history asks first', async () => {
    const h = await loadWithConfig({}, { confirm: false });
    await h.crash.clear();
    assert.ok(!h.lastRequest('/clear_crashlog'), 'cancelled: no request');
    h.setConfirm(true);
    h.routes['/clear_crashlog'] = { json: { status: 'ok' } };
    await h.crash.clear();
    assert.equal(h.lastRequest('/clear_crashlog').method, 'POST');
});

test('S5-018: UI actions are POST', async () => {
    const h = await loadWithConfig({ protocolOptimization: 4 }, {
        routes: { '/sbus/set_source': { json: { status: 'ok' } }, '/sbus/set_mode': { json: { status: 'ok' } },
            '/reset_stats': { json: { status: 'ok' } } },
    });
    await h.stores.sbus.setSource(1);
    await h.stores.sbus.setMode(1);
    await h.app.termClear();
    await h.status.resetStatistics();
    for (const u of ['/sbus/set_source', '/sbus/set_mode', '/terminal_clear', '/reset_stats']) {
        assert.equal(h.lastRequest(u).method, 'POST', u);
    }
});

test('S8-022: crash details escape device strings', async () => {
    const h = await loadWithConfig({});
    const html = h.crash.panicDetailsHtml({
        version: '2.30<script>', panic: { pc: '0x400d1234', task: 'a"b<c', excause: '0x1c', excvaddr: '0x0', backtrace: [] },
    });
    assert.ok(!html.includes('<script>'));
    assert.ok(!html.includes('a"b<c'));
});

test('S8-021: UI state storage failures do not break the stores', () => {
    const h = load({ localStorageThrows: true });
    assert.ok(h.ui, 'ui store registered');
    assert.ok(h.firmware, 'stores after it registered');
    assert.equal(h.ui.crash, false);
});

test('old flash layout flag comes from /api/config and defaults to false', async () => {
    assert.equal((await loadWithConfig({ oldFlashLayout: true })).app.oldFlashLayout, true);
    assert.equal((await loadWithConfig({ oldFlashLayout: false })).app.oldFlashLayout, false);
    assert.equal((await loadWithConfig({ oldFlashLayout: undefined })).app.oldFlashLayout, false);   // field absent
});
