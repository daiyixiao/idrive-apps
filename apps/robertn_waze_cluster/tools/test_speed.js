// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Robert Nisipeanu
'use strict';
/**
 * speed_source: the SOME/IP reading -> km/h, the atomic shared file, and the
 * two channels (control socket + /dev/shm) that keep the self-drawn pod fed
 * while the app's page is hidden. A quiet signal must not keep an old number:
 * the app sends -1 and the tool shows two dashes.
 *
 *   node tools/test_speed.js
 */
const assert = require('assert');
const fs = require('fs');
const os = require('os');
const path = require('path');
const src = require('../src/speed_source.js');

const sleep = (ms) => new Promise((resolve) => setTimeout(resolve, ms));
function until(what, check, ms) {
    const deadline = Date.now() + (ms || 1000);
    return new Promise((resolve, reject) => {
        const poll = () => {
            if (check()) resolve();
            else if (Date.now() > deadline) reject(new Error(`timed out waiting for ${what}`));
            else setTimeout(poll, 5);
        };
        poll();
    });
}

let passed = 0;
async function check(name, fn) {
    await fn();
    passed++;
    console.log(`ok   ${name}`);
}

/* The signal is in 1/64 km/h; 65535 is the provider's "no reading". */
function fakeBuilders(raw, opts) {
    const o = opts || {};
    let notify = null;
    const field = {
        getValue: () => o.failRead ? Promise.reject(new Error('no provider')) : Promise.resolve({ speedVehicleCentreOfGravity: raw }),
        subscribe: (cb) => { notify = cb; return Promise.resolve(); },
    };
    return {
        builders: {
            buildTypedProxy: (iface, instance) => {
                assert.strictEqual(iface, src.IFACE);
                assert.strictEqual(instance, src.INSTANCE);
                return o.failBuild ? Promise.reject(new Error('no proxy')) : Promise.resolve({
                    init: () => Promise.resolve(),
                    waitUntilAvailable: () => Promise.resolve(),
                    [src.FIELD]: field,
                });
            },
        },
        notify: (v) => notify && notify(v),
    };
}

function fakeControl() {
    const sent = [];
    return {
        sent,
        control: { render: { send: (m) => sent.push(m) } },
    };
}

async function main() {
    await check('the signal scales 1/64 km/h into whole km/h', () => {
        assert.strictEqual(src.SCALE, 0.015625);
        assert.strictEqual(src.kmhOf({ speedVehicleCentreOfGravity: 4352 }), 68);
        assert.strictEqual(src.kmhOf({ speedVehicleCentreOfGravity: 0 }), 0);
        assert.strictEqual(src.kmhOf({ speedVehicleCentreOfGravity: 6400 }), 100);
    });
    await check('an invalid, missing or non-numeric reading is no speed', () => {
        assert.strictEqual(src.kmhOf({ speedVehicleCentreOfGravity: src.INVALID }), null);
        assert.strictEqual(src.kmhOf({}), null);
        assert.strictEqual(src.kmhOf(null), null);
        assert.strictEqual(src.kmhOf({ speedVehicleCentreOfGravity: -64 }), null);
        assert.strictEqual(src.kmhOf({ speedVehicleCentreOfGravity: Infinity }), null);
    });

    const file = path.join(os.tmpdir(), `woc-speed-test-${process.pid}`);
    await check('the shared file is written atomically, as a plain integer', () => {
        src.writeShared(68, file);
        assert.strictEqual(fs.readFileSync(file, 'utf8'), '68\n');
        assert.strictEqual(fs.existsSync(`${file}.tmp`), false, 'the temp file is renamed away');
        src.writeShared(null, file);
        assert.strictEqual(fs.readFileSync(file, 'utf8'), '-1\n');
    });

    await check('a live reading reaches both channels', async () => {
        const f = fakeBuilders(4352);
        const c = fakeControl();
        const w = src.watch(f.builders, c.control, null, { pollMs: 20 });
        await until('68 km/h sent', () => c.sent.some((m) => m.cmd === 'speed' && m.kmh === '68'));
        assert.strictEqual(w.speed(), 68);
        w.stop();
        const n = c.sent.length;
        await sleep(60);
        assert.strictEqual(c.sent.length, n, 'stop() ends the ticks');
    });

    await check('a subscribed change replaces the reading', async () => {
        const f = fakeBuilders(0);
        const c = fakeControl();
        const w = src.watch(f.builders, c.control, null, { pollMs: 20 });
        await until('first reading', () => w.speed() === 0);
        f.notify({ speedVehicleCentreOfGravity: 800 });
        await until('12.5 km/h sent, rounded to 13', () => c.sent.some((m) => m.kmh === '13'));
        w.stop();
    });

    await check('no SOME/IP proxy: dashes, no crash, warned once', async () => {
        const f = fakeBuilders(0, { failBuild: true });
        const c = fakeControl();
        let warned = 0;
        const w = src.watch(f.builders, c.control, { warn: () => warned++ }, { pollMs: 20 });
        await until('dashes sent', () => c.sent.some((m) => m.cmd === 'speed' && m.kmh === '-1'));
        await sleep(30);
        assert.strictEqual(warned, 1);
        assert.strictEqual(w.speed(), null);
        w.stop();
    });

    [file, src.SHARED_PATH, `${src.SHARED_PATH}.tmp`].forEach((p) => {
        try { fs.unlinkSync(p); } catch (e) { /* gone */ }
    });
    console.log(`${passed}/${passed} passed`);
}

main().then(() => process.exit(0), (e) => {
    console.log(`FAIL ${e && e.stack}`);
    process.exit(1);
});
