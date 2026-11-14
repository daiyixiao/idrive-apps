'use strict';
/**
 * speed_source - the car's live speed -> the native tool's self-drawn pod.
 *
 * Vehicle2.statusCarSpeed2 is the same signal the head unit's own "parked
 * only" logic uses: speedVehicleCentreOfGravity in 1/64 km/h, 65535 for "no
 * reading". The tool needs no SOME/IP of its own; it takes a whole km/h over
 * the control socket as {"cmd":"speed","kmh":"68"}.
 *
 * The control socket is open only while one of this app's pages is visible,
 * and the driver looks at the cluster, not at this app. So the reading also
 * goes to a world-readable file in /dev/shm that the tool polls; the file's
 * mtime is its freshness, and a stalled app shows dashes, not an old number.
 *
 * A signal that does not change is not notified (a car standing still), so
 * poll getValue() every 2 s as well as subscribing. That same tick rewrites
 * the file and resends on the socket, which is how a reconnect catches up.
 */
const fs = require('fs');

const IFACE = 'de.bmw.infotainment.vehicle.Vehicle2';
const INSTANCE = '1';
const FIELD = 'statusCarSpeed2';
const POLL_MS = 2000;
const SCALE = 0.015625;
const INVALID = 65535;
const SHARED_PATH = '/dev/shm/waze-on-cluster-speed';

function kmhOf(value) {
    const raw = value && value.speedVehicleCentreOfGravity;
    if (typeof raw !== 'number' || !isFinite(raw) || raw === INVALID || raw < 0) return null;
    return Math.round(raw * SCALE);
}

/* A rename keeps the tool from reading half a number. /dev/shm is world
 * writable, so this needs no permission the app does not already have. */
function writeShared(kmh, path = SHARED_PATH) {
    const tmp = `${path}.tmp`;
    try {
        fs.writeFileSync(tmp, `${kmh === null ? -1 : kmh}\n`, { mode: 0o644 });
        fs.renameSync(tmp, path);
    } catch (err) {
        /* the socket may still be up; the tool then falls back to dashes */
    }
}

function watch(someipBuilders, control, log, options) {
    const pollMs = (options && options.pollMs) || POLL_MS;
    let proxy = null;
    let current = null;
    let stopped = false;
    let timer = null;

    const send = () => {
        if (stopped) return;
        const value = current === null ? -1 : current;
        writeShared(value);
        /* The socket is closed whenever the page is hidden. A send on a
         * closed socket must never take the timer (or the process) down:
         * the shared file above is what keeps the pod fed while hidden. */
        try {
            control.render.send({ cmd: 'speed', kmh: String(value) });
        } catch (_) {}
    };

    const tick = () => {
        if (stopped) return;
        if (proxy && proxy[FIELD] && typeof proxy[FIELD].getValue === 'function') {
            Promise.resolve()
                .then(() => proxy[FIELD].getValue())
                .then((v) => {
                    const k = kmhOf(v);
                    if (k !== null) current = k;
                })
                .catch(() => {});
        }
        /* Send on this tick, not in getValue's promise: a provider that has
         * gone quiet still has to be told the tool's last value is stale. */
        send();
    };

    Promise.resolve()
        .then(() => someipBuilders.buildTypedProxy(IFACE, INSTANCE))
        .then((p) => { proxy = p; return proxy.init(); })
        .then(() => proxy.waitUntilAvailable())
        .then(() => proxy[FIELD].subscribe((v) => {
            const k = kmhOf(v);
            if (k !== null) current = k;
        }))
        .then(() => proxy[FIELD].getValue())
        .then((v) => {
            const k = kmhOf(v);
            if (k !== null) current = k;
        })
        .catch((err) => log && log.warn(`vehicle speed unavailable from ${IFACE}: ${err && err.message}`))
        .then(() => { if (!stopped) send(); });

    /* Do NOT unref this timer. With the page hidden the control socket is
     * closed, and an unref'd interval is the last handle keeping the app's
     * event loop alive: Node then exits and the shared file stops being
     * written, which is exactly the "always dashes" failure on the car.
     * stop() clears it on shutdown, so this does not block a clean exit. */
    timer = setInterval(tick, pollMs);

    return {
        stop() {
            stopped = true;
            if (timer) clearInterval(timer);
            timer = null;
        },
        speed: () => current,
    };
}

module.exports = { watch, kmhOf, writeShared, IFACE, INSTANCE, FIELD, POLL_MS, SCALE, INVALID, SHARED_PATH };
