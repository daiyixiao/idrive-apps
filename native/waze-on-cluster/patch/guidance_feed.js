// SPDX-License-Identifier: GPL-3.0-or-later
// Derived from JustAnotherPU/waze-hud (patch/hudguide.js), GPL-3.0-or-later.
/* Read-only guidance reader for the self-drawn cards.
 *
 * Two services feed the card, and neither is called with a setter:
 *
 *   GuidanceEventList.queryContent -- the list the HUD itself reads. CarPlay
 *     hands BMW its turns through ProjectedModeGuiding.updateEventsOnRoute,
 *     BMW lists them here, and the first event is the next turn. This is the
 *     only place the DIRECTION arrives on this unit: Guidance.nextIntersection
 *     ships an empty serviceIcons[] and no direction field, which is why the
 *     arrow never appeared from that field alone.
 *
 *   Guidance.nextIntersection / currentRoad -- the junction text and distance
 *     in metres, plus the road the car is on.
 *
 * Read from the unit on 2026-11-15 (service 64283, instance 128, method 4):
 *
 *   {"intersection":{"uid":"4","distanceToDestination":1383,
 *                    "formattedDistance":{"distance":"117","unit":"METER",
 *                                         "rawDistance":1},
 *                    "guidingStep":"GS2","direction":"RIGHT", ...}}
 *   {"intersection":{"elements":[{"text":"路口"}]},
 *    "distance":{"distance":"80","unit":"METER","rawDistance":78}}
 *   currentRoad {"elements":[{"text":"贝森路"}]}
 *
 * Two things that cost a drive to learn:
 *   - formattedDistance.rawDistance is a dummy 1 on every event, so the
 *     display string is the number and nextIntersection's rawDistance (which
 *     IS metres) is the precise one.
 *   - nextIntersection's elements[].text is the junction word "路口", not a
 *     road name. currentRoad is not one either: off guidance it reports the
 *     district ("成都市 青羊区"), so it is skipped and the name comes from
 *     the event list's intersection.description instead.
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
/* The guidance event list: the same view the HUD reads. queryContent takes
 * the view description per call, so no view is registered and no setter is
 * used -- it stays a read. */
var EVENT_LIST = 'de.bmw.infotainment.navigation.guiding.GuidanceEventList';
var EL_MS = 1000;           /* one query a second while a route runs */
var TURN_HOLD_MS = 4000;   /* how long a higher-ranked arrow is trusted */
var EL_EMPTY_LIMIT = 3;     /* consecutive empty replies before the card clears */
var NX_FRESH_MS = 2500;     /* nextIntersection's metres beat the display string */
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
/* A whole route can be far beyond 1000 km. Do NOT pin it to 999999 m to
 * protect a card: the trip strip sizes its own digits from the value. */
var MAX_DIST_M = 10000000;
/* The distance to the NEXT junction is a different quantity. The turn card
 * reserves three digit slots, so it keeps its own smaller ceiling. */
var MAX_TURN_M = 999999;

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

/* The road's speed limit, when the provider publishes one. The event list is
 * the HUD's own carrier for it (speedLimitAssistInfo), but on this unit AMAP
 * sends {nil:"NO_VALUE"} and its inner shape is therefore unknown -- so any
 * numeric leaf that could be a limit is taken. -1 means "no limit known", and
 * the native side then falls back to the profile's alert_limit_kmh. */
function limitOf(ev) {
    var s = ev && ev.intersection && ev.intersection.speedLimitAssistInfo;
    if (!s || typeof s !== 'object' || s.nil) return -1;
    var keys = Object.keys(s);
    for (var i = 0; i < keys.length; i++) {
        var v = s[keys[i]];
        if (!finite(v) || v <= 0) continue;
        if (v <= 250 && Math.abs(v - Math.round(v)) < 0.01) return Math.round(v);  /* km/h */
        if (v <= 70) return Math.round(v * 3.6);                                 /* m/s */
    }
    return -1;
}

function blank() {
    return { turn: TURN_NONE, distance_m: -1, next_turn: TURN_NONE, next_dist_m: -1,
             remain_m: -1, arrival_hh: -1,
             arrival_mm: -1, eta_min: -1, road: '', lanes: '', lane_at: 0, road_rank: 0, last: 0,
             maneuver_at: 0, nx_at: 0, turn_rank: 0, turn_at: 0,
             nav_active: 0, limit_kmh: -1 };
}

/* Encode lane guidance from BMW SOME/IP (Guidance.currentLaneGuiding or
 * GuidanceEventList laneChange/laneGuiding events) as a compact comma list:
 *   "R/S,S/,/L" (active/passive branches per lane) or legacy "S:1,R:0".
 * Letters: L left, l slight-left, S straight, r slight-right, R right, U uturn.
 * Max 8 lanes. */
function laneDirCode(raw) {
    if (typeof raw !== 'string') return '';
    var s = raw.toUpperCase();
    if (!s || s === 'NONE' || s === 'UNDEFINED' || s === 'INVALID') return '';
    if (/UTURN|U_TURN/.test(s)) return 'U';
    if (/SLIGHT_LEFT|HALF_LEFT|KEEP_LEFT|BEAR_LEFT/.test(s)) return 'l';
    if (/SLIGHT_RIGHT|HALF_RIGHT|KEEP_RIGHT|BEAR_RIGHT/.test(s)) return 'r';
    if (/HARD_LEFT|LEFT/.test(s)) return 'L';
    if (/HARD_RIGHT|RIGHT/.test(s)) return 'R';
    if (/STRAIGHT|AHEAD|FORWARD|^ON$/.test(s)) return 'S';
    return '';
}
function laneActive(item) {
    if (!item || typeof item !== 'object') return 0;
    var keys = Object.keys(item);
    for (var i = 0; i < keys.length; i++) {
        var k = keys[i], v = item[k];
        if (/recommend|active|select|prefer|highlight|follow|valid/i.test(k)) {
            if (v === true || v === 1 || v === '1') return 1;
            if (typeof v === 'string' && /RECOMMEND|ACTIVE|PREFER|YES|TRUE|FOLLOW|OPTIMAL/i.test(v))
                return 1;
        }
        if (/status|type|usage|color|colour/i.test(k) && typeof v === 'string') {
            if (/RECOMMEND|ACTIVE|PREFER|HIGHLIGHT|OPTIMAL|WHITE/i.test(v)) return 1;
        }
    }
    return 0;
}
function extractLaneToken(item) {
    if (!item || typeof item !== 'object') return '';
    if (Array.isArray(item.lanes) || Array.isArray(item.rows)) return '';
    if (item.directionsToFollow !== undefined || item.directionToFollow !== undefined ||
        item.otherDirections !== undefined) {
        var act = '', pas = '';
        var hl = item.isHighlighted !== false;
        function addDirs(src, isAct) {
            if (!src) return;
            var arr = Array.isArray(src) ? src : [src];
            for (var i = 0; i < arr.length; i++) {
                var c = laneDirCode(arr[i]);
                if (!c) continue;
                if (isAct) {
                    if (act.indexOf(c) < 0) act += c;
                } else {
                    if (act.indexOf(c) < 0 && pas.indexOf(c) < 0) pas += c;
                }
            }
        }
        addDirs(item.directionsToFollow, hl);
        addDirs(item.directionToFollow, hl);
        addDirs(item.otherDirections, false);
        if (act || pas) return act + '/' + pas;
        return '';
    }
    var codes = '';
    function collect(x, depth) {
        if (depth > 4 || x === null || x === undefined) return;
        if (typeof x === 'string') {
            var c = laneDirCode(x);
            if (c && codes.indexOf(c) < 0) codes += c;
            return;
        }
        if (Array.isArray(x)) {
            for (var i = 0; i < x.length; i++) collect(x[i], depth + 1);
            return;
        }
        if (typeof x === 'object') {
            var ks = Object.keys(x);
            for (var j = 0; j < ks.length; j++) {
                if (/dir|arrow|maneuver|turn|lane|exit|divider/i.test(ks[j]))
                    collect(x[ks[j]], depth + 1);
            }
        }
    }
    collect(item, 0);
    if (!codes) return '';
    return codes + ':' + laneActive(item);
}
function extractLanes(v, depth) {
    if (!v || typeof v !== 'object' || (depth || 0) > 6) return '';
    if (Array.isArray(v.rows)) {
        for (var r = 0; r < v.rows.length; r++) {
            var row = v.rows[r];
            if (row && Array.isArray(row.lanes) && row.lanes.length) {
                var rl = extractLanes(row.lanes, (depth || 0) + 1);
                if (rl) return rl;
            }
        }
        return '';
    }
    if (Array.isArray(v)) {
        var out = [];
        for (var i = 0; i < v.length && out.length < 8; i++) {
            var tok = extractLaneToken(v[i]);
            if (tok) out.push(tok);
        }
        return out.length ? out.join(',') : '';
    }
    var ks = Object.keys(v);
    for (var j = 0; j < ks.length; j++) {
        var k = ks[j], val = v[k];
        if (Array.isArray(val) && /lane/i.test(k)) {
            var got = extractLanes(val, (depth || 0) + 1);
            if (got) return got;
        }
    }
    for (var m = 0; m < ks.length; m++) {
        var val2 = v[ks[m]];
        if (val2 && typeof val2 === 'object') {
            var sub = extractLanes(val2, (depth || 0) + 1);
            if (sub) return sub;
        }
    }
    return '';
}

/* A scratch accumulator: field names tell us which numbers are which. */
function scratch() {
    return { turn: 0, dist: undefined, unit: '', eta: undefined,
             remain: undefined, road: '', road_rank: 0, dist_m: undefined,
             remain_m: undefined, maneuver_dist: false,
             arrival_hh: undefined, arrival_mm: undefined };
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
            /* A DestinationInfo's distance is the whole route to the
             * waypoint, never the next turn. It was going into dist_m, which
             * put "8 km" on the turn card while the HUD said 615 m. It feeds
             * the 剩余 card and nothing else. */
            if (finite(fd.rawDistance) && fd.rawDistance > 0 && fd.rawDistance < MAX_DIST_M) {
                s.remain_m = fd.rawDistance;            /* already metres */
            } else {
                var d = parseFloat(fd.distance);
                if (finite(d) && d > 0) {
                    var u = String(fd.unit || '').toUpperCase();
                    s.remain_m = Math.round(d * (UNIT_M[u] !== undefined ? UNIT_M[u] : 1));
                }
            }
        }
        if (finite(w.travelTime) && w.travelTime > 0 && w.travelTime < MAX_REMAIN_S)
            s.remain = w.travelTime;
        ['roadName', 'streetName', 'road', 'street', 'junctionName',
         'destinationName'].forEach(function (k) {
            var r = w[k];
            if (typeof r === 'string' && r.length > 0 && r.length < 64) {
                /* cleanText, not an ASCII filter: the names are Chinese and
                 * an [A-Za-z0-9] pass turned every one of them into "". */
                s.road = cleanText(r);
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

/* A road name as the car gives it. It is Chinese, so the old [A-Za-z0-9]
 * filter turned every name into an empty string -- "贝森路" arrived and
 * published as road=, which is why the card never had a name on it. Only
 * control characters and runs of blanks are cleaned now. */
function cleanText(t) {
    if (typeof t !== 'string') return '';
    return t.replace(/[\u0000-\u001f\u007f]/g, ' ')
            .replace(/\s+/g, ' ')
            .trim()
            .slice(0, 48);
}

/* Description = { elements: DescriptionElement[] }, where each element is a
 * union of { text } / { icon } / { spacer }. */
function extractDescription(desc, s) {
    var els = Array.isArray(desc) ? desc : (desc && desc.elements);
    if (!Array.isArray(els)) return;
    var words = [];
    els.forEach(function (e) {
        if (!e || typeof e !== 'object') return;
        if (typeof e.text === 'string') {
            var t = cleanText(e.text);
            if (t) words.push(t);
        }
        if (e.icon !== undefined) mapTurn(s, e.icon);
        if (e.direction !== undefined) mapTurn(s, e.direction);
        if (e.turn !== undefined) mapTurn(s, e.turn);
    });
    if (words.length) {
        s.road = words.join(' ');
        s.road_rank = 2;               /* what the HUD itself prints */
    }
}

/* Guidance.nextIntersection is the junction the bar announces: its distance
 * is the distance to the NEXT TURN, which takes precedence over the total
 * remaining distance from waypoints while a maneuver is being announced.
 *
 * Its Description is NOT a road name: the unit sends {"elements":[{"text":
 * "路口"}]}, the word for junction. Taking it as the road put "路口" on the
 * card, so only the icons are read here and currentRoad supplies the name. */
function extractIntersection(v, s) {
    var x = Array.isArray(v) ? v[0] : v;
    if (!x || typeof x !== 'object') return;
    var d = x.distance;
    if (d && finite(d.rawDistance) && d.rawDistance > 0) {
        s.dist_m = d.rawDistance;        /* metres, and it IS metres here */
        s.maneuver_dist = true;          /* distance to the NEXT TURN, not total */
    } else if (d && d.distance) {
        var n = parseFloat(d.distance);
        if (finite(n)) {
            s.dist = n;
            s.unit = String(d.unit || 'METER').toUpperCase();
        }
    }
    s.turn_rank = 1;                     /* the junction, not the maneuver */
    if (Array.isArray(x.serviceIcons)) x.serviceIcons.forEach(function (ic) { mapTurn(s, ic); });
    if (x.direction !== undefined) mapTurn(s, x.direction);
}

/* One event from GuidanceEventList. The union is keyed by kind, so the key
 * of the decoded object IS the kind, and the panel is one level in. */
function extractEvent(e, s) {
    if (!e || typeof e !== 'object') return;
    var kind = Object.keys(e)[0];
    var p = kind ? e[kind] : null;
    if (!p || typeof p !== 'object') return;
    s.turn_rank = 2;                       /* the HUD's own reading */
    if (kind === 'destinationManeuver') { s.turn = TURN_ARRIVE; s.from_event = true; return; }
    if (kind === 'roundabout') { s.turn = TURN_ROUNDABOUT; s.from_event = true; return; }
    if (kind === 'laneChange') { s.from_event = true; return; }   /* no arrow of its own */
    /* intersection.direction / branch.branchType / alongMainRoad.mainRoadDirection
     * all arrive as enum names, which mapTurn knows. */
    ['direction', 'branchType', 'mainRoadDirection', 'detail' ].forEach(function (k) {
        if (p[k] !== undefined) mapTurn(s, p[k]);
    });
    if (p.detailedGeometry !== undefined) mapTurn(s, p.detailedGeometry);
    var fd = p.formattedDistance;
    if (fd) {
        var v = parseFloat(fd.distance);
        if (finite(v)) {
            s.dist = v;
            s.unit = String(fd.unit || 'METER').toUpperCase();
            s.maneuver_dist = true;
        }
    }
    if (p.description) extractDescription(p.description, s);
    s.from_event = true;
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
        if (RE_ROAD.test(k) && v.length > 0 && v.length < 64) {
            s.road = cleanText(v);
            s.road_rank = 2;
        }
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
    if (m > MAX_TURN_M) m = MAX_TURN_M;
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
    /* waypoints keep publishing travelTime and estimatedArrivalTime after the
     * route is cancelled (measured: guidingProvider NONE, guidanceState
     * INACTIVE, isOnGuidableRoad false, yet travelTime 19500 and a full
     * arrival clock). Only the event list is allowed to say a route is live;
     * without this gate those notifications put a stale clock and a stale
     * arrow straight back onto the glass. */
    if (!live.nav_active) {
        s.turn = 0; s.dist = undefined; s.dist_m = undefined;
        s.remain = undefined; s.remain_m = undefined;
        s.arrival_hh = undefined; s.arrival_mm = undefined;
        s.eta = undefined; s.eta_min = undefined;
        s.road = ''; s.road_rank = 0; s.maneuver_dist = false;
    }
    /* A structured rawDistance (metres) is exact; the generic distance+unit
     * path is only a fallback for other firmware shapes. */
    var m = finite(s.dist_m) ? Math.round(s.dist_m) : toMetres(s);
    /* The arrow has two possible authors and they do not always agree. The
     * event list is the HUD's own source: it says RIGHT because the maneuver
     * is a right turn. Guidance.nextIntersection describes the junction, and
     * its direction can mean "carry on through this junction", so taking it
     * would draw a straight arrow under a right turn. A turn with a higher
     * rank holds until it goes stale; equal ranks refresh each other. */
    if (s.turn > 0) {
        var rank = s.turn_rank || 1;
        if (rank >= live.turn_rank || !live.turn_rank ||
            now - live.turn_at > TURN_HOLD_MS) {
            live.turn = s.turn;
            live.turn_rank = rank;
            live.turn_at = now;
        }
        live.maneuver_at = now;
        found = true;
    }
    /* Two sources carry the distance to the turn: nextIntersection's
     * rawDistance, which is metres and is rewritten on every change, and the
     * event list's formattedDistance, which is the string the HUD prints
     * ("117" METER, "1" KM) because its rawDistance is a dummy 1. The metres
     * win while they are fresh; the string keeps the card alive between
     * nextIntersection notifications, which come on change only. */
    if (finite(s.dist_m) && s.dist_m > 0) {
        live.distance_m = Math.min(Math.round(s.dist_m), MAX_TURN_M);
        live.nx_at = now;
        live.maneuver_at = now;
        found = true;
    } else if (s.maneuver_dist && m > 0) {
        if (now - live.nx_at >= NX_FRESH_MS || !(live.distance_m > 0))
            live.distance_m = Math.min(m, MAX_TURN_M);
        live.maneuver_at = now;
        found = true;
    }
    /* The route distance to the destination: waypoints' rawDistance. Nothing
     * on the turn card reads it, which is the point -- it is eight kilometres
     * of road, not the distance to the next junction. */
    if (finite(s.remain_m) && s.remain_m > 0) {
        /* The real route length, not a card-friendly 1000 km ceiling. A
         * 2345 km route must reach the strip as 2345000 and print 2345. */
        live.remain_m = Math.min(Math.round(s.remain_m), MAX_DIST_M);
        found = true;
    }
    /* A rank-1 name is the road under the car, not the one after the turn.
     * Keep it only while the card is actually showing a maneuver; otherwise
     * the district would sit under an arrow that is not there. */
    if (s.road && s.road_rank <= 1 &&
        !(live.turn > TURN_NONE || live.distance_m > 0 ||
          s.turn > TURN_NONE || s.maneuver_dist))
        s.road = '';
    if (s.road && s.road_rank >= live.road_rank) {
        live.road = s.road;
        live.road_rank = s.road_rank;
        found = true;
    }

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
        'next_turn=' + (v.next_turn || 0),
        'next_dist_m=' + (v.next_dist_m !== undefined ? v.next_dist_m : -1),
        'remain_m=' + v.remain_m,
        'arrival_hh=' + v.arrival_hh,
        'arrival_mm=' + v.arrival_mm,
        'eta_min=' + v.eta_min,
        'road=' + v.road,
        'lanes=' + (v.lanes || ''),
        'nav_active=' + v.nav_active,
        'limit_kmh=' + v.limit_kmh,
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
    var events = pmgSchema(all, EVENT_LIST);
    var pmgFields = Object.keys(pmg.fields || {});
    var guidanceFields = GUIDANCE_FIELDS.filter(function (f) {
        return !!(guidance.fields || {})[f];
    });
    var live = blank(), lastPublished = 0, publishedActive = false, elFail = 0;
    log('PMG fields: ' + short(pmgFields));
    log('Guidance fields: ' + short(guidanceFields));

    function ingest(field, v, quiet) {
        var s = scratch();
        var key = norm(field);
        if (key === 'nextintersection') extractIntersection(v, s);
        else if (key === 'currentroad' || key === 'currentlaneguiding')
            extractDescription(v, s);
        var lanesChanged = false;
        if (key === 'currentlaneguiding') {
            var gl = extractLanes(v, 0);
            if (gl !== live.lanes) {
                live.lanes = gl;
                live.lane_at = gl ? Date.now() : 0;
                lanesChanged = true;
            }
        }
        else extractStructured(v, s);   /* DestinationInfo from either service */
        walk(v, key, s, 0);            /* generic discovery for other shapes */
        /* currentRoad is the road under the car, and off guidance the unit
         * fills it with the district ("成都市 青羊区"). It stays a candidate,
         * but at rank 1, so the name the event list publishes after a turn
         * always wins. */
        if (key === 'currentroad' || key === 'currentlaneguiding')
            if (s.road) s.road_rank = 1;
        /* walk() finds the same rawDistance inside a DestinationInfo and would
         * hand it to the turn card as the distance to the next junction. Once
         * the field is known to be a route distance, the generic pass' guess
         * at it is discarded. */
        if (finite(s.remain_m)) { s.dist = undefined; s.dist_m = undefined; s.maneuver_dist = false; }
        var now = Date.now();
        /* Log every notification verbatim, including ones whose leaves the
         * extractor does not recognise yet. Real icon ids are only observable
         * on the unit; without this there is nothing to specialise against. */
        if (!quiet) rawLine(field, v);
        if (lanesChanged) live.last = now;
        if (merge(live, s, now) || (lanesChanged && live.nav_active)) {
            publish(live, true);
            publishedActive = true;
            lastPublished = now;
        }
    }

    /* ---- the guidance event list: the view the HUD itself reads --------
     * This is where the ARROW comes from. Guidance.nextIntersection ships an
     * empty serviceIcons[] on this unit, so the turn direction only ever
     * arrives here, as intersection.direction ("RIGHT") or
     * branch.branchType. One query a second, the same request the car's own
     * app makes, and a query is a read: no setter, no view registration. */
    function eventQuery() {
        return { viewConfigs: [{
            viewport: {
                startPoint: { anchorPoint: { standardReferencePoint: 'CCP' }, offsets: [] },
                maxElementCount: 6,
                endPoints: [],
                includedTypes: ['INCLUDE_ACTIVE_MANEUVERS', 'INCLUDE_LANE_GUIDINGS',
                                'INCLUDE_ALONG_MAIN_ROAD', 'INCLUDE_DESTINATIONS']
            },
            options: [],
            minimumUpdateIntervalMs: 1000,
            segmentItemRasterLength: 100
        }] };
    }

    var elEmpty = 0;
    function ingestEventList(reply) {
        var views = reply && reply.viewContent;
        var v = Array.isArray(views) ? views[0] : null;
        var evs = v && Array.isArray(v.eventsInView) ? v.eventsInView : [];
        var dist = reply && reply.currentDistances;
        var finalM = dist && dist.carDistanceToFinalDestination;
        /* queryContent is the view the HUD itself reads, so it is the honest
         * answer to "is there a route?". Measured on the unit with no
         * navigation: GuidanceEventListError = "INVALID", eventsInView = [],
         * carDistanceToFinalDestination = 0 -- while waypoints still carry a
         * whole travelTime and arrival clock. With a route: OK, at least one
         * event (alongMainRoad at minimum) and a positive final distance.
         * guidanceState is always INACTIVE on this unit even mid-route, so it
         * cannot be used for this. */
        var route = evs.length > 0 || (finite(finalM) && finalM > 0);
        if (!route) {
            /* Three misses, so one dropped answer does not blink the cards.
             * Clear everything, not just the arrow: the arrival clock is the
             * other half of what a cancelled route used to leave behind. */
            if (++elEmpty >= EL_EMPTY_LIMIT && (live.nav_active || publishedActive)) {
                live = blank();
                publishedActive = false;
                lastPublished = Date.now();
                publish(live, false);
                log('no route; arrival clock and arrow hidden');
            }
            return;
        }
        elEmpty = 0;
        var now = Date.now();
        live.last = now;
        if (!live.nav_active) {
            live.nav_active = 1;
            publish(live, true);
            publishedActive = true;
            lastPublished = now;
            log('route active; guidance cards enabled');
        }
        /* eventsInView is ordered nearest first but includes the road the car
         * is already on and lane guidances, neither of which is the maneuver.
         * The arrow must come from the first real turn, never from
         * alongMainRoad.mainRoadDirection -- that field says STRAIGHT_ON at
         * every moment of the route, so taking it would pin a straight arrow
         * on the card while the HUD shows a right turn. */
        var pick = null, pick2 = null, laneStr = '';
        for (var i = 0; i < evs.length; i++) {
            var k = Object.keys(evs[i] || {})[0];
            if (!laneStr) {
                var el = extractLanes(evs[i], 0);
                if (el) laneStr = el;
            }
            if (k === 'alongMainRoad' || k === 'laneChange') continue;
            if (!pick) pick = evs[i];
            else if (!pick2) pick2 = evs[i];
        }
        var lanesChanged = false;
        if (laneStr) {
            if (laneStr !== live.lanes) lanesChanged = true;
            live.lanes = laneStr;
            live.lane_at = Date.now();
        } else if (live.lanes && live.lane_at && Date.now() - live.lane_at > STALE_MS) {
            live.lanes = '';
            live.lane_at = 0;
            lanesChanged = true;
        }
        if (!pick) pick = evs[0];
        var s = scratch();
        extractEvent(pick, s);
        var nt = TURN_NONE, nd = -1;
        if (pick2) {
            var s2 = scratch();
            extractEvent(pick2, s2);
            if (s2.turn > TURN_NONE) nt = s2.turn;
            var k2 = Object.keys(pick2 || {})[0];
            var p2 = k2 ? pick2[k2] : null;
            if (finite(s2.dist) && s2.dist > 0)
                nd = Math.round(s2.dist * (UNIT_M[s2.unit] || 1));
            else if (p2 && p2.formattedDistance && finite(p2.formattedDistance.rawDistance) &&
                     p2.formattedDistance.rawDistance > 1)
                nd = Math.round(p2.formattedDistance.rawDistance);
        }
        var nextChanged = (nt !== live.next_turn || nd !== live.next_dist_m);
        live.next_turn = nt;
        live.next_dist_m = nd;
        /* The limit rides along with the maneuver, not instead of it: it is
         * in the same event and costs nothing to read. */
        live.limit_kmh = limitOf(pick);
        now = Date.now();
        live.last = now;
        if (merge(live, s, now) || lanesChanged || nextChanged || (now - lastPublished >= 5000)) {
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
            live.distance_m = -1;
            live.next_turn = 0;
            live.next_dist_m = -1;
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

    /* queryContent on the event list. Its provider is offered late, so the
     * car's own SDK gate is used: subscribeToAvailability, then ask. Called
     * from a setInterval, never inline in another proxy's chain -- the
     * binding deadlocks when buildProxy/init interleave with the SDK's own
     * SOME/IP traffic (kit/runtime/signals.js, nativeTick). */
    function attachEventList(schema) {
        var proxy = null, asking = false;
        function ask() {
            if (!proxy || asking) return;
            asking = true;
            Promise.resolve(proxy.callMethod('queryContent', eventQuery(), CALL_MS))
                .then(function (r) { ingestEventList(r); },
                      function (e) { elFail++; if (elFail % 30 === 1) log('event list: ' + e); })
                .then(function () { asking = false; });
        }
        return Promise.resolve(someip.buildProxy(schema, 'Main_Instance'))
            .then(function (p) { return p.init().then(function () { return p; }); })
            .then(function (p) {
                proxy = p;
                log('event list proxy ready; queryContent every ' + EL_MS + ' ms (read-only)');
                try {
                    p.subscribeToAvailability(function (a) { if (a) { elFail = 0; ask(); } });
                } catch (e) { log('event list availability gate: ' + e); }
                if (p.isAvailable && p.isAvailable()) ask();
                setInterval(ask, EL_MS);
                return 'events';
            });
    }

    Promise.all([
        attach('PMG', pmg, pmgFields, ['waypoints']),
        attach('Guidance', guidance, guidanceFields,
               ['nextIntersection', 'currentRoad', 'currentLaneGuiding', 'finalDestinationInfo'])
    ]).then(function () {
        return attachEventList(events);
    }).then(function () {
        log('listening for carplay guidance on PMG + Guidance + the event list (read-only)');
    }).catch(function (e) {
        log('FATAL ' + String(e && e.stack || e));
        process.exit(1);
    });
}

main();
