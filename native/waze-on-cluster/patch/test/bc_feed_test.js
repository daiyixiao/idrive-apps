#!/usr/bin/env node
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 FullView contributors
'use strict';

var assert = require('assert');
var fs = require('fs');
var os = require('os');
var path = require('path');
var bc = require('../bc_feed.js');

var passed = 0, total = 0;
function ok(name, cond) {
    total++;
    if (cond) passed++;
    process.stdout.write((cond ? 'ok   ' : 'FAIL ') + name + '\n');
}

/* 1. Stalk bitmask 0x40 short press (<= 1200ms) cycles trip -> tpms -> media -> off -> trip */
(function () {
    var emits = [];
    var sm = bc.createStateMachine('trip', function (snap, reason) {
        emits.push({ page: snap.page, reason: reason });
    });
    ok('initial page is trip', sm.state().page === 'trip');

    /* Other stalk bits (left turn 0x01, high beam 0x04) must not trigger BC. */
    sm.onStalk({ operationColumnStalks: 0x01 }, 1000);
    sm.onStalk({ operationColumnStalks: 0x00 }, 1100);
    ok('non-BC stalk bits ignored', sm.state().page === 'trip' && emits.length === 0);

    /* Short press 1: trip -> tpms */
    sm.onStalk({ operationColumnStalks: 0x40 }, 2000);
    sm.onStalk({ operationColumnStalks: 0x00 }, 2250);
    ok('short press 250ms cycles trip -> tpms', sm.state().page === 'tpms' && emits.length === 1);

    /* Short press 2 at boundary 1200ms: tpms -> media */
    sm.onStalk({ operationColumnStalks: 0x40 }, 3000);
    sm.onStalk({ operationColumnStalks: 0x00 }, 4200);
    ok('short press 1200ms cycles tpms -> media', sm.state().page === 'media');

    /* Long press 1201ms: ignored to preserve OEM trip reset */
    sm.onStalk({ operationColumnStalks: 0x40 }, 5000);
    sm.onStalk({ operationColumnStalks: 0x00 }, 6201);
    ok('long press > 1200ms is ignored', sm.state().page === 'media');

    /* Short presses: media -> off -> trip */
    sm.onStalk({ operationColumnStalks: 0x40 }, 7000);
    sm.onStalk({ operationColumnStalks: 0x00 }, 7150);
    ok('cycles media -> off', sm.state().page === 'off');
    sm.onStalk({ operationColumnStalks: 0x40 }, 8000);
    sm.onStalk({ operationColumnStalks: 0x00 }, 8150);
    ok('cycles off -> trip', sm.state().page === 'trip');
    sm.dispose();
})();

/* 2. KombiIF / TPMS / Media parsing */
(function () {
    var k1 = bc.parseKombi('statusBordcomputerTravelData', { distance: 123.4, drivingTimeMinutes: 95 });
    ok('KombiIF travel data parsed', k1 && k1.trip_km_x10 === 1234 && k1.drive_min === 95);
    var k2 = bc.parseKombi('consumptionAverage1BC1', { value: 8.4 });
    var k3 = bc.parseKombi('consumptionAverageElectricBC1', { value: 16.2 });
    var k4 = bc.parseKombi('statusRangeTankStatus', { range: 420 });
    var k5 = bc.parseKombi('displayRangeElectricVehicle', { range: 48 });
    ok('KombiIF consumption & range parsed',
        k2.fuel_x10 === 84 && k3.elec_x10 === 162 && k4.range_km === 420 && k5.ev_range_km === 48);

    var t1 = bc.parseTpms('statusTargetTyrePressure', [2.4, 2.4, 2.4, 2.4]);
    var t2 = bc.parseTpms('statusTyrePressure', [240, 240, 175, 245], t1.tpms_target);
    var t3 = bc.parseTpms('statusTyreTemperature', [28, 29, 34, 27]);
    ok('TPMS pressure normalized & RL low-pressure flagged',
        t1.tpms_target[0] === 240 && t2.tpms_p[2] === 175 &&
        t2.tpms_w[0] === 0 && t2.tpms_w[2] === 1 && t3.tpms_t[2] === 34);

    var m1 = bc.parseMedia({ title: '晴天\nLive', artist: '周杰伦', playbackState: 'PLAYING', position: 65, duration: 240 });
    ok('Media metadata parsed and sanitized',
        m1.title === '晴天 Live' && m1.artist === '周杰伦' && m1.playing === 1 &&
        m1.pos_s === 65 && m1.dur_s === 240);

    var rk1 = bc.parseKombi('statusBordcomputerTravelData', { rideDurationHours: 1, rideDurationMinutes: 30, wayPassed: 16 });
    var rk2 = bc.parseKombi('statusConsumptionAverageElectricVehicle', { consumptionAverageElectricVehicleBC1: 175 });
    var rk3 = bc.parseKombi('displayRangeElectricVehicle', { displayRangeElectricVehicle: 372 });
    ok('Real ID7 KombiIF payloads parsed',
        rk1.trip_km_x10 === 160 && rk1.drive_min === 90 && rk2.elec_x10 === 175 && rk3.ev_range_km === 372);

    var rt1 = bc.parseTpms('statusTargetTyrePressure', { targetPressureTyreFLH: 25, targetPressureTyreFRH: 25, targetPressureTyreRLH: 29, targetPressureTyreRRH: 29 });
    var rt2 = bc.parseTpms('statusTyrePressure', { actualValuePressureTyreFLH: 25, actualValuePressureTyreFRH: 25, actualValuePressureTyreRLH: 25, actualValuePressureTyreRRH: 26 }, rt1.tpms_target);
    var rt3 = bc.parseTpms('statusTyreTemperature', { actualValueTemperatureTyreFLH: 60, actualValueTemperatureTyreFRH: 59, actualValueTemperatureTyreRLH: 60, actualValueTemperatureTyreRRH: 59 });
    ok('Real ID7 TPMS payloads parsed (offset -50C & target diff)',
        rt1.tpms_target[2] === 290 && rt2.tpms_p[0] === 250 && rt2.tpms_w[0] === 0 && rt2.tpms_w[2] === 1 && rt3.tpms_t[0] === 10 && rt3.tpms_t[1] === 9);

    var rm1 = bc.parseMedia([
        { key: 'ARTIST', value: { stringValue: '望故乡' } },
        { key: 'TITLE', value: { stringValue: '稻香' } },
        { key: 'COVER_FILE', value: { stringValue: '/tmp/cover_art.jpg' } }
    ]);
    var rm2 = bc.parseMedia({ elapsed: 8438, total: 248139 });
    var rm3 = bc.parseMedia('PLAYER_STATE_PLAY');
    ok('Real ID7 MediaPlayer payloads parsed',
        rm1.title === '稻香' && rm1.artist === '望故乡' &&
        rm1.cover_file === '/tmp/cover_art.jpg' &&
        rm2.pos_s === 8 && rm2.dur_s === 248 && rm3.playing === 1);
})();

/* 3. Throttling <= 1 Hz for data updates */
(function () {
    var emits = 0;
    var sm = bc.createStateMachine('trip', function () { emits++; });
    sm.updateData({ range_km: 400 }, 10000);
    sm.updateData({ range_km: 399 }, 10200);
    sm.updateData({ range_km: 398 }, 10400);
    ok('rapid data updates throttled to 1 immediate emit within 1s window', emits === 1);
    sm.updateData({ range_km: 397 }, 11100);
    ok('next update >= 1000ms emits immediately', emits === 2);

    var shared = bc.formatSharedFile(sm.state());
    ok('formatSharedFile emits key=value lines',
        shared.indexOf('page=trip\n') >= 0 && shared.indexOf('range_km=397\n') >= 0 &&
        shared.indexOf('cover_rev=0\n') >= 0);
    sm.dispose();
})();

/* 4. Cover art single/multi-chunk reassembly and deduplication */
(function () {
    var tmpCover = path.join(os.tmpdir(), 'bc_feed_cover_test_' + process.pid);
    var revs = [];
    var cm = bc.createCoverManager({
        coverPath: tmpCover,
        onRev: function (r) { revs.push(r); }
    });
    var sample1 = Buffer.from([0x89, 0x50, 0x4e, 0x47, 1, 2, 3, 4, 5, 6]);
    var okSingle = cm.feedCoverArt({ coverArt: sample1, coverArtId: '10', trackId: '1', totalSize: sample1.length, offset: 0 }, 1000);
    ok('single-chunk coverArt writes file and increments rev',
        okSingle && cm.rev() === 1 && Buffer.compare(fs.readFileSync(tmpCover), sample1) === 0);

    var dup = cm.feedCoverArt({ coverArt: sample1, coverArtId: '10', trackId: '1', totalSize: sample1.length, offset: 0 }, 1100);
    ok('duplicate coverArt payload is deduplicated', !dup && cm.rev() === 1);

    var partA = Buffer.from([0xff, 0xd8, 0xff, 0xe0, 10, 20]);
    var partB = Buffer.from([30, 40, 0xff, 0xd9]);
    var full2 = Buffer.concat([partA, partB]);
    var mid = cm.feedCoverArt({ coverArt: partA, coverArtId: '11', trackId: '2', totalSize: full2.length, offset: 0 }, 1200);
    var fin = cm.feedCoverArt({ coverArt: partB, coverArtId: '11', trackId: '2', totalSize: full2.length, offset: partA.length }, 1250);
    ok('multi-chunk coverArt reassembles and writes complete file',
        !mid && fin && cm.rev() === 2 && Buffer.compare(fs.readFileSync(tmpCover), full2) === 0);

    cm.feedCoverArt({ coverArt: Buffer.alloc(0), totalSize: 0 }, 1300);
    ok('empty coverArt (totalSize=0) clears cover file and resets rev',
        cm.rev() === 0 && !fs.existsSync(tmpCover));
    try { if (fs.existsSync(tmpCover)) fs.unlinkSync(tmpCover); } catch (e) {}
})();

console.log('bc_feed_test: ' + passed + '/' + total + ' passed');
assert.strictEqual(passed, total);
