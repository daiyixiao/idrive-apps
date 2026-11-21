// The road's speed limit, read from the car, for the overspeed rim.
//
// The instrument panel paints a speed-limit roundel. It is the fused verdict
// of the front camera and the built-in map, and it comes over SOME/IP as
// de.bmw.dass.TrafficSignRecognition (sid 13632, instance 1). Every other
// candidate refuses on this unit -- FASuS 46350 statusNextSpeedLimitRecognition,
// TrafficSignDisplayControl 13301 displaySpeedLimitAndNoPassingRestriction and
// SettingsDriverAssistanceFunctions 12373 all answer "Service unavailable" --
// while this one answers availability: true and broadcasts. So this is the
// only interface that carries the number the driver already sees, and it is
// what the rim must follow rather than anything typed in by hand.
//
// The payload (one event, TrafficSignRecognition):
//
//   presentClassLimitSpeed      enum, the interface's own table:
//                               1..28 -> 5..140 km/h in steps of 5,
//                               30 -> 150, 0 -> all restrictions lifted,
//                               29 -> Gong, 254 unavailable, 255 unfilled
//   presentWithdrawalLimitSpeed enum: 0 unavailable, 1 in force, 2 lifted,
//                               3 invalid
//   countryCodingTrafficSign    5 CHINA_SURE, 6 CHINA_UNSURE
//   unitOfMeasurementSpeedLimit 0 KM_S_H
//
// Nothing is ever written to the car: this subscribes and publishes what it
// read into /dev/shm/waze-on-cluster-limit, which the native tool polls once
// a second (limit_read_shared -> SpeedStore::set_limit). The tool keeps a
// limit until it is rewritten, so a writer that stops would leave a sign on
// the panel for a road the car has left; this clears its own file after
// SILENT_MS without an update.
//
// Run as root: /etc/vsomeip/0_0 is an empty deny, so root is granted every
// service. The feed only ever reads.
'use strict';

var fs = require('fs');
var someip = require('/usr/lib/someip.node');
var pmgSchema = require('./pmg_schema.js');

var IFACES = '/etc/oap/someip/someip-interfaces.json';
var TSR = 'de.bmw.dass.TrafficSignRecognition';
var TSR_INSTANCE = '1';
var TSR_EVENT = 'TrafficSignRecognition';
var OUT = '/dev/shm/waze-on-cluster-limit';
var RETRY_MS = 5000;        /* the provider can still be coming up */
var SILENT_MS = 45000;      /* no event for this long: the limit is stale */
var CHECK_MS = 5000;

/* The interface's value table, verbatim: _5 = 1, _40 = 8, _140 = 28, _150 = 30. */
function classLimitKmh(c) {
    if (typeof c !== 'number' || !isFinite(c)) return 0;
    if (c >= 1 && c <= 28) return 5 + (c - 1) * 5;
    if (c === 30) return 150;
    return 0;               /* 0 lifted, 29 gong, 254 unavailable, 255 unfilled */
}

/* 0 means "no limit known", which is also what the tool reads out of a file
 * holding an out-of-range integer. */
function limitOf(v) {
    if (!v) return 0;
    var w = Number(v.presentWithdrawalLimitSpeed);
    if (w === 2) return 0;  /* the restriction was lifted */
    if (w !== 1) return 0;  /* 0 unavailable, 3 invalid, anything else */
    return classLimitKmh(Number(v.presentClassLimitSpeed));
}

/* A rename keeps the tool from reading a half-written number. /dev/shm is
 * world writable, so this needs no permission the unit does not have. */
function writeShared(kmh) {
    var tmp = OUT + '.tmp';
    try {
        fs.writeFileSync(tmp, String(kmh) + '\n', { mode: 0o644 });
        fs.renameSync(tmp, OUT);
    } catch (err) {
        /* the next event rewrites it */
    }
}

var catalog = null;
function loadCatalog() {
    if (!catalog) catalog = JSON.parse(fs.readFileSync(IFACES, 'utf8'));
    return catalog;
}

var proxy = null;
var connecting = false;
var lastKmh = null;
var lastAt = 0;

function publish(v, why) {
    var kmh = limitOf(v);
    lastAt = Date.now();
    if (kmh === lastKmh) return;
    lastKmh = kmh;
    writeShared(kmh);
    console.log('limit ' + (kmh ? kmh + ' km/h' : 'none') +
                ' (' + why + ': withdrawal=' + (v && v.presentWithdrawalLimitSpeed) +
                ' class=' + (v && v.presentClassLimitSpeed) +
                ' country=' + (v && v.countryCodingTrafficSign) + ')');
}

function attach() {
    if (connecting) return;
    connecting = true;
    proxy = null;
    Promise.resolve()
        .then(function () { return pmgSchema(loadCatalog(), TSR); })
        .then(function (schema) {
            return Promise.resolve(someip.buildProxy(schema, TSR_INSTANCE))
                .then(function (p) { return p.init().then(function () { return p; }); });
        })
        .then(function (p) {
            proxy = p;
            return p.subscribe({ name: TSR_EVENT, onReceive: function (v) { publish(v, 'event'); } });
        })
        .then(function () {
            connecting = false;
            console.log('subscribed to ' + TSR + '.' + TSR_EVENT);
        })
        .catch(function (err) {
            connecting = false;
            proxy = null;
            console.log('subscribe failed: ' + err + '; retrying in ' + RETRY_MS / 1000 + 's');
            setTimeout(attach, RETRY_MS);
        });
}

/* The tool holds whatever the file says, so a provider that goes quiet must
 * not leave its last sign up. Clearing also hands the rim back to the
 * guidance feed's own limit, which has a nav_active gate of its own. */
setInterval(function () {
    if (lastKmh && Date.now() - lastAt > SILENT_MS) {
        lastKmh = 0;
        writeShared(0);
        console.log('limit none (silent for ' + SILENT_MS / 1000 + 's)');
    }
}, CHECK_MS);

attach();
