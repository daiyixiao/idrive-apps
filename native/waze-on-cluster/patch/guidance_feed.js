// SPDX-License-Identifier: GPL-3.0-or-later
// Derived from JustAnotherPU/waze-hud (patch/hudguide.js), GPL-3.0-or-later.
/* Read-only ProjectedModeGuiding feeder for the self-drawn guidance card.
 *
 * The BMW HUD arrow is not a picture the phone sends: carplay turns the
 * phone's iAP2 route guidance (0x5201 / 0x5202) into SOME/IP calls on
 * ProjectedModeGuiding, and KOMBI draws the arrow from those fields. This
 * process subscribes to exactly the same fields, lifts the maneuver,
 * distance and arrival time out of them, and publishes a plain key=value
 * file in /dev/shm for the native renderer to rasterise into its own
 * liquid-glass overlay.
 *
 * It NEVER calls a PMG method and NEVER changes guidanceState. It is a
 * listener only, so it cannot take the HUD arrow away from the car.
 *
 * Run as cia_13002 (the navigation refuses hmi_5000):
 *   node /var/opt/waze-on-cluster/current/guide/guidance_feed.js
 */
'use strict';

var fs = require('fs');
var someip = require('/usr/lib/someip.node');
var pmgSchema = require('./pmg_schema.js');

var IFACES = '/etc/oap/someip/someip-interfaces.json';
var PMG = 'de.bmw.infotainment.navigation.projectedmodeguiding.ProjectedModeGuiding';
/* The native BMW navigation service. CarPlay reports itself through
 * guidingProvider = CAR_PLAY here; waypoints/ETA come from PMG, but the NEXT
 * TURN lives in this service's nextIntersection field (IntersectionInformation:
 * distance + a Description of icon/text elements). That is the same reading
 * the HUD shows as "38 m right into Wufu 2nd St". */
var GUIDANCE = 'de.bmw.infotainment.navigation.guiding.Guidance';
var GUIDANCE_FIELDS = ['nextIntersection', 'currentRoad', 'currentLaneGuiding',
                       'guidanceState', 'finalDestinationInfo',
                       'nextDestinationInfo', 'guidingProvider', 'isOnGuidableRoad'];
var OUT = '/dev/shm/waze-on-cluster-guidance';
var RAW = '/var/opt/waze-on-cluster/guidance-raw.log';
var STALE_MS = 12000;       /* no guidance notification for this long: hide */
var TURN_TTL_MS = 45000;    /* a maneuver no longer refreshed is over */
var TICK_MS = 500;
var CALL_MS = 1500;
var POLL_MS = 6000;         /* getters come up late on this unit; retry */
var RAW_MAX = 300000;       /* keep the field-name log bounded */
/* BMW uses UInt32_MAX (4294967295) and invalid=true as "no data" sentinels on
 * cold-start notifications. Without a ceiling they become a 4:07 arrival and
 * a 1,193,046-minute ETA. No real route is longer than a week. */
var MAX_REMAIN_S = 7 * 86400;
var MAX_DIST_M = 10000000;

/* The card's turn codes. Kept in step with guidance_overlay.h. */
var TURN_NONE = 0, TURN_STRAIGHT = 1, TURN_SLIGHT_RIGHT = 2, TURN_RIGHT = 3,
    TURN_HARD_RIGHT = 4, TURN_UTURN = 5, TURN_HARD_LEFT = 6, TURN_LEFT = 7,
    TURN_SLIGHT_LEFT = 8, TURN_KEEP_RIGHT = 9, TURN_KEEP_LEFT = 10,
    TURN_ROUNDABOUT = 11, TURN_EXIT = 12, TURN_MERGE = 13, TURN_ARRIVE = 14,
    TURN_UNKNOWN = 15;

var TURNS = {
    STRAIGHT: TURN_STRAIGHT, STRAIGHT_ON: TURN_STRAIGHT, STRAIGHT_AHEAD: TURN_STRAIGHT,
    KEEP_STRAIGHT: TURN_STRAIGHT, CONTINUE: TURN_STRAIGHT, NO_TURN: TURN_STRAIGHT,
    SLIGHT_RIGHT: TURN_SLIGHT_RIGHT, SLIGHTLY_RIGHT: TURN_SLIGHT_RIGHT,
    BEAR_RIGHT: TURN_SLIGHT_RIGHT, TURN_SLIGHT_RIGHT: TURN_SLIGHT_RIGHT,
    RIGHT: TURN_RIGHT, TURN_RIGHT: TURN_RIGHT, RIGHT_TURN: TURN_RIGHT,
    HARD_RIGHT: TURN_HARD_RIGHT, SHARP_RIGHT: TURN_HARD_RIGHT,
    TURN_SHARP_RIGHT: TURN_HARD_RIGHT, STRONG_RIGHT: TURN_HARD_RIGHT,
    UTURN: TURN_UTURN, U_TURN: TURN_UTURN, TURN_AROUND: TURN_UTURN,
    UTURN_LEFT: TURN_UTURN, UTURN_RIGHT: TURN_UTURN,
    REVERSE: TURN_UTURN, BACK: TURN_UTURN,
    HARD_LEFT: TURN_HARD_LEFT, SHARP_LEFT: TURN_HARD_LEFT,
    TURN_SHARP_LEFT: TURN_HARD_LEFT, STRONG_LEFT: TURN_HARD_LEFT,
    LEFT: TURN_LEFT, TURN_LEFT: TURN_LEFT, LEFT_TURN: TURN_LEFT,
    SLIGHT_LEFT: TURN_SLIGHT_LEFT, SLIGHTLY_LEFT: TURN_SLIGHT_LEFT,
    BEAR_LEFT: TURN_SLIGHT_LEFT, TURN_SLIGHT_LEFT: TURN_SLIGHT_LEFT,
    BRANCH_RIGHT: TURN_KEEP_RIGHT, KEEP_RIGHT: TURN_KEEP_RIGHT,
    FORK_RIGHT: TURN_KEEP_RIGHT, EXIT_RIGHT: TURN_EXIT,
    BRANCH_LEFT: TURN_KEEP_LEFT, KEEP_LEFT: TURN_KEEP_LEFT,
    FORK_LEFT: TURN_KEEP_LEFT, EXIT_LEFT: TURN_EXIT,
    ROUNDABOUT: TURN_ROUNDABOUT, ROUNDABOUT_EXIT: TURN_ROUNDABOUT,
    ROTARY: TURN_ROUNDABOUT, TRAFFIC_CIRCLE: TURN_ROUNDABOUT,
    EXIT: TURN_EXIT, HIGHWAY_EXIT: TURN_EXIT, OFF_RAMP: TURN_EXIT,
    MERGE: TURN_MERGE, ON_RAMP: TURN_MERGE,
    ARRIVE: TURN_ARRIVE, DESTINATION: TURN_ARRIVE, FINISH: TURN_ARRIVE,
    DESTINATION_MANEUVER: TURN_ARRIVE, CHECKERED_FLAG: TURN_ARRIVE
};

var UNIT_M = {
    METER: 1, METRE: 1, M: 1, METERS: 1, METER_S: 1,
    KM: 1000, KILOMETER: 1000, KILOMETRE: 1000, KILOMETERS: 1000,
    MILE_US: 1609, MILE: 1609, MILES: 1609, MI: 1609,
    FEET: 0.3048, FOOT: 0.3048, FT: 0.3048,
    YARD: 0.9144, YARDS: 0.9144, YD: 0.9144
};

/* The PMG schema differs between firmware builds, and the union that carries
 * a route event nests its members three or four levels deep. Rather than
 * hard-coding one build's field names we walk whatever arrives and keep the
 * leaves whose key names say what they are. The raw log lets the exact names
 * be specialised later without touching the native side. */
var RE_TURN = /(direction|maneuver|manoeuvre|turn|drivingmaneuver|eventtype|junctiontype|type)/;
var RE_DIST = /(distance|distanceto|distanceremaining|length|metres|meters)/;
var RE_ETA = /(arrival|estimatedtime|eta|timeofarrival|destinationtime)/;
var RE_REMAIN = /(timeremaining|timetodestination|remainingtime|traveltime|duration|timetogo)/;
var RE_ROAD = /(roadname|street|afterroad|road|junctionname|destinationname)/;
var RE_UNIT = /(distanceunit|unit|unitof|distanceunitof)/;

function log(m) { console.log('guidance-feed: ' + m); }
function short(v) {
    var s = JSON.stringify(v);
    if (s === undefined) s = String(v);
    return s.length > 1200 ? s.slice(0, 1200) + '...' : s;
}
function norm(k) { return String(k).toLowerCase().replace(/[^a-z0-9]/g, ''); }
function finite(n) { return typeof n === 'number' && isFinite(n); }

function blank() {
    return { turn: TURN_NONE, distance_m: -1, arrival_hh: -1, arrival_mm: -1,
             eta_min: -1, road: '', last: 0, maneuver_at: 0 };
}

/* A scratch accumulator: field names tell us which numbers are which. */
function scratch() {
    return { turn: 0, dist: undefined, unit: '', eta: undefined,
             remain: undefined, road: '', dist_m: undefined,
             maneuver_dist: false, arrival_hh: undefined, arrival_mm: undefined };
}

/* The unit's ProjectedModeGuiding "waypoints" field is a DestinationInfo[]
 * with a fixed, known shape (confirmed on the car):
 *   { travelTime: 840,                          // seconds remaining
 *     estimatedArrivalTime: { time: { hour: 23, minute: 27, ... } },  // LOCAL clock
 *     formattedDistance: { distance: "8.3", unit: "KM", rawDistance: 8300 },
 *     distanceFromCurrentToFinalDestination: 0, ... }
 * Read it by name. The generic walk() below cannot do this reliably: the
 * trailing ...FinalDestination: 0 overwrites rawDistance, and the arrival
 * clock is a nested {hour, minute} pair rather than an epoch number. */
function extractStructured(v, s) {
    var list = Array.isArray(v) ? v : [v];
    for (var i = 0; i < list.length; i++) {
        var w = list[i];
        if (!w || typeof w !== 'object') continue;
        var at = w.estimatedArrivalTime;
        var t = at && at.time;
        if (t && !t.invalid && finite(t.hour) && finite(t.minute)) {
            s.arrival_hh = t.hour;
            s.arrival_mm = t.minute;
        }
        var fd = w.formattedDistance;
        if (fd) {
            if (finite(fd.rawDistance) && fd.rawDistance > 0 && fd.rawDistance < MAX_DIST_M) {
                s.dist_m = fd.rawDistance;              /* already metres */
            } else {
                var d = parseFloat(fd.distance);
                if (finite(d)) {
                    var u = String(fd.unit || '').toUpperCase();
                    s.dist = d;
                    s.unit = UNIT_M[u] !== undefined ? u : 'METER';
                }
            }
        }
        if (finite(w.travelTime) && w.travelTime > 0 && w.travelTime < MAX_REMAIN_S)
            s.remain = w.travelTime;
        ['roadName', 'streetName', 'road', 'street', 'junctionName',
         'destinationName'].forEach(function (k) {
            var r = w[k];
            if (typeof r === 'string' && r.length > 0 && r.length < 64) {
                s.road = r.replace(/[^A-Za-z0-9 ._/-]/g, '');
            }
        });
    }
}

/* BMW GuidingTypes.TurnDirection, as it arrives when the enum is numeric:
 * NONE 0, STRAIGHT_ON 1, LEFT 2, SLIGHT_LEFT 3, HARD_LEFT 4, RIGHT 5,
 * SLIGHT_RIGHT 6, HARD_RIGHT 7, UTURN_RIGHT 8, UTURN_LEFT 9. */
var TURN_DIRECTION = {
    0: TURN_NONE, 1: TURN_STRAIGHT, 2: TURN_LEFT, 3: TURN_SLIGHT_LEFT,
    4: TURN_HARD_LEFT, 5: TURN_RIGHT, 6: TURN_SLIGHT_RIGHT,
    7: TURN_HARD_RIGHT, 8: TURN_UTURN, 9: TURN_UTURN
};

function mapTurn(s, v) {
    if (v === undefined || v === null) return;
    if (typeof v === 'object') {
        v = v.icon !== undefined ? v.icon
            : (v.value !== undefined ? v.value : v.id);
        if (v === undefined || v === null) return;
    }
    var up = String(v).toUpperCase().replace(/[\s.\-]/g, '_');
    if (TURNS[up] !== undefined) { s.turn = TURNS[up]; return; }
    var n = Number(v);
    if (finite(n) && TURN_DIRECTION[n] !== undefined)
        s.turn = TURN_DIRECTION[n];
    /* ResourceIcon ids are firmware specific. Unknown ones stay in the raw
     * log and can be specialised here without touching the native side. */
}

/* Description = { elements: DescriptionElement[] }, where each element is a
 * union of { text } / { icon } / { spacer }. The text is the road being
 * entered ("进入五福二街"); the icon carries the turn. */
function extractDescription(desc, s) {
    var els = Array.isArray(desc) ? desc : (desc && desc.elements);
    if (!Array.isArray(els)) return;
    els.forEach(function (e) {
        if (!e || typeof e !== 'object') return;
        if (typeof e.text === 'string' && e.text.length > 0 && e.text.length < 64)
            s.road = e.text.replace(/[^A-Za-z0-9 ._/-]/g, '');
        if (e.icon !== undefined) mapTurn(s, e.icon);
        if (e.direction !== undefined) mapTurn(s, e.direction);
        if (e.turn !== undefined) mapTurn(s, e.turn);
    });
}

/* Guidance.nextIntersection is the HUD's own reading. Its distance is the
 * distance to the NEXT TURN, which takes precedence over the total remaining
 * distance from waypoints while a maneuver is being announced. */
function extractIntersection(v, s) {
    var x = Array.isArray(v) ? v[0] : v;
    if (!x || typeof x !== 'object') return;
    var d = x.distance;
    if (d && finite(d.rawDistance) && d.rawDistance > 0) {
        s.dist_m = d.rawDistance;
        s.maneuver_dist = true;      /* distance to the NEXT TURN, not total */
    } else if (d && d.distance) {
        var n = parseFloat(d.distance);
        if (finite(n)) {
            s.dist = n;
            s.unit = String(d.unit || 'METER').toUpperCase();
        }
    }
    extractDescription(x.intersection, s);
    if (x.direction !== undefined) mapTurn(s, x.direction);
    if (Array.isArray(x.serviceIcons))
        x.serviceIcons.forEach(function (ic) { mapTurn(s, ic); });
}

function walk(v, key, s, depth) {
    if (v === null || v === undefined || depth > 12) return;
    if (Array.isArray(v)) {
        for (var i = 0; i < v.length; i++) walk(v[i], key, s, depth + 1);
        return;
    }
    if (typeof v === 'object') {
        Object.keys(v).forEach(function (k) { walk(v[k], norm(k), s, depth + 1); });
        return;
    }
    var k = key || '';
    if (!k) return;
    if (typeof v === 'string') {
        var up = v.toUpperCase().replace(/[\s.\-]/g, '_');
        /* A string in a turn-ish field is the enum; anything else is ignored. */
        if (RE_TURN.test(k) && TURNS[up] !== undefined) s.turn = TURNS[up];
        if (RE_UNIT.test(k) && UNIT_M[up] !== undefined) s.unit = up;
        if (RE_ROAD.test(k) && v.length > 0 && v.length < 64) s.road = v.replace(/[^A-Za-z0-9 ._/-]/g, '');
        /* "300 m" / "1.2 km": the field name was generic but the value says it. */
        var dm = /^\s*([0-9]+(?:\.[0-9]+)?)\s*(m|km|mi|ft|yd)\s*$/i.exec(v);
        if (dm && RE_DIST.test(k)) {
            s.dist = parseFloat(dm[1]);
            s.unit = { m: 'METER', km: 'KM', mi: 'MILE_US', ft: 'FEET', yd: 'YARD' }[dm[2].toLowerCase()];
        }
        return;
    }
    if (typeof v === 'number' || (typeof v === 'string' && /^[0-9]+(?:\.[0-9]+)?$/.test(v))) {
        var n = Number(v);
        if (!finite(n)) return;
        /* Enum tables also arrive as numbers, but a raw "type" integer is
         * ambiguous (it may be a junction type, not a turn), so only the
         * string enums above are trusted. A numeric-only build is visible in
         * guidance-raw.log and can be specialised there. */
        /* A zero distance is a placeholder (DestinationInfo carries a
         * distanceFromCurrentToFinalDestination: 0 after the real one); do
         * not let it clobber a value already read. */
        if (RE_DIST.test(k) && n > 0 && n < MAX_DIST_M) s.dist = n;
        else if (RE_ETA.test(k) && n > 0 && n < MAX_DIST_M) s.eta = n;
        else if (RE_REMAIN.test(k) && n > 0 && n < MAX_REMAIN_S) s.remain = n;
    }
}

function toMetres(s) {
    if (s.dist === undefined || !finite(s.dist)) return -1;
    var mul = UNIT_M[s.unit || 'METER'];
    if (mul === undefined) mul = 1;
    var m = Math.round(s.dist * mul);
    if (m < 0) m = -1;
    if (m > 999999) m = 999999;
    return m;
}

function clockFromEpoch(sec) {
    var d = new Date(sec * 1000);
    if (isNaN(d.getTime())) return [-1, -1];
    return [d.getHours(), d.getMinutes()];
}

/* Merge a notification's leaves into the live reading. 0x5201 (ETA) and
 * 0x5202 (the maneuver) arrive separately, so no single notification has
 * every field; stale fields are kept until the guidance itself goes quiet. */
function merge(live, s, now) {
    var found = false;
    /* A structured rawDistance (metres) is exact; the generic distance+unit
     * path is only a fallback for other firmware shapes. */
    var m = finite(s.dist_m) ? Math.round(s.dist_m) : toMetres(s);
    if (s.turn > 0) {
        live.turn = s.turn;
        live.maneuver_at = now;
        found = true;
    }
    /* waypoints arrives once a second with the TOTAL remaining distance. It
     * must not overwrite the "38 m to the turn" reading from nextIntersection,
     * which is on-change and therefore rarer. */
    if (s.maneuver_dist && m > 0) {
        live.distance_m = Math.min(m, 999999);
        live.maneuver_at = now;
        found = true;
    } else if (m > 0 && now - live.maneuver_at > TURN_TTL_MS) {
        live.distance_m = Math.min(m, 999999);
        found = true;
    }
    if (s.road) { live.road = s.road; found = true; }

    /* estimatedArrivalTime.time is already the driver's LOCAL clock. Using
     * it verbatim avoids the 8 h error from deriving an epoch on a UTC-only
     * head unit (timeZoneOffset 480 is informational, not a conversion). */
    if (finite(s.arrival_hh) && finite(s.arrival_mm)) {
        live.arrival_hh = s.arrival_hh;
        live.arrival_mm = s.arrival_mm;
        found = true;
    }

    var eta = s.eta, rem = s.remain;
    var etaOK = finite(eta) && eta > 0 && eta < MAX_DIST_M;
    var remOK = finite(rem) && rem > 0 && rem < MAX_REMAIN_S;
    if (finite(s.arrival_hh) && remOK) {
        /* travelTime is seconds remaining; the arrival clock came from the
         * car, so only the countdown needs deriving. */
        var r = rem > 43200 ? rem / 60 : rem;
        live.eta_min = Math.max(0, Math.round(r / 60));
        found = true;
    } else if (etaOK || remOK) {
        var nowSec = now / 1000, epoch = -1, mins = -1;
        if (etaOK) {
            if (eta > 1e11) epoch = eta / 1000;          /* epoch milliseconds */
            else if (eta > 1e8) epoch = eta;              /* epoch seconds */
            else epoch = nowSec + eta;                    /* relative seconds */
        } else if (remOK) {
            /* iAP2 TimeRemainingToDestination is seconds; some builds use
             * minutes. Anything under 12 h is treated as seconds. */
            var r = rem > 43200 ? rem / 60 : rem;
            epoch = nowSec + r;
            mins = Math.max(0, Math.round(r / 60));
        }
        if (epoch > 0) {
            var hm = clockFromEpoch(epoch);
            if (hm[0] >= 0) {
                live.arrival_hh = hm[0];
                live.arrival_mm = hm[1];
                if (mins < 0) mins = Math.max(0, Math.round((epoch - nowSec) / 60));
                live.eta_min = mins;
                found = true;
            }
        }
    }
    if (found) live.last = now;
    return found;
}

function publish(live, active) {
    var v = active ? live : blank();
    var lines = [
        'turn=' + v.turn,
        'distance_m=' + v.distance_m,
        'arrival_hh=' + v.arrival_hh,
        'arrival_mm=' + v.arrival_mm,
        'eta_min=' + v.eta_min,
        'road=' + v.road,
        'updated=' + Math.floor(Date.now() / 1000)
    ];
    var tmp = OUT + '.tmp';
    try {
        fs.writeFileSync(tmp, lines.join('\n') + '\n', { mode: 0x1a4 });  /* 0644 */
        fs.renameSync(tmp, OUT);
    } catch (e) { log('publish failed: ' + e); }
}

var lastFrequentLog = 0;
function rawLine(field, v) {
    var key = norm(field), now = Date.now();
    /* waypoints / *DestinationInfo arrive once a second. Sampling them keeps
     * the log useful for hours instead of minutes, so a rare on-change
     * nextIntersection notification is not rotated away before we read it. */
    if (/waypoints|destinationinfo/i.test(key)) {
        if (now - lastFrequentLog < 10000) return;
        lastFrequentLog = now;
    }
    try {
        var st = fs.statSync(RAW);
        if (st.size > RAW_MAX) fs.writeFileSync(RAW, '');
    } catch (e) { /* no log yet */ }
    try { fs.appendFileSync(RAW, now + ' ' + field + ' ' + short(v) + '\n'); }
    catch (e) { /* /var is read-only in some boots; the card still works */ }
}

function main() {
    var all = JSON.parse(fs.readFileSync(IFACES, 'utf8'));
    var pmg = pmgSchema(all, PMG);
    var guidance = pmgSchema(all, GUIDANCE);
    var pmgFields = Object.keys(pmg.fields || {});
    var guidanceFields = GUIDANCE_FIELDS.filter(function (f) {
        return !!(guidance.fields || {})[f];
    });
    var live = blank(), lastPublished = 0, publishedActive = false;
    log('PMG fields: ' + short(pmgFields));
    log('Guidance fields: ' + short(guidanceFields));

    function ingest(field, v, quiet) {
        var s = scratch();
        var key = norm(field);
        if (key === 'nextintersection') extractIntersection(v, s);
        else if (key === 'currentroad' || key === 'currentlaneguiding')
            extractDescription(v, s);
        else extractStructured(v, s);   /* DestinationInfo from either service */
        walk(v, key, s, 0);            /* generic discovery for other shapes */
        var now = Date.now();
        /* Log every notification verbatim, including ones whose leaves the
         * extractor does not recognise yet. Real icon ids are only observable
         * on the unit; without this there is nothing to specialise against. */
        if (!quiet) rawLine(field, v);
        if (merge(live, s, now)) {
            publish(live, true);
            publishedActive = true;
            lastPublished = now;
        }
    }

    setInterval(function () {
        var now = Date.now();
        /* nextIntersection is on-change: a maneuver that stops being
         * refreshed must not leave a stale arrow on the cluster forever. */
        if (publishedActive && live.maneuver_at > 0 &&
                now - live.maneuver_at > TURN_TTL_MS) {
            live.turn = 0;
            live.maneuver_at = 0;
            publish(live, true);
            log('maneuver expired; arrow hidden');
        }
        if (publishedActive && (now - live.last > STALE_MS || now - lastPublished > STALE_MS)) {
            live = blank();
            publishedActive = false;
            publish(live, false);
            log('guidance idle; card hidden');
        }
    }, TICK_MS);

    /* Both services are read-only: subscribe to field notifications and, for
     * the few fields that matter, retry the getter. The provider can appear
     * after we start, and getters report "Service unavailable" until it does.
     * No PMG/Guidance method is ever called, so the HUD arrow is untouched. */
    function attach(label, schema, fields, pollFields) {
        return Promise.resolve(someip.buildProxy(schema, 'Main_Instance'))
            .then(function (p) { return p.init().then(function () { return p; }); })
            .then(function (p) {
                log(label + ' proxy ready; subscribing to ' + fields.length + ' fields (read-only)');
                return Promise.all(fields.map(function (f) {
                    return Promise.resolve(p.subscribe({
                        name: f, onReceive: function (v) { ingest(f, v); }
                    })).catch(function (e) { log(label + ' subscribe ' + f + ': ' + e); });
                })).then(function () { return p; });
            }).then(function (p) {
                var poll = function () {
                    pollFields.forEach(function (f) {
                        Promise.resolve(p.getValue(f, CALL_MS)).then(function (v) {
                            if (v !== undefined && v !== null) ingest(f, v, true);
                        }, function () { /* getter not available yet */ });
                    });
                };
                poll();
                setInterval(poll, POLL_MS);
                return label;
            });
    }

    Promise.all([
        attach('PMG', pmg, pmgFields, ['waypoints']),
        attach('Guidance', guidance, guidanceFields,
               ['nextIntersection', 'currentRoad', 'finalDestinationInfo'])
    ]).then(function () {
        log('listening for carplay guidance on PMG + Guidance (read-only)');
    }).catch(function (e) {
        log('FATAL ' + String(e && e.stack || e));
        process.exit(1);
    });
}

main();
