// SPDX-License-Identifier: GPL-3.0-or-later
// Derived from JustAnotherPU/waze-hud (patch/hudguide.js), GPL-3.0-or-later.
/* Minimal port for waze-on-cluster: reads /var/opt/waze-on-cluster/hud.json
 * ({maneuver, distance, street}) and makes carplay's ProjectedModeGuiding
 * calls: setGuidanceState(ACTIVE, CAR_PLAY), then updateEventsOnRoute([the
 * turn]); INACTIVE + empty list when the reading goes empty or stale (3 s),
 * and on stop. The reckon/speed/geo features of the original are not ported.
 * It gives way while the navigation's waypoints or current road are set or
 * BMW's own guidance is active. Milestone 1: channel validation with a
 * hand-written hud.json. */
'use strict';

var fs = require('fs');
var pmgSchema = require('./pmg_schema.js');

var IFACES = '/etc/oap/someip/someip-interfaces.json';
var PMG = 'de.bmw.infotainment.navigation.projectedmodeguiding.ProjectedModeGuiding';
var GUIDANCE = '/usr/lib/oap-mainapp/src-gen/de_bmw_infotainment_navigation_guiding_Guidance.json';
var HUD_JSON = '/var/opt/waze-on-cluster/hud.json';
var STALE_MS = 3000, TICK_MS = 300, CALL_MS = 2000;

function log(m) { console.log('hudguide: ' + m); }
function mono() { var t = process.hrtime(); return t[0] * 1e3 + t[1] / 1e6; }

function zero(s) {
    switch (s.t) {
    case 'Struct': var o = {}; s.e.forEach(function (m) { o[m.n] = zero(m); }); return o;
    case 'Union': var u = {}; u[s.e[0].n] = zero(s.e[0]); return u;
    case 'Enum':
        var ks = Object.keys(s.e), z = ks.filter(function (k) { return s.e[k] === 0; });
        return z.length ? z[0] : ks[0];
    case 'ArrayD': return [];
    case 'Map': return {};
    case 'Bool': return false;
    case 'Utf8D': case 'Utf16D': return '';
    case 'ByteBuffer': return [];
    case 'UInt64': case 'Int64': return '0';
    default: return 0;
    }
}

function parseDistance(t) {
    var m = /^\s*([0-9]+(?:[.,][0-9]+)?)\s*(m|km|ft|mi|yd)\s*$/.exec(t || '');
    if (!m) return null;
    var unit = { m: 'METER', km: 'KM', ft: 'FEET', mi: 'MILE_US', yd: 'YARD' }[m[2]];
    return { distance: m[1], unit: unit };
}

var TURNS = {
    straight: 'STRAIGHT_ON', slight_left: 'SLIGHT_LEFT', left: 'LEFT', sharp_left: 'HARD_LEFT',
    slight_right: 'SLIGHT_RIGHT', right: 'RIGHT', sharp_right: 'HARD_RIGHT', uturn_left: 'UTURN_LEFT', uturn_right: 'UTURN_RIGHT'
};

function eventFor(unionSchema, r, uid) {
    var kind, extra = {}, mm = /^roundabout_([0-9]+)$/.exec(r.maneuver);
    if (TURNS[r.maneuver]) { kind = 'intersection'; extra.direction = TURNS[r.maneuver]; }
    else if (r.maneuver === 'keep_left' || r.maneuver === 'keep_right') {
        kind = 'branch'; extra.branchType = r.maneuver === 'keep_left' ? 'BRANCH_LEFT' : 'BRANCH_RIGHT';
    } else if (mm) {
        var n = +mm[1];
        kind = 'roundabout'; extra.exitNumber = n; extra.exitAngle = n === 1 ? 90 : n === 2 ? 360 : 270; extra.driveDirection = 'RIGHT';
    } else if (r.maneuver === 'arrive') { kind = 'destinationManeuver'; extra.position = 'CENTER'; extra.isCheckeredFlag = true; }
    else return null;
    var member = unionSchema.e.filter(function (m) { return m.n === kind; })[0];
    if (!member) return null;
    var ev = zero(member);
    Object.keys(extra).forEach(function (k) { ev[k] = extra[k]; });
    ev.uid = String(uid);
    ev.sourceId = { simpleId: { id: '0' } };
    ev.guidingStep = 'GS2';
    ev.combinedManeuverType = 'SINGLE';
    var d = parseDistance(r.distance);
    ev.formattedDistance = d ? { distance: d.distance, unit: d.unit, rawDistance: 1.0 } : { distance: ' ', unit: 'NONE', rawDistance: 1.0 };
    if (r.street) ev.description = { elements: [{ text: r.street }] };
    var out = {};
    out[kind] = ev;
    return out;
}

function readHud(path, now) {
    try {
        var st = fs.statSync(path);
        if (now - st.mtime.getTime() > STALE_MS) return { maneuver: '', distance: '' };
        if (st.size > 4096) return { maneuver: '', distance: '' };
        var j = JSON.parse(fs.readFileSync(path, 'utf8'));
        var r = { maneuver: String(j.maneuver || ''), distance: String(j.distance || '') };
        if (j.street) r.street = String(j.street).slice(0, 80);
        return r;
    } catch (e) {
        return { maneuver: '', distance: '' };
    }
}

/* What to send for a reading: state {active, key, uid, lastManeuver}. */
function step(state, unionSchema, r, foreign) {
    var calls = [];
    if (foreign) {
        if (state.active) log('another source guides: giving way');
        state.active = false; state.key = '';
        return calls;
    }
    var ev = null;
    if (r.maneuver) {
        if (r.maneuver !== state.lastManeuver) state.uid++;
        ev = eventFor(unionSchema, r, state.uid);
        state.lastManeuver = r.maneuver;
    } else {
        state.lastManeuver = '';
    }
    if (ev) {
        if (!state.active) calls.push(['setGuidanceState', { guidanceState: 'ACTIVE', guidingProvider: 'CAR_PLAY' }]);
        var key = JSON.stringify(ev);
        if (!state.active || key !== state.key) calls.push(['updateEventsOnRoute', { eors: [ev] }]);
        state.active = true; state.key = key;
    } else if (state.active) {
        calls.push(['updateEventsOnRoute', { eors: [] }]);
        calls.push(['setGuidanceState', { guidanceState: 'INACTIVE', guidingProvider: 'CAR_PLAY' }]);
        state.active = false; state.key = '';
    }
    return calls;
}

function nonEmpty(v, f) {
    if (f === 'waypoints') return Array.isArray(v) && v.length > 0;
    return !!(v && v.elements && v.elements.length);
}

function main(dry) {
    var all = JSON.parse(fs.readFileSync(IFACES, 'utf8'));
    var schema = pmgSchema(all, PMG);
    var unionSchema = schema.methods.updateEventsOnRoute.schema.e[0].e;
    var state = { active: false, key: '', uid: 0, lastManeuver: '' };
    if (dry) {
        var last = '';
        setInterval(function () {
            var r = readHud(HUD_JSON, Date.now()), k = JSON.stringify(r);
            if (k === last) return;
            last = k;
            step(state, unionSchema, r, false).forEach(function (c) { log(c[0] + ' ' + JSON.stringify(c[1])); });
        }, TICK_MS);
        return;
    }
    var someip = require('/usr/lib/someip.node');
    var pmg, g = null, other = { waypoints: false, currentRoad: false }, bmwGuiding = false, stopping = false;
    var inflight = Promise.resolve(), busy = false, fails = 0, quietUntil = 0;
    function foreign() { return other.waypoints || other.currentRoad || bmwGuiding; }
    var CLEAR = [['updateEventsOnRoute', { eors: [] }], ['setGuidanceState', { guidanceState: 'INACTIVE', guidingProvider: 'CAR_PLAY' }]];
    function send(calls, evenIfForeign) {
        return calls.reduce(function (p, c) {
            return p.then(function () {
                if (foreign() && !evenIfForeign) throw new Error('another source started guiding');
                return pmg.callMethod(c[0], c[1], CALL_MS).then(function () {
                    if (c[0] === 'setGuidanceState') log('setGuidanceState ' + c[1].guidanceState);
                    else if (!c[1].eors.length) log('updateEventsOnRoute: none');
                    else log('updateEventsOnRoute ' + JSON.stringify(c[1].eors[0]).slice(0, 160));
                });
            });
        }, Promise.resolve());
    }
    function tick() {
        var now = mono();
        if (busy || stopping || now < quietUntil) return;
        var was = { active: state.active, key: state.key };
        var r = readHud(HUD_JSON, Date.now()), calls = step(state, unionSchema, r, foreign());
        if (!calls.length) return;
        busy = true;
        inflight = send(calls).then(function () { fails = 0; }, function (e) {
            state.active = was.active; state.key = '';
            if (/another source/.test(String(e))) { state.active = false; return; }
            fails++;
            quietUntil = mono() + 5000;
            log('call failed (' + fails + '): ' + e + '; again in 5 s');
            if (fails >= 5) {
                log('giving up after 5 failures');
                stopping = true;
                return send(CLEAR, true).catch(function () {}).then(function () { process.exit(1); });
            }
        }).then(function () { busy = false; });
    }
    function stop() {
        if (stopping) return;
        stopping = true;
        var t = setTimeout(function () { process.exit(0); }, 4000);
        inflight.then(function () {
            return state.active ? send(CLEAR, true) : null;
        }).catch(function (e) { log('clearing on stop: ' + e); })
            .then(function () { clearTimeout(t); process.exit(0); });
    }
    function readFlags() {
        var reads = ['waypoints', 'currentRoad'].map(function (f) {
            /* this firmware's navigation sometimes replies with an enum value
             * the interface file does not list (delayStatus 0); treat an
             * undecodable reply as "not set" rather than never starting */
            return pmg.getValue(f, CALL_MS).then(function (v) { other[f] = nonEmpty(v, f); },
                function (e) { other[f] = false; log('reading ' + f + ' failed; assuming not set: ' + e); });
        });
        if (g) reads.push(g.getValue('guidanceState', CALL_MS).then(setBmw,
            function (e) { log('reading guidanceState failed; assuming not guiding: ' + e); }));
        return Promise.all(reads);
    }
    function setBmw(v) { bmwGuiding = v === 'ACTIVE' || v === 'CALCULATING_ROUTE'; }
    function retry(what, fn, n) {
        return fn().catch(function (e) {
            if (n <= 1) throw e;
            log(what + ': ' + e + '; again in 2 s');
            return new Promise(function (r) { setTimeout(r, 2000); }).then(function () { return retry(what, fn, n - 1); });
        });
    }
    process.on('SIGTERM', stop);
    process.on('SIGINT', stop);
    Promise.resolve(someip.buildProxy(schema, 'Main_Instance')).then(function (p) {
        pmg = p;
        return pmg.init();
    }).then(function () {
        return Promise.resolve(someip.buildProxy(JSON.parse(fs.readFileSync(GUIDANCE, 'utf8')), 'Main_Instance')).then(function (gp) {
            return gp.init().then(function () { g = gp; });
        });
    }).then(function () {
        return Promise.all(['waypoints', 'currentRoad'].map(function (f) {
            return pmg.subscribe({ name: f, onReceive: function (v) { other[f] = nonEmpty(v, f); } });
        }).concat([g.subscribe({ name: 'guidanceState', onReceive: setBmw })]));
    }).then(function () {
        return retry('reading the navigation', readFlags, 60);
    }).then(function () {
        pmg.subscribeToAvailability(function (up) {
            if (!up) return;
            state.active = false; state.key = '';
            readFlags().catch(function (e) { log('re-reading after the navigation came back: ' + e); });
        });
        var clear = fs.existsSync(HUD_JSON) && !foreign() ? send(CLEAR) : Promise.resolve();
        return clear.then(function () {
            log('ready: ' + HUD_JSON + ' -> ProjectedModeGuiding');
            setInterval(tick, TICK_MS);
        });
    }).catch(function (e) {
        log('cannot reach the navigation: ' + e);
        process.exit(1);
    });
}

module.exports = { zero: zero, parseDistance: parseDistance, eventFor: eventFor, step: step, readHud: readHud };
if (require.main === module) main(process.argv.indexOf('--dry') > 0);
