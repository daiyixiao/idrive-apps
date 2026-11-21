// Read-only probe for the cluster's own speed limit, from the assistant
// system that paints the roundel on the instrument panel (FASuS, service
// 46350, instance 1). Never calls a setter.
//
//   field statusNextSpeedLimitRecognition (getter 4, event 32772)
//     nextClassLimitSpeed   Enum 1..30 -> 5..150 km/h, 254 unavailable,
//                           255 unfilled, 0 = all restrictions lifted
//     nextWithdrawalLimitSpeed  Enum 0..3 (0 unavailable, 1 restriction,
//                           2 lifted, 3 invalid)
//   field statusSLITextMessage (getter 8, event 32776)  SLI_TEXT_1..6
//   field statusRoadSignConfigStatus (getter 7, event 32775)
//     countryCodingTrafficSign CHINA_SURE 5 / CHINA_UNSURE 6, unit KM_S_H 0
//
// Run on the unit:  node /tmp/fas_limit_probe.js [seconds]
'use strict';
var fs = require('fs');
var someip = require('/usr/lib/someip.node');
var pmgSchema = require('/var/opt/waze-on-cluster/current/pmg_schema.js');

var IFACES = '/etc/oap/someip/someip-interfaces.json';
var FAS = 'de.bmw.infotainment.fasus.FASuS';
var FIELDS = ['statusNextSpeedLimitRecognition', 'statusSLITextMessage', 'statusRoadSignConfigStatus'];
var LISTEN_S = parseInt(process.argv[2] || '25', 10);

// Enum -> km/h, straight from the interface's own value table.
function classToKmh(c) {
    if (c >= 1 && c <= 28) return 5 + (c - 1) * 5;   // 1..28 -> 5..140
    if (c === 30) return 150;
    return 0;                                        // 0/29/254/255: no limit
}
function withdrawalName(w) {
    return { 0: 'NICHT_VERFUEGBAR', 1: 'BESCHRAENKUNG', 2: 'AUFHEBUNG', 3: 'UNGUELTIG' }[w] || ('W' + w);
}
function num(v) { return typeof v === 'number' ? v : Number(v); }
function short(v) {
    var s = JSON.stringify(v);
    return s === undefined ? String(v) : (s.length > 500 ? s.slice(0, 500) + '...' : s);
}

function report(name, v) {
    if (name === 'statusNextSpeedLimitRecognition') {
        var w = num(v && v.nextWithdrawalLimitSpeed), c = num(v && v.nextClassLimitSpeed);
        console.log('FAS limit: next=' + withdrawalName(w) + ' class=' + c + ' -> ' + classToKmh(c) + ' km/h');
    } else if (name === 'statusRoadSignConfigStatus') {
        console.log('FAS signcfg: country=' + (v && v.countryCodingTrafficSign) +
                    ' unit=' + (v && v.unitOfMeasurementSpeedLimit));
    } else {
        console.log('FAS ' + name + ': ' + short(v));
    }
    console.log('FAS RAW ' + name + ' ' + short(v));
}

Promise.resolve(pmgSchema(JSON.parse(fs.readFileSync(IFACES, 'utf8')), FAS)).then(function (schema) {
    console.log('SCHEMA instances=' + JSON.stringify(schema.instances || {}) +
                ' fields=' + Object.keys(schema.fields || {}).join(','));
    return Promise.resolve(someip.buildProxy(schema, '1')).then(function (p) {
        return p.init().then(function () { return p; });
    });
}).then(function (proxy) {
    var got = 0;
    var subs = FIELDS.map(function (f) {
        return Promise.resolve(proxy.subscribe({ name: f, onReceive: function (v) {
            got++; report(f, v);
        } })).catch(function (e) { console.log('SUBSCRIBE_ERR ' + f + ': ' + e); });
    });
    return Promise.all(subs).then(function () {
        // Getters: the value is there even when nothing has changed yet.
        return Promise.all(FIELDS.map(function (f) {
            return Promise.resolve(proxy.getValue(f, 4000)).then(function (v) {
                got++; console.log('--- getValue ' + f); report(f, v);
            }).catch(function (e) { console.log('GET_ERR ' + f + ': ' + e); });
        }));
    }).then(function () {
        console.log('LISTENING ' + LISTEN_S + 's');
        return new Promise(function (r) { setTimeout(r, LISTEN_S * 1000); });
    }).then(function () {
        console.log('DONE values=' + got);
        return proxy.shutdown ? proxy.shutdown() : null;
    });
}).then(function () { process.exit(0); })
  .catch(function (e) { console.log('ERR ' + (e && e.stack || e)); process.exit(1); });
