// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 FullView contributors
/* Read-only SOME/IP reader for the right-dial OEM BC (on-board computer) card.
 *
 * Subscribes (zero setters, zero UDS) to:
 *   - de.bmw.body.Light (instance '1'): IndicatorSteeringColumn /
 *     IndicatorSteeringColumnComplete, bitmask 0x40 on operationColumnStalks
 *     (short press <= 1200ms cycles trip -> tpms -> media -> off -> trip;
 *     long press > 1200ms is ignored to preserve factory trip reset).
 *   - de.bmw.infotainment.KombiIF: travel distance, duration, avg fuel/elec,
 *     tank & EV range.
 *   - de.bmw.infotainment.vehicle.TPMS: tyre pressures, targets, temperatures.
 *   - de.bmw.infotainment.hmi.hmimediastate.HmiMediaState ('HMI_CID') &
 *     de.bmw.infotainment.entertainment.mediaplayer.MediaPlayer ('CarPlayMedia').
 *
 * Node 8.16.2 on the unit (ES5 only). No external dependencies. */
'use strict';

var fs = require('fs');
var path = require('path');

var IFACES = '/etc/oap/someip/someip-interfaces.json';
var OUT_PATH = process.env.WOC_BC_OUT || '/dev/shm/waze-on-cluster-bc';
var COVER_PATH = process.env.WOC_BC_COVER || '/dev/shm/waze-on-cluster-bc-cover';
var STATE_PATH = process.env.WOC_BC_STATE || '/var/opt/waze-on-cluster/bc.state';
var MAX_COVER_BYTES = 2 * 1024 * 1024;
var LIGHT_SVC = 'de.bmw.body.Light';
var KOMBI_SVC = 'de.bmw.infotainment.KombiIF';
var TPMS_SVC = 'de.bmw.infotainment.vehicle.TPMS';
var HMI_MEDIA_SVC = 'de.bmw.infotainment.hmi.hmimediastate.HmiMediaState';
var MEDIA_PLAYER_SVC = 'de.bmw.infotainment.entertainment.mediaplayer.MediaPlayer';

var BC_BIT = 0x40;
var SHORT_PRESS_MAX_MS = 1200;
var THROTTLE_MS = 1000;
var CALL_MS = 1500;
var POLL_MS = 6000;
var PAGES = ['trip', 'tpms', 'media', 'off'];

function finiteNum(x) {
    return typeof x === 'number' && isFinite(x);
}

function cleanText(s) {
    if (typeof s !== 'string') return '';
    return s.replace(/[\r\n\0]/g, ' ').replace(/\s+/g, ' ').trim();
}

function nextPage(cur) {
    var idx = PAGES.indexOf(cur);
    return PAGES[(idx < 0 ? 0 : idx + 1) % PAGES.length];
}

function createStateMachine(initialPage, onEmit) {
    var state = {
        page: PAGES.indexOf(initialPage) >= 0 ? initialPage : 'trip',
        trip_km_x10: -1,
        drive_min: -1,
        fuel_x10: -1,
        elec_x10: -1,
        range_km: -1,
        ev_range_km: -1,
        tpms_p: [-1, -1, -1, -1],
        tpms_target: [-1, -1, -1, -1],
        tpms_t: [-999, -999, -999, -999],
        tpms_w: [0, 0, 0, 0],
        playing: 0,
        title: '',
        artist: '',
        pos_s: -1,
        dur_s: -1,
        cover_rev: 0
    };
    var pressedAt = 0;
    var lastEmitAt = 0;
    var timer = null;
    var dirty = false;

    function snapshot() {
        return {
            page: state.page,
            trip_km_x10: state.trip_km_x10,
            drive_min: state.drive_min,
            fuel_x10: state.fuel_x10,
            elec_x10: state.elec_x10,
            range_km: state.range_km,
            ev_range_km: state.ev_range_km,
            tpms_p: state.tpms_p.slice(),
            tpms_target: state.tpms_target.slice(),
            tpms_t: state.tpms_t.slice(),
            tpms_w: state.tpms_w.slice(),
            playing: state.playing,
            title: state.title,
            artist: state.artist,
            pos_s: state.pos_s,
            dur_s: state.dur_s,
            cover_rev: state.cover_rev
        };
    }

    function emitNow(nowMs, reason) {
        if (timer) { clearTimeout(timer); timer = null; }
        dirty = false;
        lastEmitAt = nowMs;
        if (onEmit) onEmit(snapshot(), reason);
    }

    function scheduleEmit(nowMs) {
        dirty = true;
        var elapsed = lastEmitAt ? (nowMs - lastEmitAt) : THROTTLE_MS;
        if (elapsed >= THROTTLE_MS) {
            emitNow(nowMs, 'data');
        } else if (!timer) {
            timer = setTimeout(function () {
                timer = null;
                if (dirty) emitNow(Date.now(), 'throttle');
            }, THROTTLE_MS - elapsed);
        }
    }

    function onStalk(val, nowMs) {
        if (!val || typeof val !== 'object') return false;
        var mask = finiteNum(val.operationColumnStalks) ? val.operationColumnStalks : 0;
        var down = (mask & BC_BIT) !== 0;
        if (down && !pressedAt) {
            pressedAt = nowMs;
            return false;
        }
        if (!down && pressedAt) {
            var dt = nowMs - pressedAt;
            pressedAt = 0;
            if (dt >= 0 && dt <= SHORT_PRESS_MAX_MS) {
                state.page = nextPage(state.page);
                emitNow(nowMs, 'page');
                return true;
            }
        }
        return false;
    }

    function updateData(patch, nowMs) {
        if (!patch || typeof patch !== 'object') return false;
        var changed = false;
        Object.keys(patch).forEach(function (k) {
            var v = patch[k];
            if (Array.isArray(v) && Array.isArray(state[k])) {
                for (var i = 0; i < v.length && i < state[k].length; i++) {
                    if (v[i] !== undefined && v[i] !== state[k][i]) {
                        state[k][i] = v[i];
                        changed = true;
                    }
                }
            } else if (v !== undefined && v !== state[k]) {
                state[k] = v;
                changed = true;
            }
        });
        if (changed) scheduleEmit(nowMs);
        return changed;
    }

    return {
        state: snapshot,
        onStalk: onStalk,
        updateData: updateData,
        emitNow: emitNow,
        dispose: function () { if (timer) { clearTimeout(timer); timer = null; } }
    };
}

function normalizePressKpa(v) {
    if (!finiteNum(v) || v < 0 || v >= 65530) return -1;
    /* BMW signals may report kPa (180..450), bar (1.8..4.5), or 0.1 bar (18..45) */
    if (v > 0 && v < 10) return Math.round(v * 100);
    if (v >= 10 && v <= 60) return Math.round(v * 10);
    if (v >= 80 && v <= 900) return Math.round(v);
    return -1;
}

function normalizeTempC(v) {
    if (!finiteNum(v) || v <= -100 || v >= 250) return -999;
    return Math.round(v);
}

function parseKombi(field, v) {
    if (!v || typeof v !== 'object') return null;
    var patch = {};
    if (field === 'statusBordcomputerTravelData') {
        var dist = finiteNum(v.wayPassed) && v.wayPassed < 65535 ? v.wayPassed
                 : finiteNum(v.distance) ? v.distance
                 : finiteNum(v.travelDistance) ? v.travelDistance : null;
        if (dist !== null && dist >= 0 && dist < 1000000)
            patch.trip_km_x10 = Math.round(dist * 10);
        var mins = null;
        if (finiteNum(v.rideDurationHours) && finiteNum(v.rideDurationMinutes) &&
            v.rideDurationHours < 4095 && v.rideDurationMinutes < 255) {
            mins = v.rideDurationHours * 60 + v.rideDurationMinutes;
        } else if (finiteNum(v.drivingTimeMinutes)) {
            mins = v.drivingTimeMinutes;
        } else if (finiteNum(v.durationMinutes)) {
            mins = v.durationMinutes;
        } else if (finiteNum(v.drivingTime)) {
            mins = v.drivingTime;
        }
        if (mins !== null && mins >= 0 && mins < 100000)
            patch.drive_min = Math.round(mins);
    } else if (field === 'statusBordcomputerAverage') {
        if (finiteNum(v.consumptionAverage1BC1) && v.consumptionAverage1BC1 > 0 && v.consumptionAverage1BC1 < 1000)
            patch.fuel_x10 = Math.round(v.consumptionAverage1BC1);
    } else if (field === 'consumptionAverage1BC1') {
        var f = finiteNum(v.value) ? v.value
              : finiteNum(v.consumption) ? v.consumption
              : finiteNum(v) ? v : null;
        if (f !== null && f >= 0 && f < 200)
            patch.fuel_x10 = Math.round(f * 10);
    } else if (field === 'statusConsumptionAverageElectricVehicle') {
        if (finiteNum(v.consumptionAverageElectricVehicleBC1) &&
            v.consumptionAverageElectricVehicleBC1 >= 0 &&
            v.consumptionAverageElectricVehicleBC1 < 4095)
            patch.elec_x10 = Math.round(v.consumptionAverageElectricVehicleBC1);
    } else if (field === 'consumptionAverageElectricBC1') {
        var e = finiteNum(v.value) ? v.value
              : finiteNum(v.consumption) ? v.consumption
              : finiteNum(v) ? v : null;
        if (e !== null && e >= 0 && e < 200)
            patch.elec_x10 = Math.round(e * 10);
    } else if (field === 'statusRangeTankStatus') {
        var r = finiteNum(v.range) ? v.range
              : finiteNum(v.totalRange) ? v.totalRange : null;
        if (r !== null && r >= 0 && r < 10000)
            patch.range_km = Math.round(r);
    } else if (field === 'displayRangeElectricVehicle') {
        var er = finiteNum(v.displayRangeElectricVehicle) && v.displayRangeElectricVehicle < 4095
               ? v.displayRangeElectricVehicle
               : finiteNum(v.range) ? v.range
               : finiteNum(v.electricRange) ? v.electricRange
               : finiteNum(v) ? v : null;
        if (er !== null && er >= 0 && er < 10000)
            patch.ev_range_km = Math.round(er);
    } else if (field === 'statusECORange') {
        if (finiteNum(v.displayRangeECO) && v.displayRangeECO >= 0 && v.displayRangeECO < 4095)
            patch.ev_range_km = Math.round(v.displayRangeECO);
    }
    return Object.keys(patch).length ? patch : null;
}

function pickWheelArray(v) {
    if (Array.isArray(v)) return v;
    if (!v || typeof v !== 'object') return null;
    if (Array.isArray(v.values)) return v.values;
    if (Array.isArray(v.tyres)) return v.tyres;
    if (Array.isArray(v.wheels)) return v.wheels;
    var keys = [
        ['actualValuePressureTyreFLH', 'actualValuePressureTyreFRH', 'actualValuePressureTyreRLH', 'actualValuePressureTyreRRH'],
        ['targetPressureTyreFLH', 'targetPressureTyreFRH', 'targetPressureTyreRLH', 'targetPressureTyreRRH'],
        ['actualValueTemperatureTyreFLH', 'actualValueTemperatureTyreFRH', 'actualValueTemperatureTyreRLH', 'actualValueTemperatureTyreRRH'],
        ['frontLeft', 'frontRight', 'rearLeft', 'rearRight'],
        ['fl', 'fr', 'rl', 'rr'],
        ['FL', 'FR', 'RL', 'RR']
    ];
    for (var i = 0; i < keys.length; i++) {
        var k = keys[i];
        if (k[0] in v || k[1] in v || k[2] in v || k[3] in v)
            return [v[k[0]], v[k[1]], v[k[2]], v[k[3]]];
    }
    return null;
}

function parseTpms(field, v, prevTargets, prevPress) {
    var arr = pickWheelArray(v);
    if (!arr) return null;
    var isRawStruct = v && !Array.isArray(v) && (
        'actualValuePressureTyreFLH' in v ||
        'targetPressureTyreFLH' in v ||
        'actualValueTemperatureTyreFLH' in v
    );
    var patch = {};
    var i;
    if (field === 'statusTyrePressure') {
        var p = [-1, -1, -1, -1];
        for (i = 0; i < 4; i++) {
            var rawP = arr[i] && typeof arr[i] === 'object' ? arr[i].pressure : arr[i];
            if (isRawStruct)
                p[i] = (finiteNum(rawP) && rawP > 0 && rawP < 100) ? Math.round(rawP * 10) : -1;
            else
                p[i] = normalizePressKpa(rawP);
        }
        patch.tpms_p = p;
    } else if (field === 'statusTargetTyrePressure') {
        var tp = [-1, -1, -1, -1];
        for (i = 0; i < 4; i++) {
            var rawT = arr[i] && typeof arr[i] === 'object' ? arr[i].pressure : arr[i];
            if (isRawStruct)
                tp[i] = (finiteNum(rawT) && rawT > 0 && rawT < 100) ? Math.round(rawT * 10) : -1;
            else
                tp[i] = normalizePressKpa(rawT);
        }
        patch.tpms_target = tp;
    } else if (field === 'statusTyreTemperature') {
        var tc = [-999, -999, -999, -999];
        for (i = 0; i < 4; i++) {
            var rawC = arr[i] && typeof arr[i] === 'object' ? arr[i].temperature : arr[i];
            if (isRawStruct)
                tc[i] = (finiteNum(rawC) && rawC > 0 && rawC < 200) ? Math.round(rawC - 50) : -999;
            else
                tc[i] = normalizeTempC(rawC);
        }
        patch.tpms_t = tc;
    }
    var curP = patch.tpms_p || prevPress || [-1, -1, -1, -1];
    var curT = patch.tpms_target || prevTargets || [-1, -1, -1, -1];
    if (patch.tpms_p || patch.tpms_target) {
        var w = [0, 0, 0, 0];
        for (i = 0; i < 4; i++) {
            if (curP[i] > 0 && ((curT[i] > 0 && (curT[i] - curP[i] >= 30 || curP[i] * 100 < curT[i] * 85)) || curP[i] < 180))
                w[i] = 1;
        }
        patch.tpms_w = w;
    }
    return Object.keys(patch).length ? patch : null;
}

function parseMedia(v) {
    if (typeof v === 'string') {
        if (/PLAY/i.test(v) && !/PAUSE|STOP|UNKNOWN/i.test(v)) return { playing: 1 };
        if (/PAUSE|STOP/i.test(v)) return { playing: 0 };
        return null;
    }
    if (!v || typeof v !== 'object') return null;
    var patch = {};
    if (Array.isArray(v)) {
        for (var i = 0; i < v.length; i++) {
            var entry = v[i];
            if (!entry) continue;
            var ek = typeof entry.key === 'string' ? entry.key
                   : (entry.key === 3 ? 'TITLE'
                   : entry.key === 5 ? 'ARTIST'
                   : entry.key === 17 ? 'COVER_FILE' : '');
            if (!ek) continue;
            var sv = entry.value && typeof entry.value.stringValue === 'string' ? entry.value.stringValue : '';
            if (ek === 'TITLE') patch.title = cleanText(sv);
            else if (ek === 'ARTIST') patch.artist = cleanText(sv);
            else if (ek === 'COVER_FILE') patch.cover_file = sv.replace(/\0/g, '').trim();
        }
        return Object.keys(patch).length ? patch : null;
    }
    if (typeof v.COVER_FILE === 'string') patch.cover_file = v.COVER_FILE.replace(/\0/g, '').trim();
    else if (typeof v.coverFile === 'string') patch.cover_file = v.coverFile.replace(/\0/g, '').trim();
    var title = v.title || v.trackName || v.songTitle || (v.track && v.track.title);
    var artist = v.artist || v.artistName || (v.track && v.track.artist);
    if (typeof title === 'string') patch.title = cleanText(title);
    if (typeof artist === 'string') patch.artist = cleanText(artist);
    if (typeof v.playing === 'boolean') patch.playing = v.playing ? 1 : 0;
    else if (typeof v.playbackState === 'string')
        patch.playing = (/PLAY/i.test(v.playbackState) && !/PAUSE|STOP/i.test(v.playbackState)) ? 1 : 0;
    else if (typeof v.playerState === 'string')
        patch.playing = (/PLAY/i.test(v.playerState) && !/PAUSE|STOP/i.test(v.playerState)) ? 1 : 0;
    else if (finiteNum(v.state))
        patch.playing = v.state === 1 ? 1 : 0;
    if (finiteNum(v.elapsed) && v.elapsed >= 0 && v.elapsed < 86400000)
        patch.pos_s = Math.floor(v.elapsed / 1000);
    if (finiteNum(v.total) && v.total >= 0 && v.total < 86400000)
        patch.dur_s = Math.floor(v.total / 1000);
    var pos = finiteNum(v.position) ? v.position
            : finiteNum(v.elapsedTime) ? v.elapsedTime
            : finiteNum(v.pos_s) ? v.pos_s : null;
    var dur = finiteNum(v.duration) ? v.duration
            : finiteNum(v.totalTime) ? v.totalTime
            : finiteNum(v.dur_s) ? v.dur_s : null;
    if (pos !== null && pos >= 0 && pos < 86400) patch.pos_s = Math.round(pos);
    if (dur !== null && dur >= 0 && dur < 86400) patch.dur_s = Math.round(dur);
    return Object.keys(patch).length ? patch : null;
}

function formatSharedFile(s) {
    var lines = [
        'page=' + s.page,
        'trip_km_x10=' + s.trip_km_x10,
        'drive_min=' + s.drive_min,
        'fuel_x10=' + s.fuel_x10,
        'elec_x10=' + s.elec_x10,
        'range_km=' + s.range_km,
        'ev_range_km=' + s.ev_range_km,
        'playing=' + s.playing,
        'pos_s=' + s.pos_s,
        'dur_s=' + s.dur_s,
        'cover_rev=' + (s.cover_rev || 0),
        'title=' + cleanText(s.title),
        'artist=' + cleanText(s.artist)
    ];
    for (var i = 0; i < 4; i++) {
        lines.push('tpms_p' + i + '=' + s.tpms_p[i]);
        lines.push('tpms_target' + i + '=' + s.tpms_target[i]);
        lines.push('tpms_t' + i + '=' + s.tpms_t[i]);
        lines.push('tpms_w' + i + '=' + s.tpms_w[i]);
    }
    return lines.join('\n') + '\n';
}

function writeAtomicBytes(filePath, buf, mode) {
    var tmp = filePath + '.tmp.' + process.pid;
    fs.writeFileSync(tmp, buf, { mode: mode || 0o644 });
    try { fs.chmodSync(tmp, mode || 0o644); } catch (e) {}
    fs.renameSync(tmp, filePath);
}

function fnv1aHash(buf) {
    if (!buf || !buf.length) return 'empty';
    var h = 2166136261;
    for (var i = 0; i < buf.length; i++) {
        h ^= buf[i];
        h = (h + (h << 1) + (h << 4) + (h << 7) + (h << 8) + (h << 24)) >>> 0;
    }
    return buf.length + ':' + h.toString(16);
}

function toBytesBuffer(raw) {
    if (!raw) return null;
    if (Buffer.isBuffer(raw)) return raw;
    if (raw instanceof Uint8Array) return Buffer.from(raw);
    if (Array.isArray(raw)) return Buffer.from(raw);
    if (typeof raw === 'string' && raw.length) {
        try { return Buffer.from(raw, 'base64'); } catch (e) { return null; }
    }
    if (typeof raw === 'object') {
        if (Buffer.isBuffer(raw.data)) return raw.data;
        if (Array.isArray(raw.data)) return Buffer.from(raw.data);
        if (raw.value) return toBytesBuffer(raw.value);
    }
    return null;
}

function normArtId(v) {
    if (v === undefined || v === null) return '';
    if (typeof v === 'number' || typeof v === 'string' || typeof v === 'boolean') return String(v);
    if (typeof v === 'object') {
        if (typeof v.value === 'number' || typeof v.value === 'string') return String(v.value);
        if (v.high !== undefined || v.low !== undefined) return String(v.high || 0) + ':' + String(v.low || 0);
        try { return JSON.stringify(v); } catch (e) { return ''; }
    }
    return '';
}

function createCoverManager(opts) {
    var outPath = (opts && opts.coverPath) || COVER_PATH;
    var onRev = opts && opts.onRev;
    var rev = 0;
    var lastHash = '';
    var chunkState = null;
    var fileSeq = 0;

    function clearCover(nowMs) {
        chunkState = null;
        if (!lastHash && rev === 0) return false;
        lastHash = '';
        rev = 0;
        try { if (fs.existsSync(outPath)) fs.unlinkSync(outPath); } catch (e) {}
        if (onRev) onRev(rev, nowMs);
        return true;
    }

    function applyBytes(buf, nowMs) {
        if (!buf || !buf.length || buf.length > MAX_COVER_BYTES) return false;
        var h = fnv1aHash(buf);
        if (h === lastHash && rev > 0) return false;
        lastHash = h;
        rev++;
        try { writeAtomicBytes(outPath, buf, 0o644); } catch (e) { return false; }
        if (onRev) onRev(rev, nowMs);
        return true;
    }

    function feedCoverArt(v, nowMs) {
        if (!v || typeof v !== 'object' || Array.isArray(v)) return false;
        if (v.sink === 1 || v.sink === 2 || v.sink === 'FOND_LEFT' || v.sink === 'FOND_RIGHT')
            return false;
        var chunk = toBytesBuffer(v.coverArt);
        var cid = normArtId(v.coverArtId) + ':' + normArtId(v.trackId);
        var totalSize = finiteNum(v.totalSize) ? v.totalSize : (chunk ? chunk.length : 0);
        var offset = (finiteNum(v.offset) && v.offset >= 0) ? v.offset : 0;
        if (!chunk || !chunk.length || totalSize <= 0) {
            /* Ignore transient empty/zero-size coverArt refreshes from BMW
             * HmiMediaState while playing so album art never flickers away;
             * explicit clearCover() (or empty media state) clears it instead. */
            if (totalSize === 0 && opts && opts.clearOnEmpty) clearCover(nowMs);
            return false;
        }
        if (totalSize > MAX_COVER_BYTES) return false;
        if (offset === 0 && chunk.length >= totalSize) {
            chunkState = null;
            var full = chunk.length === totalSize ? chunk : chunk.slice(0, totalSize);
            return applyBytes(full, nowMs);
        }
        if (offset === 0 || !chunkState || chunkState.id !== cid || chunkState.totalSize !== totalSize) {
            chunkState = { id: cid, totalSize: totalSize, buf: Buffer.alloc(totalSize), written: 0 };
        }
        var copyLen = Math.max(0, Math.min(chunk.length, chunkState.totalSize - offset));
        if (copyLen > 0) {
            chunk.copy(chunkState.buf, offset, 0, copyLen);
            chunkState.written = Math.max(chunkState.written, offset + copyLen);
        }
        if (chunkState.written >= chunkState.totalSize) {
            var doneBuf = chunkState.buf;
            chunkState = null;
            return applyBytes(doneBuf, nowMs);
        }
        return false;
    }

    function loadCoverFile(filePath, nowMs) {
        if (!filePath || typeof filePath !== 'string' || filePath.length > 360) return;
        var seq = ++fileSeq;
        fs.stat(filePath, function (err, st) {
            if (err || !st || !st.isFile() || st.size <= 0 || st.size > MAX_COVER_BYTES || seq !== fileSeq)
                return;
            fs.readFile(filePath, function (err2, buf) {
                if (err2 || !buf || seq !== fileSeq) return;
                applyBytes(buf, nowMs || Date.now());
            });
        });
    }

    return {
        feedCoverArt: feedCoverArt,
        loadCoverFile: loadCoverFile,
        applyBytes: applyBytes,
        clearCover: clearCover,
        rev: function () { return rev; }
    };
}

function writeAtomic(filePath, content, mode) {
    var tmp = filePath + '.tmp.' + process.pid;
    fs.writeFileSync(tmp, content, { encoding: 'utf8', mode: mode || 0o644 });
    try { fs.chmodSync(tmp, mode || 0o644); } catch (e) {}
    fs.renameSync(tmp, filePath);
}

function loadSavedPage() {
    try {
        var raw = fs.readFileSync(STATE_PATH, 'utf8').trim();
        if (PAGES.indexOf(raw) >= 0) return raw;
    } catch (e) {}
    return 'trip';
}

function savePage(page) {
    try {
        var dir = path.dirname(STATE_PATH);
        if (!fs.existsSync(dir)) fs.mkdirSync(dir);
        writeAtomic(STATE_PATH, page + '\n', 0o644);
    } catch (e) {}
}

function main() {
    var probe = process.argv.indexOf('--probe') >= 0;
    var someip = require('/usr/lib/someip.node');
    var pmgSchema = require('./pmg_schema.js');
    var all = JSON.parse(fs.readFileSync(IFACES, 'utf8'));

    var initialPage = probe ? 'trip' : loadSavedPage();
    var sm = createStateMachine(initialPage, function (snap, reason) {
        if (probe) return;
        try {
            writeAtomic(OUT_PATH, formatSharedFile(snap), 0o644);
            if (reason === 'page') savePage(snap.page);
        } catch (e) {
            console.error('[bc_feed] write failed:', e.message);
        }
    });
    if (!probe) sm.emitNow(Date.now(), 'init');
    var coverMgr = createCoverManager({
        coverPath: COVER_PATH,
        onRev: function (rev, nowMs) {
            if (probe) return;
            sm.updateData({ cover_rev: rev }, nowMs || Date.now());
        }
    });

    function logProbe(svc, field, val) {
        if (!probe) return;
        console.log('[probe] ' + svc + '.' + field + ' = ' + JSON.stringify(val));
    }

    function subscribeSvc(label, svcName, instance, fields, pollFields, handler) {
        var schema;
        try { schema = pmgSchema(all, svcName); } catch (e) {
            console.log('[bc_feed] schema missing for ' + svcName + ': ' + e.message);
            return Promise.resolve();
        }
        var availFields = fields.filter(function (f) { return !!(schema.fields && schema.fields[f]); });
        var availEvents = fields.filter(function (f) { return !!(schema.events && schema.events[f]); });
        return Promise.resolve(someip.buildProxy(schema, instance))
            .then(function (p) { return p.init().then(function () { return p; }); })
            .then(function (p) {
                console.log('[bc_feed] ' + label + ' ready (fields=' + availFields.length +
                            ', events=' + availEvents.length + ')');
                availFields.concat(availEvents).forEach(function (f) {
                    Promise.resolve(p.subscribe({
                        name: f,
                        onReceive: function (v) {
                            logProbe(label, f, v);
                            handler(f, v);
                        }
                    })).catch(function (e) {
                        console.log('[bc_feed] ' + label + ' sub ' + f + ': ' + e);
                    });
                });
                if (pollFields && pollFields.length) {
                    var poll = function () {
                        pollFields.forEach(function (f) {
                            if (!(schema.fields && schema.fields[f])) return;
                            Promise.resolve(p.getValue(f, CALL_MS)).then(function (v) {
                                if (v !== undefined && v !== null) {
                                    logProbe(label, f, v);
                                    handler(f, v);
                                }
                            }, function () {});
                        });
                    };
                    poll();
                    setInterval(poll, POLL_MS);
                }
            }).catch(function (e) {
                console.log('[bc_feed] ' + label + ' attach failed: ' + e);
            });
    }

    var tasks = [
        subscribeSvc('Light', LIGHT_SVC, '1',
            ['IndicatorSteeringColumn', 'IndicatorSteeringColumnComplete'],
            [],
            function (f, v) { sm.onStalk(v, Date.now()); }),
        subscribeSvc('KombiIF', KOMBI_SVC, '1',
            ['statusBordcomputerTravelData', 'statusBordcomputerAverage',
             'statusConsumptionAverageElectricVehicle', 'statusRangeTankStatus', 'displayRangeElectricVehicle', 'statusECORange'],
            ['statusBordcomputerTravelData', 'statusBordcomputerAverage',
             'statusConsumptionAverageElectricVehicle', 'statusRangeTankStatus', 'displayRangeElectricVehicle', 'statusECORange'],
            function (f, v) {
                var patch = parseKombi(f, v);
                if (patch) sm.updateData(patch, Date.now());
            }),
        subscribeSvc('TPMS', TPMS_SVC, '1',
            ['statusTyrePressure', 'statusTargetTyrePressure', 'statusTyreTemperature'],
            ['statusTyrePressure', 'statusTargetTyrePressure', 'statusTyreTemperature'],
            function (f, v) {
                var cur = sm.state();
                var patch = parseTpms(f, v, cur.tpms_target, cur.tpms_p);
                if (patch) sm.updateData(patch, Date.now());
            }),
        subscribeSvc('MediaPlayer', MEDIA_PLAYER_SVC, 'CarPlayMedia',
            ['currentItemMetadata', 'currentItemTime', 'playerState'],
            ['currentItemMetadata', 'currentItemTime', 'playerState'],
            function (f, v) {
                var patch = parseMedia(v);
                if (!patch) return;
                var cf = patch.cover_file;
                delete patch.cover_file;
                if (Object.keys(patch).length) sm.updateData(patch, Date.now());
                if (cf) coverMgr.loadCoverFile(cf, Date.now());
            }),
        subscribeSvc('HmiMediaState', HMI_MEDIA_SVC, 'HMI_CID',
            ['coverArt'],
            ['coverArt'],
            function (f, v) {
                if (f === 'coverArt') coverMgr.feedCoverArt(v, Date.now());
            })
    ];

    Promise.all(tasks).then(function () {
        console.log('[bc_feed] running (mode=' + (probe ? 'probe-30s' : 'live') + ')');
        if (probe) {
            setTimeout(function () {
                console.log('[bc_feed] --probe 30s complete');
                process.exit(0);
            }, 30000);
        }
    });
}

if (require.main === module) {
    main();
} else {
    module.exports = {
        PAGES: PAGES,
        BC_BIT: BC_BIT,
        SHORT_PRESS_MAX_MS: SHORT_PRESS_MAX_MS,
        nextPage: nextPage,
        createStateMachine: createStateMachine,
        parseKombi: parseKombi,
        parseTpms: parseTpms,
        parseMedia: parseMedia,
        createCoverManager: createCoverManager,
        formatSharedFile: formatSharedFile
    };
}
