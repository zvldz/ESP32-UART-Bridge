// Loads the real web UI scripts (utils.js + app.js) into a Node vm context with
// minimal stand-ins for Alpine, the DOM, fetch, storage, WebSocket and timers,
// so the store logic can be tested without a browser. Each call to load()
// returns a fresh, independent instance.
'use strict';

const fs = require('fs');
const path = require('path');
const vm = require('vm');

const ROOT = path.resolve(__dirname, '..', '..');
const UTILS_JS = path.join(ROOT, 'src', 'webui_src', 'utils.js');
// APP_JS lets a test run be pointed at another app.js (e.g. an older revision)
const APP_JS = process.env.APP_JS || path.join(ROOT, 'src', 'webui_src', 'app.js');

// Response for a mocked fetch: { status, json } or { status, text }
function makeResponse(spec) {
    const status = spec.status ?? 200;
    return {
        ok: status >= 200 && status < 300,
        status,
        json: async () => {
            if (spec.json === undefined) throw new Error('no json');
            return JSON.parse(JSON.stringify(spec.json));
        },
        text: async () => spec.text ?? JSON.stringify(spec.json ?? ''),
        headers: { get: () => 'application/json' },
    };
}

function load(options = {}) {
    const stores = {};
    const listeners = {};
    const requests = [];      // every fetch: { url, method, body }
    const timeouts = [];      // setTimeout callbacks, run with runTimeouts()
    const sockets = [];       // WebSocket instances
    const alerts = [];
    let confirmAnswer = options.confirm ?? true;
    const routes = Object.assign({}, options.routes || {});
    const storage = Object.assign({}, options.localStorage || {});

    const fetch = async (url, init = {}) => {
        requests.push({ url, method: (init.method || 'GET').toUpperCase(), body: init.body });
        const key = Object.keys(routes).find(k => url === k || url.startsWith(k + '?'));
        if (!key) return makeResponse({ json: {} });
        const route = routes[key];
        const spec = typeof route === 'function' ? route(url, init) : route;
        if (spec instanceof Error) throw spec;
        return makeResponse(spec);
    };

    class FakeWebSocket {
        constructor(url) {
            this.url = url;
            this.readyState = 0;
            this.sent = [];
            this.closed = false;
            sockets.push(this);
        }
        send(data) { this.sent.push(data); }
        close() { this.closed = true; this.readyState = 3; if (this.onclose) this.onclose({}); }
        // Test helpers
        open() { this.readyState = 1; if (this.onopen) this.onopen({}); }
        message(data) { if (this.onmessage) this.onmessage({ data }); }
        drop() { this.readyState = 3; if (this.onclose) this.onclose({}); }
    }

    const document = {
        hidden: false,
        addEventListener(type, fn) { (listeners[type] = listeners[type] || []).push(fn); },
        createElement: () => ({ style: {}, appendChild() {}, setAttribute() {}, click() {} }),
        getElementById: () => null,
        querySelector: () => null,
        body: { appendChild() {}, removeChild() {} },
    };

    const localStorage = options.localStorageThrows
        ? { getItem() { throw new Error('SecurityError'); }, setItem() { throw new Error('SecurityError'); } }
        : {
            getItem: k => (k in storage ? storage[k] : null),
            setItem: (k, v) => { storage[k] = String(v); },
            removeItem: k => { delete storage[k]; },
        };

    const Alpine = {
        store(name, obj) {
            if (obj !== undefined) { stores[name] = obj; return obj; }
            return stores[name];
        },
    };

    const context = {
        console: options.quiet === false ? console : { log() {}, warn() {}, error() {}, info() {} },
        document,
        window: null,
        location: { protocol: 'http:', host: '192.168.4.1', hostname: '192.168.4.1', origin: 'http://192.168.4.1', href: '' },
        navigator: { userAgent: 'node' },
        localStorage,
        fetch,
        WebSocket: FakeWebSocket,
        TextDecoder,
        Uint8Array, ArrayBuffer, Blob: class { constructor(parts) { this.parts = parts; } },
        URL: { createObjectURL: () => 'blob:x', revokeObjectURL() {} },
        FormData: class { constructor() { this.entries = []; } append(k, v) { this.entries.push([k, v]); } },
        XMLHttpRequest: class { open() {} send() {} addEventListener() {} },
        alert: msg => { alerts.push(String(msg)); },
        confirm: () => confirmAnswer,
        setTimeout: (fn, ms) => { timeouts.push({ fn, ms }); return timeouts.length; },
        clearTimeout() {},
        setInterval: () => 1,
        clearInterval() {},
        Date, Math, JSON, String, Number, Object, Array, Promise, Error, RegExp, Symbol, Map, Set,
        parseInt, parseFloat, isNaN, encodeURIComponent, decodeURIComponent,
        Alpine,
    };
    context.window = context;
    context.addEventListener = (type, fn) => { (listeners['window:' + type] = listeners['window:' + type] || []).push(fn); };
    vm.createContext(context);

    const run = file => vm.runInContext(fs.readFileSync(file, 'utf8') + '\n;this.Utils = typeof Utils !== "undefined" ? Utils : undefined;', context, { filename: file });
    run(UTILS_JS);
    run(APP_JS);
    (listeners['alpine:init'] || []).forEach(fn => fn());

    return {
        stores,
        app: stores.app,
        status: stores.status,
        crash: stores.crash,
        backup: stores.backup,
        firmware: stores.firmware,
        ui: stores.ui,
        Utils: context.Utils,
        context,
        requests,
        sockets,
        alerts,
        routes,
        setConfirm(v) { confirmAnswer = v; },
        runTimeouts() { const pending = timeouts.splice(0); pending.forEach(t => t.fn()); return pending.length; },
        // Wait for pending promise chains (mocked fetches resolve on the microtask queue)
        async settle() { for (let i = 0; i < 10; i++) await new Promise(r => setImmediate(r)); },
        lastRequest(urlPrefix) { return [...requests].reverse().find(r => r.url.startsWith(urlPrefix)); },
    };
}

// /api/config as the backend builds it (web_api.cpp populateApiConfig): roles are
// STRINGS, most other numbers are numbers. Override fields per test.
function apiConfig(overrides = {}) {
    return Object.assign({
        deviceName: 'ESP-Bridge', version: '2.30.0-alpha', arduinoVersion: '3.3.5', idfVersion: 'v5.5.1',
        oldFlashLayout: false,
        boardType: 's3zero', usbHostSupported: true, btSupported: false, bleSupported: false, uart2Available: true,
        pins: { d1Rx: 4, d1Tx: 5, d2Rx: 8, d2Tx: 9, d3Rx: 11, d3Tx: 12 },
        sbusMavlinkEnabled: false,
        baudrate: 115200, databits: 8, parity: 'none', stopbits: 1, flowcontrol: false, uart1InvertRx: false, uart1InvertTx: false,
        ssid: 'ESP-Bridge-ab12', password: '12345678', wifiApMode: 2, wifiMode: 0, wifiTxPower: 20, wifiApChannel: 1,
        mdnsHostname: 'ESP-Bridge-ab12', defaultHostname: 'ESP-Bridge-ab12',
        wifiNetworks: Array.from({ length: 5 }, () => ({ ssid: '', password: '', hidden: false })),
        usbMode: 'device',
        device1Role: '0', device2Role: '2', device3Role: '0', device4Role: '0', device5Role: '0',
        device1RoleName: 'UART', device2RoleName: 'USB', device3RoleName: 'Disabled', device4RoleName: 'Disabled',
        btSendRate: 50,
        device4TargetIp: '', device4Port: 14560, device4AutoBroadcast: false, device4UdpTimeout: 1000, device4OutRate: 50,
        device2SbusFormat: 0, device2OutRate: 50, device3SbusFormat: 0, device3OutRate: 50, device4SbusFormat: 0,
        device2CrsfFilter: 63, device4CrsfFilter: 63, device5CrsfFilter: 63,
        logLevelWeb: 1, logLevelUart: 1, logLevelNetwork: -1,
        protocolOptimization: 0, udpBatchingEnabled: true, mavlinkRouting: false, sbusTimingKeeper: false,
        rcTextFormat: 0,
        logDisplayCount: 95,
    }, overrides);
}

// Fresh instance with /api/config answered by apiConfig(overrides) and init() run
async function loadWithConfig(overrides = {}, options = {}) {
    const h = load(Object.assign({}, options, {
        routes: Object.assign({ '/api/config': { json: apiConfig(overrides) } }, options.routes || {}),
    }));
    await h.app.init();
    await h.settle();
    return h;
}

module.exports = { load, loadWithConfig, apiConfig };
