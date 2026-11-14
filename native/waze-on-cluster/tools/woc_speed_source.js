// SPDX-License-Identifier: GPL-3.0-or-later
'use strict';
/**
 * woc_speed_source - a standalone vehicle-speed reader for the fullscreen
 * speed pod. Adapted from ParkReel's parkreel-cluster-display speed source
 * (GPL-3.0-or-later), which solves the same problem: an OAP app is suspended
 * when its page is hidden, so it cannot be the only writer of the shared
 * speed sample the native renderer polls.
 *
 * Runs as a root systemd service, drops to the installed robertn_waze_cluster
 * app's OAP identity to borrow its SOME/IP permissions, and writes a plain
 * integer km/h to /dev/shm/waze-on-cluster-speed every <=500 ms -- the exact
 * file waze-on-cluster's speed_read_shared() polls once a second. -1 means
 * no fresh reading. The companion app may also write the same file; both
 * writers read the same Vehicle2.statusCarSpeed2 signal, so it is idempotent.
 */
const fs = require('fs');
const path = require('path');
const Module = require('module');
const IFACE = 'de.bmw.infotainment.vehicle.Vehicle2';
const FIELD = 'statusCarSpeed2';
const DIR = '/run/waze-on-cluster-speed';
const SHARED = '/dev/shm/waze-on-cluster-speed';
const mono = () => { const t = process.hrtime(); return t[0] * 1000 + Math.floor(t[1] / 1e6); };
const nativeTick = fn => new Promise((resolve, reject) => setImmediate(() => {
    try { Promise.resolve(fn()).then(resolve, reject); } catch (e) { reject(e); }
}));
function decode(data) {
    const raw = data && data.speedVehicleCentreOfGravity;
    // Same BMW wire conversion as car_vitals/draggy: 1/64 km/h, 0xffff invalid.
    if (typeof raw !== 'number' || !Number.isInteger(raw) || raw < 0 || raw === 65535 || raw / 64 > 350) return null;
    return raw / 64;
}
class SpeedSource {
    constructor(proxy, write, now, report, options) {
        this.proxy = proxy; this.write = write; this.now = now || mono;
        this.options = options || {}; this.samples = 0; this.invalidSamples = 0; this.readErrors = 0; this.readTimeouts = 0;
        this.report = report || (() => {}); this.reportKey = null; this.reportAt = -5000;
        this.availabilityWatch = false; this.subscription = false; this.error = null; this.errorDetail = '';
        this.live = false; this.available = false; this.pending = false; this.value = null;
        this.at = 0; this.lastFetch = -1000; this.lastWrite = -1000; this.lastValue = undefined; this.epoch = 0; this.revision = 0;
    }
    accept(data, epoch) { if (!this.live || epoch !== this.epoch || !this.available) return; this.value = decode(data); this.at = this.now(); ++this.revision;
        ++this.samples; if (this.value === null) ++this.invalidSamples; else this.lastValidAt = this.at; }
    async start() {
        this.live = true; this.startedAt = this.now(); this.lastValidAt = this.startedAt; const epoch = ++this.epoch;
        // Older firmware bindings may offer a getter without either subscription.
        // A failed optional subscription must not terminate the entire service.
        this.report({state:'starting',stage:'availability_subscription'});
        try {
            if (this.options.skipAvailability) throw Error('watchdog skipped unavailable subscription');
            await nativeTick(() => this.proxy.subscribeToAvailability(a => {
                if (!this.live || epoch !== this.epoch) return;
                ++this.revision; this.available = !!a;
                if (!a) { this.value = null; this.tick(); }
            }));
            this.availabilityWatch = true;
        } catch (_) { this.error = 'availability_subscription_unavailable'; }
        this.report({state:'starting',stage:'speed_subscription'});
        try {
            if (this.options.skipSubscription) throw Error('watchdog skipped unavailable subscription');
            await nativeTick(() => this.proxy.subscribe({ name: FIELD, onReceive: data => {
                if (!this.live || epoch !== this.epoch) return;
                this.available = true; this.accept(data, epoch);
            } }));
            this.subscription = true;
        } catch (_) { this.error = 'speed_subscription_unavailable'; }
        if (typeof this.proxy.isAvailable === 'function') {
            try { this.available = !!this.proxy.isAvailable(); } catch (_) {}
        }
        this.report({state:'starting',stage:'reading_speed'});
        this.timer = setInterval(() => this.tick(), 100); this.tick();
    }
    tick() {
        if (!this.live) return;
        const now = this.now(), epoch = this.epoch;
        // Notifications handle motion; a 1 Hz read refreshes stationary/unchanged speed.
        // Never allow overlapping reads or accept a reply older than a notification.
        if (now - this.lastValidAt > 60000 && this.options.restart) {
            this.live=false;clearInterval(this.timer);this.write('0 -1\n');
            this.report({state:'failed',stage:'reading_speed',reason:'speed_no_valid_sample_timeout'});
            this.options.restart();return;
        }
        // Native promises sometimes never settle after wake-up. Do not stack
        // requests. Restart only this reader if neither the read nor events recover.
        if (this.pending && now - this.lastFetch > 4000 && (this.value === null || now - this.at > 1500)) {
            ++this.readTimeouts; this.live = false; clearInterval(this.timer); this.write('0 -1\n');
            this.report({state:'failed',stage:'reading_speed',reason:'speed_read_timeout',readTimeouts:this.readTimeouts});
            if (this.options.restart) this.options.restart();
            return;
        }
        if (this.options.getter !== false && !this.pending && now - this.lastFetch >= 1000) {
            // Recheck availability after wake-up even if the binding missed its event.
            if (typeof this.proxy.isAvailable === 'function') {
                try {
                    const a = !!this.proxy.isAvailable();
                    if (a !== this.available) { ++this.revision; this.available = a; if (!a) this.value = null; }
                } catch (_) {}
            }
            this.lastFetch = now; this.pending = true; const before = this.revision;
            nativeTick(() => this.proxy.getValue(FIELD, 700)).then(data => {
                if (this.live && this.epoch === epoch && this.revision === before && this.now() - now <= 1500) {
                    this.available = true; this.accept(data, epoch); this.error = null; this.errorDetail = '';
                }
            }).catch(e => { if (this.live && this.epoch === epoch) { ++this.readErrors; this.error = 'speed_read_failed'; this.errorDetail = String(e && e.message || e).slice(0,240); } }).then(() => { this.pending = false; });
        }
        const value = this.available && now >= this.at && now - this.at <= 1500 ? this.value : null;
        const state = value !== null ? 'receiving' : !this.available ? 'waiting_provider' : 'waiting_sample';
        const key = state + ':' + this.error;
        if ((key !== this.reportKey && now - this.reportAt >= 1000) || now - this.reportAt >= 5000) {
            this.report({ state: state, stage:'reading_speed', samples:this.samples, invalidSamples:this.invalidSamples, readErrors:this.readErrors, readTimeouts:this.readTimeouts, sampleAgeMs:this.samples ? Math.max(0,now-this.at) : null, pendingRead:this.pending, getter:this.options.getter !== false, reason: value !== null ? '' : (this.error || 'no_fresh_speed'),
                detail: value !== null ? '' : this.errorDetail, fallbackZero: value === null,
                available: this.available, subscribed: this.subscription, availabilityWatch: this.availabilityWatch });
            this.reportKey = key; this.reportAt = now;
        }
        const rounded = value === null ? -1 : Math.round(value);
        if (rounded !== this.lastValue || now - this.lastWrite >= 500) {
            // Atomic small tmpfs sample, never map pixels or persistent storage.
            this.write(String(this.at) + ' ' + String(value === null ? -1 : value) + '\n');
            this.lastValue = rounded; this.lastWrite = now;
        }
    }
    stop() {
        this.live = false; ++this.epoch; clearInterval(this.timer); this.value = null;
        this.write('0 -1\n');
        return Promise.resolve().then(() => this.proxy.shutdown()).catch(() => {});
    }
}
function loadNative() {
    try { return require('someip'); } catch (_) {
        // Resolve the firmware's native module exactly beside MainApp, not a bundled SDK.
        const m = new Module('/usr/lib/oap-mainapp/woc-speed.js');
        m.paths = Module._nodeModulePaths('/usr/lib/oap-mainapp');
        return m.require('someip');
    }
}
/* The native tool's speed_read_shared() fscanf's one integer out of this
 * file and uses its mtime as freshness. Convert the supervisor's
 * "<monotonic_ms> <km/h>" sample into a plain, atomically renamed integer.
 * A missing or stale reading arrives as -1, which the pod draws as dashes. */
function publishShared(text) {
    const parts = String(text).trim().split(/\s+/);
    const v = Number(parts[1]);
    const kmh = Number.isFinite(v) && v >= 0 && v <= 350 ? Math.round(v) : -1;
    const tmp = SHARED + '.tmp';
    try {
        fs.writeFileSync(tmp, String(kmh) + '\n', { mode: 0o644 });
        fs.renameSync(tmp, SHARED);
    } catch (_) { /* a read-only /dev/shm leaves the pod on dashes, not a crash */ }
}
function reportStatus(status) {
    // Small diagnostic snapshot; no speed history or persistent per-tick logs.
    try {
        fs.writeFileSync(path.join(DIR, 'status.tmp'), JSON.stringify(status), { mode: 0o644 });
        fs.renameSync(path.join(DIR, 'status.tmp'), path.join(DIR, 'status.json'));
    } catch (_) {}
}
// Only use our installed app's identity and its MainApp-generated permissions.
// Generating an acl.json as root does not register it with the SOME/IP router.
function installedApp(root, io) {
    io = io || fs;
    const appId = 'robertn_waze_cluster';
    const registry = path.join(root, 'oap_12201/data/apps', appId + '.json');
    const fail = detail => { throw Error('speed_app_permissions_not_ready: ' + detail); };
    const validUid = uid => Number.isInteger(uid) && uid >= 12000 && uid <= 65535;
    function inspect(uid, selection) {
        const home = path.join(root, 'oap_' + uid);
        // MainApp owns application folders on some firmware. The directory's
        // owner is NOT the registered SOME/IP identity (nor its runtime gid).
        if (!io.lstatSync(home).isDirectory()) throw Error('home_not_directory');
        const pkg = JSON.parse(io.readFileSync(path.join(home, 'source/package.json'), 'utf8'));
        if (pkg.name !== appId) throw Error('package_identity_mismatch');
        const config = path.join(home, 'someipInterfaces', IFACE.replace(/\./g, '_') + '.json');
        if (!io.statSync(config).isFile()) throw Error('Vehicle2_config_not_file');
        return { uid: uid, gid: uid, home: home, config: config, selection: selection };
    }
    let entry;
    try {
        entry = JSON.parse(io.readFileSync(registry, 'utf8'));
    } catch (e) {
        // A present but corrupt/unreadable registry must not select an old app.
        if (e.code !== 'ENOENT') fail('registry_read:' + (e.code || e.message));
    }
    if (entry !== undefined) {
        if (!entry || !validUid(entry.userId)) fail('registry_invalid_uid');
        try { return inspect(entry.userId, 'mainapp-registry'); }
        catch (e) { fail('registered_uid=' + entry.userId + ':' + (e.code || e.message)); }
    }
    // Older firmware without this registry: accept a single matching installed
    // package only. Never borrow another app's permissions or guess duplicates.
    const matches = [], rejected = [];
    let names;
    try { names = io.readdirSync(root); }
    catch (e) { fail('app_root_read:' + (e.code || e.message)); }
    names.filter(n => /^oap_[0-9]+$/.test(n)).forEach(n => {
        const uid = Number(n.slice(4));
        if (!validUid(uid)) return;
        try { matches.push(inspect(uid, 'unique-package')); }
        catch (e) { if (rejected.length < 4) rejected.push(uid + ':' + (e.code || e.message)); }
    });
    if (matches.length !== 1) fail('registry_absent; matches=' + matches.length + '; ' + rejected.join(','));
    return matches[0];
}
function enterAppIdentity(config, runtime) {
    const p = runtime || process;
    // Only our root-owned helper bootstraps privileged; no config/native code
    // is loaded until the registered application's identity has been entered.
    const match = /^\/var\/opt\/public\/oap\/oap_([0-9]+)\/someipInterfaces\/de_bmw_infotainment_vehicle_Vehicle2\.json$/.exec(config || '');
    const uid = match ? Number(match[1]) : 0;
    if (!Number.isInteger(uid) || uid < 12000 || uid > 65535 || !p.getuid || p.getuid() !== 0)
        throw Error('speed_worker_invalid_bootstrap_identity');
    // Fork with uid/gid clears supplementary groups. mgu_persist is required
    // to traverse /var/opt/public; mgu_dlt is used by the firmware native logger.
    p.setgroups([uid, 'mgu_persist', 'mgu_dlt']);
    p.setgid(uid);
    p.setuid(uid);
    if (p.getuid() !== uid || p.getgid() !== uid || p.getgroups().indexOf(0) >= 0)
        throw Error('speed_worker_identity_drop_failed');
    return uid;
}
async function worker(config, write, report, options) {
    options = options || {};
    report({state:"starting",stage:"load_config"});
    // This function runs only after enterAppIdentity drops to our registered OAP uid.
    const cfg = JSON.parse(fs.readFileSync(config, 'utf8'));
    if (!cfg.fields || !cfg.fields[FIELD]) throw Error('Vehicle speed field unavailable');
    options.getter = !!cfg.fields[FIELD].getter;
    options.restart = () => setTimeout(() => process.exit(1), 100);
    report({state:'starting',stage:'load_native'});
    const native = loadNative();
    report({state:'starting',stage:'build_proxy_init'});
    const proxy = await new Promise((resolve, reject) => setImmediate(() => {
        try { native.buildProxy(cfg, '1').then(p => p.init().then(() => p)).then(resolve, reject); } catch (e) { reject(e); }
    }));
    const source = new SpeedSource(proxy, write, mono, report, options);
    const stop = () => { source.stop().then(() => process.exit(0)); setTimeout(() => process.exit(0), 1000); };
    process.on('SIGTERM', stop); process.on('SIGINT', stop);
    await source.start();
    console.log('woc speed: Vehicle2.statusCarSpeed2 started; subscription=' + source.subscription + ', getter fallback=1Hz; km/h=raw/64; missing/stale samples use diagnostic fallback zero');
}
// A parent outside the native binding can detect even a synchronous native
// deadlock. It never restarts CarPlay, the renderer, or the HMI app.
class Supervisor {
    constructor(deps) {
        this.d = deps; this.child = null; this.stopping = false; this.at = 0;
        this.retryAt = 0; this.restarts = 0; this.failures = 0; this.status = {};
        this.lastPublish = -5000; this.lastLog = -30000; this.logKey = '';
        this.skipAvailability = false; this.skipSubscription = false;
    }
    publish() {
        this.lastPublish = this.d.now();
        this.d.report(Object.assign({}, this.status, {restarts:this.restarts,
            retryInMs: this.child ? 0 : Math.max(0,this.retryAt-this.d.now()),
            pid:this.child ? this.child.pid || 0 : 0, uid:this.app ? this.app.uid : null, identity:'registered-oap-app', selection:this.app ? this.app.selection || '' : '',
            config:this.app ? this.app.config : ''}));
        const key = this.status.state + ':' + this.status.reason + ':' + this.status.stage;
        if (key !== this.logKey && this.d.now()-this.lastLog >= 30000) {
            this.d.log('speed reader: state=' + this.status.state + ' stage=' + (this.status.stage||'') + ' reason=' + (this.status.reason||'') + ' restarts=' + this.restarts +
                ' uid=' + (this.app ? this.app.uid : '') + ' selection=' + (this.app ? this.app.selection || '' : '') +
                ' detail=' + String(this.status.detail || '').slice(0,240));
            this.logKey = key; this.lastLog = this.d.now();
        }
    }
    tick() {
        if (this.stopping) return;
        const now = this.d.now();
        if (this.child && now-this.at > 15000 && !this.killing) {
            if (this.status.stage === 'availability_subscription') this.skipAvailability = true;
            if (this.status.stage === 'speed_subscription') this.skipSubscription = true;
            this.status = {state:'failed',stage:this.status.stage,reason:'speed_worker_watchdog_timeout'};
            this.d.write('0 -1\n'); this.killing = true; this.child.kill('SIGKILL'); this.publish();
        }
        if (!this.child && now >= this.retryAt) this.launch();
        if (now-this.lastPublish >= 5000) this.publish();
    }
    launch() {
        try {
            const app = this.d.find();
            if (this.app && this.app.config !== app.config) this.skipAvailability = this.skipSubscription = false;
            this.app = app;
            const child = this.d.fork(app, {skipAvailability:this.skipAvailability,skipSubscription:this.skipSubscription});
            this.child = child; this.killing = false; this.at = this.d.now();
            this.status = {state:'starting',stage:'fork_worker',reason:''}; this.publish();
            child.on('message', msg => {
                if (this.child !== child || this.stopping || this.killing || !msg) return;
                // A sample does not count as a status heartbeat: a reader stuck
                // during subscribe must still reach the steady-state loop.
                if (msg.type === 'sample' && typeof msg.text === 'string' && /^\d{1,16} (-1|\d{1,3}(?:\.\d{1,12})?)\n$/.test(msg.text)) {
                    const v=Number(msg.text.trim().split(' ')[1]); if(v===-1||(v>=0&&v<=350))this.d.write(msg.text);
                }
                if (msg.type === 'status' && msg.status && typeof msg.status === 'object') {
                    const status = {stage:this.status.stage};
                    ['state','reason','detail','stage'].forEach(k=>{if(typeof msg.status[k]==='string')status[k]=msg.status[k].slice(0,240);});
                    ['available','subscribed','availabilityWatch','fallbackZero','getter','pendingRead'].forEach(k=>{if(typeof msg.status[k]==='boolean')status[k]=msg.status[k];});
                    ['samples','invalidSamples','readErrors','readTimeouts','sampleAgeMs'].forEach(k=>{if(Number.isSafeInteger(msg.status[k])&&msg.status[k]>=0)status[k]=msg.status[k];});
                    this.at=this.d.now(); this.status=status;
                    if(status.state==='receiving')this.failures=0;
                    this.publish();
                }
            });
            child.on('error', e=>{
                if(this.child!==child)return;
                this.status={state:'failed',reason:'speed_worker_failed',detail:String(e.message).slice(0,240)};
                if(child.pid){this.killing=true;child.kill('SIGKILL');}else this.exited(child);
            });
            child.on('exit', ()=>this.exited(child));
        } catch(e) {
            this.status={state:'waiting_app',stage:'locate_permissions',reason:'speed_app_permissions_not_ready',detail:String(e.message).slice(0,240)};
            this.retryAt=this.d.now()+10000; this.publish();
        }
    }
    exited(child) {
        if(this.child!==child)return;
        this.child=null; this.d.write('0 -1\n');
        if(this.stopping)return;
        ++this.restarts; ++this.failures;
        this.retryAt=this.d.now()+Math.min(30000,5000*Math.pow(2,Math.min(3,this.failures-1)));
        if(this.status.state!=='failed')this.status={state:'failed',reason:'speed_worker_exited',stage:this.status.stage};
        this.publish();
    }
    stop() { this.stopping=true;this.d.write('0 -1\n');if(this.child)this.child.kill('SIGKILL'); }
}
function main() {
    const write = text => {
        /* The shared sample is the one the renderer actually reads. Publish
         * it first, and never let a diagnostic-snapshot failure stop it. */
        publishShared(text);
        try {
            fs.writeFileSync(path.join(DIR, 'sample.tmp'), text, { mode: 0o644 });
            fs.renameSync(path.join(DIR, 'sample.tmp'), path.join(DIR, 'sample'));
        } catch (_) {}
    };
    write('0 -1\n');
    const supervisor = new Supervisor({now:mono,write:write,report:reportStatus,log:line=>console.log(line),
        find:()=>installedApp('/var/opt/public/oap'),
        fork:(app,options)=>require('child_process').fork(__filename, ['--app-worker', app.config, JSON.stringify(options)], {
            stdio:['ignore','inherit','inherit','ipc']
        })});
    supervisor.tick(); const timer=setInterval(()=>supervisor.tick(),1000);
    const stop=()=>{clearInterval(timer);supervisor.stop();process.exit(0);};
    process.on('SIGTERM',stop);process.on('SIGINT',stop);
}
if (require.main === module) {
    if (process.argv[2] === '--app-worker') {
        // Parent alone owns /run snapshots; the unprivileged reader sends tiny IPC messages.
        const send = msg => { if(process.connected) process.send(msg); };
        if (!process.send) process.exit(1);
        process.on('disconnect', () => process.exit(0));
        Promise.resolve().then(() => {
            send({type:'status',status:{state:'starting',stage:'drop_identity'}});
            enterAppIdentity(process.argv[3]);
        }).then(() => worker(process.argv[3], text => send({type:'sample',text:text}), status => send({type:'status',status:status}), JSON.parse(process.argv[4] || '{}')))
            .catch(e => {send({type:'status',status:{state:'failed',reason:'speed_reader_init_failed',detail:String(e.message).slice(0,240)}}); console.error('speed reader: '+e.message); process.exitCode=1;setTimeout(()=>process.exit(1),100);});
    } else {
        try { main(); } catch(e) { reportStatus({state:'failed',reason:String(e.message).slice(0,300)}); console.error('speed badge unavailable: '+e.message); process.exit(1); }
    }
}
module.exports = { decode, SpeedSource, installedApp, Supervisor, loadNative, nativeTick, enterAppIdentity };
