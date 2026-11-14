// Read-only ProjectedModeGuiding probe. Never calls a method: it only reads
// every field the interface declares and listens for field notifications.
// Run on the unit as cia_13002 (the navigation refuses hmi_5000):
//   su -s /bin/sh cia_13002 -c "node /tmp/pmg_dump.js [seconds]"
'use strict';
var fs = require('fs');
var someip = require('/usr/lib/someip.node');
var pmgSchema = require('/var/opt/waze-on-cluster/current/guide/pmg_schema.js');

var IFACES = '/etc/oap/someip/someip-interfaces.json';
var PMG = 'de.bmw.infotainment.navigation.projectedmodeguiding.ProjectedModeGuiding';
var GUIDANCE = '/usr/lib/oap-mainapp/src-gen/de_bmw_infotainment_navigation_guiding_Guidance.json';
var LISTEN_S = parseInt(process.argv[2] || '8', 10);
var CALL_MS = 1500;

function short(v) {
    var s = JSON.stringify(v);
    return s === undefined ? String(v) : (s.length > 300 ? s.slice(0, 300) + '...' : s);
}
function out(tag, v) { console.log(tag + ' ' + short(v)); }

function dump(proxy, label, fields) {
    return Promise.all(fields.map(function (f) {
        return new Promise(function (resolve) {
            var done = false;
            var t = setTimeout(function () { if (!done) { done = true; resolve(out(label + '.' + f, 'TIMEOUT')); } }, CALL_MS + 500);
            Promise.resolve(proxy.getValue(f, CALL_MS)).then(function (v) {
                if (!done) { done = true; clearTimeout(t); resolve(out(label + '.' + f, v)); }
            }, function (e) {
                if (!done) { done = true; clearTimeout(t); resolve(out(label + '.' + f, 'ERR ' + e)); }
            });
        });
    }));
}

Promise.resolve(pmgSchema(JSON.parse(fs.readFileSync(IFACES, 'utf8')), PMG)).then(function (schema) {
    out('PMG_FIELDS', Object.keys(schema.fields || {}));
    out('PMG_METHODS', Object.keys(schema.methods || {}));
    return Promise.resolve(someip.buildProxy(schema, 'Main_Instance')).then(function (p) {
        return p.init().then(function () { return { p: p, s: schema }; });
    });
}).then(function (r) {
    var pmg = r.p, fields = Object.keys(r.s.fields || {});
    // Notifications are the interesting part: they show what carplay writes
    // while the phone is navigating, without us polling or changing anything.
    var notices = [];
    return Promise.all(fields.map(function (f) {
        return Promise.resolve(pmg.subscribe({ name: f, onReceive: function (v) {
            var line = 'NOTIFY ' + f + ' ' + short(v);
            if (notices.indexOf(line) < 0) { notices.push(line); console.log(line); }
        } })).catch(function (e) { out('SUBSCRIBE_ERR.' + f, String(e)); });
    })).then(function () { return dump(pmg, 'PMG', fields); }).then(function () {
        return Promise.resolve(someip.buildProxy(JSON.parse(fs.readFileSync(GUIDANCE, 'utf8')), 'Main_Instance'))
            .then(function (g) { return g.init().then(function () { return g; }); });
    }).then(function (g) {
        return dump(g, 'GUIDANCE', ['guidanceState', 'waypoints', 'currentRoad']);
    }).then(function () {
        out('LISTENING', LISTEN_S + 's; start/continue navigation now');
        return new Promise(function (resolve) { setTimeout(resolve, LISTEN_S * 1000); });
    }).then(function () { out('NOTICE_COUNT', notices.length); process.exit(0); });
}).catch(function (e) { out('FATAL', String(e && e.stack || e)); process.exit(1); });
