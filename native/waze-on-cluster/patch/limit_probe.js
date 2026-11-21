// Where does the cluster's speed limit come from?
//
// The instrument panel paints a roundel; it is the fused Speed Limit Info the
// head unit derives from the front camera and the built-in navigation map, so
// the fused value must be visible over SOME/IP too. This probe lists every
// interface in the unit's master catalog that carries a limit-ish field or
// event, then read-tests each candidate with its own getter, so one drive
// answers which service is the live source. Nothing is ever written.
//
//   node /tmp/limit_probe.js scan           # just the candidate list
//   node /tmp/limit_probe.js test           # list, then read every candidate
//   node /tmp/limit_probe.js test <ifName> [field...]   # one interface
//
// Run as root: /etc/vsomeip/0_0 is an empty deny, so root is granted every
// service. A "Service unavailable" for a granted service therefore means the
// provider is not offering, which is exactly what we need to tell apart.
'use strict';
var fs = require('fs');
var someip = require('/usr/lib/someip.node');
var pmg = require('/var/opt/waze-on-cluster/current/pmg_schema.js');

var CAT = '/etc/oap/someip/someip-interfaces.json';
var RE = /limit|sli\b|speedlimit|speed_?limit|traffic_?sign|sign_?recog|geschwindigkeit/i;
var GET_TIMEOUT = 3500;
var AVAIL_WAIT = 2500;

var mode = process.argv[2] || 'scan';
var only = process.argv[3] || null;
var onlyFields = process.argv.slice(4);

var all = JSON.parse(fs.readFileSync(CAT, 'utf8'));
var IFACES = all.interfaces || {};
var INST = all.instanceIDs || {};

function short(v, n) {
    var s = JSON.stringify(v);
    if (s === undefined) return String(v);
    return s.length > (n || 320) ? s.slice(0, n || 320) + '...' : s;
}

/* Every field/event whose own name or whose payload names a limit, plus all
 * fields of an interface whose name says sign/limit. */
function candidates() {
    var out = [];
    Object.keys(IFACES).forEach(function (name) {
        var i = IFACES[name] || {};
        var hits = [];
        Object.keys(i.fields || {}).forEach(function (f) {
            var d = i.fields[f] || {};
            var payload = JSON.stringify(d);
            if (RE.test(f) || RE.test(payload))
                hits.push({ kind: 'field', name: f,
                            getter: d.getter && d.getter.id,
                            event: d.notifier && d.notifier.id });
        });
        Object.keys(i.events || {}).forEach(function (e) {
            var d = i.events[e] || {};
            if (RE.test(e) || RE.test(JSON.stringify(d)))
                hits.push({ kind: 'event', name: e, event: d.eventId });
        });
        if (hits.length) out.push({ name: name, sid: i.serviceId, inst: INST[name], hits: hits });
    });
    return out;
}

function printList(list) {
    console.log('CANDIDATES ' + list.length);
    list.forEach(function (c) {
        console.log('\n* ' + c.name + '  sid=' + c.sid + '  inst=' + JSON.stringify(c.inst));
        c.hits.slice(0, 10).forEach(function (h) {
            console.log('    ' + h.kind + ' ' + h.name +
                        (h.getter !== undefined && h.getter !== null ? '  getter=' + h.getter : '') +
                        (h.event !== undefined && h.event !== null ? '  event=' + h.event : ''));
        });
    });
}

function testOne(c) {
    console.log('\n=== ' + c.name + ' (sid ' + c.sid + ')');
    var schema;
    try { schema = pmg(all, c.name); } catch (e) { console.log('  SCHEMA_ERR ' + e); return Promise.resolve(); }
    var fields = c.hits.filter(function (h) {
        return h.kind === 'field' && h.getter !== undefined && h.getter !== null &&
               (!onlyFields.length || onlyFields.indexOf(h.name) >= 0);
    }).map(function (h) { return h.name; });
    console.log('  getters: ' + (fields.length ? fields.join(',') : '(none)'));

    var inst = INST[c.name] ? Object.keys(INST[c.name])[0] : '1';
    return Promise.resolve(someip.buildProxy(schema, String(inst))).then(function (p) {
        return p.init().then(function () { return p; });
    }).then(function (p) {
        var avail = 'unknown';
        var availP = Promise.resolve();
        if (p.subscribeToAvailability) {
            availP = Promise.resolve(p.subscribeToAvailability(function (a) { avail = !!a; })).catch(function () {});
        }
        return availP.then(function () {
            return new Promise(function (r) { setTimeout(r, AVAIL_WAIT); });
        }).then(function () {
            console.log('  availability: ' + avail);
            var chain = Promise.resolve();
            fields.forEach(function (f) {
                chain = chain.then(function () {
                    return Promise.resolve(p.getValue(f, GET_TIMEOUT)).then(function (v) {
                        console.log('  OK ' + f + ' = ' + short(v));
                    }, function (e) {
                        console.log('  ERR ' + f + ': ' + e);
                    });
                });
            });
            return chain;
        }).then(function () {
            return p.shutdown ? Promise.resolve(p.shutdown()).catch(function () {}) : null;
        });
    }, function (e) {
        console.log('  PROXY_ERR ' + e);
    });
}

var list = candidates();
/* The panel's roundel is a fused camera+map value, so the likely providers are
 * the driver-assistance, sign and navigation services; test those first so a
 * single run answers the question without waiting on a dozen proxies. */
var PRI = /fasus|traffic|sign|navigation|adas|dash|kombi|vehicle/i;
list.sort(function (a, b) {
    var pa = PRI.test(a.name) ? 0 : 1, pb = PRI.test(b.name) ? 0 : 1;
    return pa - pb || a.name.localeCompare(b.name);
});
if (only && only !== 'all') list = list.filter(function (c) { return c.name === only; });
printList(list);

if (mode === 'test') {
    var run = (only || onlyFields.length) ? list : list.slice(0, 8);
    var i = 0;
    var step = function () {
        if (i >= run.length) { console.log('\nDONE'); process.exit(0); }
        return testOne(run[i++]).then(step, step);
    };
    step();
} else {
    process.exit(0);
}
