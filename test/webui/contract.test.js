// Contract between the web UI (app.js) and the backend (src/web/web_api.cpp):
// every field the UI saves is parsed by /save, every field /save parses is sent
// by the UI, and every field the UI reads from /api/config and /api/status is
// produced by the backend. A field on only one side is a setting that silently
// does nothing (or is never shown).
'use strict';

const test = require('node:test');
const assert = require('node:assert/strict');
const fs = require('fs');
const path = require('path');
const { loadWithConfig } = require('./harness');

const ROOT = path.resolve(__dirname, '..', '..');
const API = fs.readFileSync(path.join(ROOT, 'src', 'web', 'web_api.cpp'), 'utf8').replace(/\r\n/g, '\n');
const APP = fs.readFileSync(process.env.APP_JS || path.join(ROOT, 'src', 'webui_src', 'app.js'), 'utf8').replace(/\r\n/g, '\n');

// Body of a top-level C++ function: from its signature to the first "\n}"
function cppFunction(signature) {
    const start = API.indexOf(signature);
    assert.ok(start >= 0, `${signature} not found in web_api.cpp`);
    return API.slice(start, API.indexOf('\n}', start));
}

// Body of a JS method in app.js (by its opening line), up to the method's closing brace
function jsMethod(opening, nth = 0) {
    let start = -1;
    for (let i = 0; i <= nth; i++) start = APP.indexOf(opening, start + 1);
    assert.ok(start >= 0, `${opening} not found in app.js`);
    let depth = 0;
    for (let i = APP.indexOf('{', start); i < APP.length; i++) {
        if (APP[i] === '{') depth++;
        else if (APP[i] === '}' && --depth === 0) return APP.slice(start, i + 1);
    }
    throw new Error('unbalanced ' + opening);
}

const keysOf = (text, re) => new Set([...text.matchAll(re)].map(m => m[1]));
const minus = (a, b) => [...a].filter(x => !b.has(x)).sort();

const saveParsed = keysOf(cppFunction('void handleSaveJson('), /doc\["([A-Za-z0-9_]+)"\]/g);
const configSent = keysOf(cppFunction('static void populateApiConfig('), /doc\["([A-Za-z0-9_]+)"\]/g);
const PIPELINE = fs.readFileSync(path.join(ROOT, 'src', 'protocols', 'protocol_pipeline.cpp'), 'utf8');
// /api/status = populateApiStatus() plus the protocol statistics the pipeline appends
const statusSent = new Set([...keysOf(cppFunction('static void populateApiStatus('), /doc\["([A-Za-z0-9_]+)"\]/g),
    ...keysOf(PIPELINE, /doc\["(protocolStats)"\]/g)]);

// Device 2 SBUS output is binary-only in the UI (README; text over USB is its own
// role). The backend still accepts and reports the UART2 text format (settable by
// config import), and a UI save leaves it untouched because the field is not sent
const D2_FORMAT = ['device2_sbus_format', 'device2SbusFormat'];

test('every field the UI saves is parsed by /save', async () => {
    const h = await loadWithConfig({});
    const sent = new Set(Object.keys(h.app._buildJsonData()));
    assert.deepEqual(minus(sent, saveParsed), [], 'UI sends fields /save ignores');
});

test('every field /save parses is sent by the UI', async () => {
    // Sent only for some roles (CRSF text outputs) - check them with those roles set
    const h = await loadWithConfig({ device1Role: '2', device2Role: '7', device4Role: '5', device5Role: '3', bleSupported: true });
    const sent = new Set(Object.keys(h.app._buildJsonData()));
    assert.deepEqual(minus(saveParsed, new Set([...sent, ...D2_FORMAT])), [], '/save parses fields the UI never sends');
});

test('every /api/config field init() reads is produced by the backend', () => {
    const read = keysOf(jsMethod('        async init() {'), /\bdata\.([A-Za-z0-9_]+)/g);
    // Accepted alternative spellings the loader falls back to
    const legacy = new Set(['device4TargetIP', 'device4TargetPort']);
    assert.deepEqual(minus(read, new Set([...configSent, ...legacy])), [], 'init() reads fields /api/config never sends');
});

test('every /api/config field is used by the UI', () => {
    const used = keysOf(APP, /\bdata\.([A-Za-z0-9_]+)/g);
    assert.deepEqual(minus(configSent, new Set([...used, ...D2_FORMAT])), [], '/api/config sends fields nobody reads');
});

test('every /api/status field the status store reads is produced by the backend', () => {
    const read = keysOf(jsMethod('        async fetchStatus() {', 0), /\bdata\.([A-Za-z0-9_]+)/g);
    assert.deepEqual(minus(read, statusSent), [], 'fetchStatus() reads fields /api/status never sends');
});
