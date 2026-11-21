// Read-only front-camera traffic sign probe. Never calls a method: it only
// subscribes to the one event the interface declares and decodes it.
//
//   de.bmw.environmentalmodel.SignRecognitionFrontCamera
//     event TrafficSignRecognitionFrontCamera (id 32769), instance 1
//     trafficSignRecognition.speedLimitUnit  KM_H / MPH
//     trafficSign[20] { type: SPEED_LIMIT 5, WITHDRAWAL_SPEED_LIMIT 3, value, ... }
//
// This is the cluster's own limit: KAFAS sees the sign. Run on the unit:
//   node /tmp/sign_dump.js [seconds]
'use strict';
var fs = require('fs');
var someip = require('/usr/lib/someip.node');
var pmgSchema = require('/var/opt/waze-on-cluster/current/pmg_schema.js');

var IFACES = '/etc/oap/someip/someip-interfaces.json';
var SIGN = 'de.bmw.environmentalmodel.SignRecognitionFrontCamera';
var EV = 'TrafficSignRecognitionFrontCamera';
var LISTEN_S = parseInt(process.argv[2] || '20', 10);
var CALL_MS = 1500;

var TYPES = { 3: 'WITHDRAWAL_SPEED_LIMIT', 5: 'SPEED_LIMIT', 6: 'WITHDRAWAL_SPEED_LIMIT_2_DIGITS',
              7: 'WITHDRAWAL_SPEED_LIMIT_3_DIGITS', 255: 'SIGNAL_UNFILLED' };
var FORMS = { 2: 'ROUND', 3: 'TRIANGLE', 4: 'RECTANGLE', 5: 'DIAMOND' };

function short(v) {
    var s = JSON.stringify(v);
    return s === undefined ? String(v) : (s.length > 400 ? s.slice(0, 400) + '...' : s);
}
function num(v) { return typeof v === 'number' ? v : Number(v); }

/* The limit in km/h from one notification, or 0: the newest SPEED_LIMIT sign
 * wins, a withdrawal (end of limit) clears it. */
function limitOf(p) {
    if (!p || !p.trafficSignRecognition) return 0;
    var unit = num(p.trafficSignRecognition.speedLimitUnit);
    var list = Array.isArray(p.trafficSign) ? p.trafficSign : [];
    var best = null, cleared = null;
    list.forEach(function (s) {
        if (!s) return;
        var t = num(s.type), v = num(s.value), ts = num(s.timestampSec || s.timestamp || 0);
        if (t === 5 && v > 0 && v <= 250) { if (!best || ts >= best.ts) best = { v: v, ts: ts }; }
        if (t === 3 || t === 255) { if (!cleared || ts >= cleared.ts) cleared = { ts: ts }; }
    });
    if (best && (!cleared || best.ts >= cleared.ts)) return unit === 2 ? Math.round(best.v * 1.609344) : best.v;
    return 0;
}

function line(p) {
    var r = (p && p.trafficSignRecognition) || {};
    var unit = num(r.speedLimitUnit) === 2 ? 'MPH' : 'KM_H';
    var list = Array.isArray(p && p.trafficSign) ? p.trafficSign : [];
    var signs = list.filter(function (s) { return s && num(s.value) > 0 && num(s.type) !== 255; })
        .map(function (s) {
            return (TYPES[num(s.type)] || ('type' + s.type)) + '=' + num(s.value) +
                   (FORMS[num(s.trafficSignForm)] ? '/' + FORMS[num(s.trafficSignForm)] : '');
        }).join(' ');
    return 'unit=' + unit + ' n=' + (r.numberSigns !== undefined ? r.numberSigns : '?') +
           ' qualifier=' + (p && p.eventDataQualifier) + ' limit=' + limitOf(p) +
           (signs ? ' [' + signs + ']' : ' []');
}

Promise.resolve(pmgSchema(JSON.parse(fs.readFileSync(IFACES, 'utf8')), SIGN)).then(function (schema) {
    console.log('SCHEMA events=' + Object.keys(schema.events || {}) + ' fields=' + Object.keys(schema.fields || {}) +
                ' instances=' + JSON.stringify(schema.instances || {}));
    return Promise.resolve(someip.buildProxy(schema, '1')).then(function (p) {
        return p.init().then(function () { return p; });
    });
}).then(function (proxy) {
    var n = 0;
    return Promise.resolve(proxy.subscribe({ name: EV, onReceive: function (v) {
        n++;
        console.log('SIGN ' + line(v));
        if (n <= 3) console.log('RAW ' + short(v));
    } })).catch(function (e) { console.log('SUBSCRIBE_ERR ' + e); })
      .then(function () {
          console.log('LISTENING ' + LISTEN_S + 's');
          return new Promise(function (resolve) { setTimeout(resolve, LISTEN_S * 1000); });
      }).then(function () { console.log('DONE count=' + n); process.exit(0); });
}).catch(function (e) { console.log('ERR ' + (e && e.stack || e)); process.exit(1); });
