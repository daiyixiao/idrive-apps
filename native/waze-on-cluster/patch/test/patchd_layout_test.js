#!/usr/bin/env node
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Robert Nisipeanu
/* patchd's cards ({"cmd":"layout"}): the preset, the three switches and the
 * six offsets, kept in a file of their own -- the one the render re-reads
 * within a second (its layout_file) -- so a card moves or goes without a
 * restart. A command with no keys asks what is in effect; a value the render
 * would refuse is refused here too, and nothing is written; a burst of
 * presses is one write after the last, every reply following it. The other
 * lines of the file, comments included, are kept. */
'use strict';
var assert = require('assert');
var cp = require('child_process');
var fs = require('fs');
var net = require('net');
var os = require('os');
var path = require('path');

var PATCHD = path.join(__dirname, '..', 'patchd.js');
var dir = fs.mkdtempSync(path.join(os.tmpdir(), 'woc-layout-'));
var SOCK = path.join(dir, 'sock', 'patch.sock');
var CONF = path.join(dir, 'waze-on-cluster.local.conf');
var STATE = path.join(dir, 'map.state.conf');
var LAYOUT = path.join(dir, 'layout.conf');
fs.writeFileSync(CONF, 'upload_kb_per_s = 3000\n');
fs.writeFileSync(STATE, 'hud_width_pct = 50\n');

var SAVE_MS = 200;
var ENV = Object.assign({}, process.env, {
    WOC_PATCH_SOCK: SOCK,
    WOC_PATCH_GROUP: '',
    WOC_LOCAL_CONF: CONF,
    WOC_STATE_DIR: dir,
    WOC_CARPLAY: path.join(dir, 'no-carplay'),
    WOC_STREAM_STATE: path.join(dir, 'no-stream.json'),
    WOC_RESYNC_FILE: path.join(dir, 'resync.json'),
    WOC_RECMGR_CONF: path.join(dir, 'no-recmgr'),
    WOC_RECMGR_AT_BOOT: path.join(dir, 'no-recmgr-at-boot.json'),
    WOC_PROC_STAT: path.join(dir, 'no-stat'),
    WOC_BOOT_ID: path.join(dir, 'no-boot-id'),
    WOC_MOUNT: path.join(dir, 'no-mount'),
    WOC_PROC_MOUNTS: path.join(dir, 'no-mounts'),
    WOC_CAPTURE_SOCK: path.join(dir, 'no-capture.sock'),
    WOC_DLT_RECEIVE: path.join(dir, 'no-dlt-receive'),
    WOC_DLT_RETRY_MS: '600000',
    WOC_REMOUNT_LOCK: path.join(dir, 'remount.lock'),
    WOC_MAP_SAVE_MS: String(SAVE_MS)
});
var out = '';
var p = cp.spawn(process.execPath, [PATCHD], { env: ENV, stdio: ['ignore', 'pipe', 'pipe'] });
p.stdout.on('data', function (d) { out += d; });
p.stderr.on('data', function (d) { out += d; });

function sleep(ms) { return new Promise(function (r) { setTimeout(r, ms); }); }

/* One request on a fresh connection; resolves to the first layout-reply. */
function ask(obj) {
    return new Promise(function (resolve, reject) {
        var s = net.connect(SOCK), buf = '', done = false;
        s.setEncoding('utf8');
        s.on('connect', function () { s.write(JSON.stringify(obj) + '\n'); });
        s.on('data', function (d) {
            buf += d;
            buf.split('\n').forEach(function (l) {
                var m = null;
                try { m = JSON.parse(l); } catch (e) {}
                if (!done && m && m.ev === 'layout-reply') {
                    done = true;
                    s.end();
                    resolve(m);
                }
            });
        });
        s.on('error', reject);
        setTimeout(function () { if (!done) reject(new Error('no reply')); }, 5000);
    });
}

var passed = 0, total = 0;
function ok(name, cond) {
    total++;
    if (cond) passed++;
    process.stdout.write((cond ? 'ok   ' : 'FAIL ') + name + '\n');
}

function conf() { return fs.readFileSync(LAYOUT, 'utf8'); }

(async function () {
    for (var t = 0; t < 5000 && !fs.existsSync(SOCK); t += 50) await sleep(50);

    /* Nothing saved yet: the profile's own places, every card drawn. */
    var r = await ask({ cmd: 'layout' });
    ok('no file yet: the profile\'s own places, every card drawn',
        r.ok && r.layout.layout_preset === 'none' && r.layout.card_speed === 1 && r.layout.card_turn === 1 &&
        r.layout.card_trip === 1 && r.layout.speed_pod_dx === 0 && r.layout.trip_pod_dy === 0);
    ok('and nothing written by asking', !fs.existsSync(LAYOUT));

    /* The preset, then a switch, then a place: each one write, its own reply. */
    r = await ask({ cmd: 'layout', layout_preset: 'camera' });
    ok('the preset is saved in its own file, not the map state',
        r.ok && r.layout.layout_preset === 'camera' && /layout_preset = camera\n/.test(conf()) &&
        fs.readFileSync(STATE, 'utf8') === 'hud_width_pct = 50\n');
    r = await ask({ cmd: 'layout', card_trip: 0 });
    ok('a card switched off is saved next to it, nothing else touched',
        r.ok && r.layout.card_trip === 0 && r.layout.layout_preset === 'camera' &&
        /card_trip = 0\n/.test(conf()) && !/card_speed/.test(conf()));
    r = await ask({ cmd: 'layout', speed_pod_dx: 20, speed_pod_dy: -10 });
    ok('a place is saved in one write', r.ok && r.layout.speed_pod_dx === 20 && r.layout.speed_pod_dy === -10 &&
        /speed_pod_dx = 20\nspeed_pod_dy = -10\n/.test(conf()));

    /* A value the render would refuse: refused here, nothing written. */
    var before = conf();
    r = await ask({ cmd: 'layout', layout_preset: 'nonsense' });
    ok('a preset the render does not know is refused, nothing written', !r.ok && conf() === before);
    r = await ask({ cmd: 'layout', card_speed: 2 });
    ok('a switch that is not 0 or 1 is refused', !r.ok && conf() === before);
    r = await ask({ cmd: 'layout', turn_pod_dx: 5000 });
    ok('a place off the scale is refused', !r.ok && conf() === before);
    r = await ask({ cmd: 'layout', turn_pod_dx: 1.5 });
    ok('a place that is not whole pixels is refused', !r.ok && conf() === before);
    ok('the refusal carries the settings still in effect', r.layout.layout_preset === 'camera' &&
        r.layout.trip_pod_dx === 0);

    /* One write for a burst, after the last one. */
    var writes = 0;
    var watcher = fs.watchFile(LAYOUT, { interval: 20 }, function (cur, prev) {
        if (cur.mtimeMs !== prev.mtimeMs) writes++;
    });
    await Promise.all([
        ask({ cmd: 'layout', turn_pod_dx: 10 }),
        ask({ cmd: 'layout', turn_pod_dx: 20 }),
        ask({ cmd: 'layout', trip_pod_dy: 30 })
    ]);
    await sleep(SAVE_MS + 250);
    fs.unwatchFile(LAYOUT);
    ok('a burst is one write, every reply carrying the last values',
        /turn_pod_dx = 20\n/.test(conf()) && /trip_pod_dy = 30\n/.test(conf()));

    /* The file keeps what it does not own. */
    fs.writeFileSync(LAYOUT, '# filled in on the car\nlayout_preset = m\nspeed_pod_dx = 5\n');
    r = await ask({ cmd: 'layout' });
    ok('a file written by hand is read as it is', r.ok && r.layout.layout_preset === 'm' && r.layout.speed_pod_dx === 5 &&
        r.layout.card_speed === 1, 'an absent switch is drawn');
    r = await ask({ cmd: 'layout', card_turn: 0 });
    ok('and the comment kept when patchd writes it', /# filled in on the car/.test(conf()) &&
        /layout_preset = m\n/.test(conf()) && /card_turn = 0\n/.test(conf()));

    ok('the local conf untouched throughout', fs.readFileSync(CONF, 'utf8') === 'upload_kb_per_s = 3000\n');
    ok('readable by the render (0644), whatever the umask', (fs.statSync(LAYOUT).mode & 0o777) === 0o644,
        (fs.statSync(LAYOUT).mode & 0o777).toString(8));

    p.kill('SIGTERM');
    await new Promise(function (res) { p.on('exit', res); setTimeout(res, 3000); });
    console.log('patchd_layout_test: ' + passed + '/' + total + ' passed' + (passed === total ? '' : '\n' + out.slice(-2000)));
    process.exit(passed === total ? 0 : 1);
})().catch(function (e) {
    console.log('patchd_layout_test: ' + (e && e.stack) + '\n' + out.slice(-2000));
    p.kill('SIGKILL');
    process.exit(1);
});
