// SPDX-License-Identifier: GPL-3.0-or-later
'use strict';
/* Optional, install-time setup. Node 8, bounded reads, no polls/restarts. It
 * preserves the firmware scheduler preload and declines external EnvironmentFiles
 * rather than guessing which LD_PRELOAD would win. carplay loads it at its next
 * normal start. No stock binaries or upstream patch locations are edited here. */
var fs = require('fs'), path = require('path'), cp = require('child_process');
var locator = require('./carplay_locate');
var HOME = '/var/opt/waze-on-cluster';
var ENV = HOME + '/trip-cards.env';
var LIB = HOME + '/current/libparkreel-trip-cards.so';
var COMMAND_PROVIDER = '/usr/lib/cinemo/libNmeCarPlay.so';
var COMMAND_SYMBOL = 'AirPlayReceiverSessionSendCommand';
var SYMBOLS = [
    '_ZNSsC1EPKcRKSaIcE', '_ZNSsC2EPKcRKSaIcE', '_ZNSsC1EPKcmRKSaIcE', '_ZNSsC2EPKcmRKSaIcE',
    '_ZNSs6assignEPKc', '_ZNSs6assignEPKcm',
    '_ZNSsC1ERKSs', '_ZNSsC2ERKSs', '_ZNSs6assignERKSs', '_ZNSsaSERKSs',
    '_ZNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEC1ERKS4_',
    '_ZNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEC2ERKS4_',
    '_ZNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEE6assignERKS4_',
    '_ZNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEaSERKS4_',
    '_ZNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEC1EPKcRKS3_',
    '_ZNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEC2EPKcRKS3_',
    '_ZNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEC1EPKcmRKS3_',
    '_ZNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEC2EPKcmRKS3_',
    '_ZNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEE6assignEPKc',
    '_ZNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEE6assignEPKcm',
    '_ZN9NmeStringC1EPKc', '_ZN9NmeStringC2EPKc'
];
function read(file) {
    if (fs.statSync(file).size > 64 * 1024 * 1024) throw Error('file exceeds probe limit');
    return fs.readFileSync(file);
}
function elf64(b) {
    return b.length >= 64 && b.readUInt32BE(0) === 0x7f454c46 && b[4] === 2 && b[5] === 1 && b.readUInt16LE(18) === 62;
}
// Read only undefined STT_FUNC entries, not incidental strings in a binary.
function dynamicSymbols(b, selected, defined) {
    if (!elf64(b)) throw Error('not Linux x86-64 ELF');
    function u64(o) {
        if (o + 8 > b.length || b.readUInt32LE(o + 4)) throw Error('ELF offset out of range');
        return b.readUInt32LE(o);
    }
    var off = u64(40), size = b.readUInt16LE(58), count = b.readUInt16LE(60), out = [];
    if (size < 64 || !count || off + count * size > b.length) throw Error('no usable dynamic symbol table');
    for (var i = 0; i < count; i++) {
        var sh = off + i * size;
        if (b.readUInt32LE(sh + 4) !== 11) continue;
        var at = u64(sh + 24), bytes = u64(sh + 32), stride = u64(sh + 56), link = b.readUInt32LE(sh + 40);
        if (stride < 24 || bytes % stride || at + bytes > b.length || link >= count) throw Error('bad dynamic symbol table');
        var str = off + link * size, strings = u64(str + 24), nstrings = u64(str + 32);
        if (b.readUInt32LE(str + 4) !== 3 || strings + nstrings > b.length) throw Error('bad dynamic string table');
        for (var p = at; p < at + bytes; p += stride) {
            if ((b.readUInt16LE(p + 6) !== 0) !== defined || (b[p + 4] & 15) !== 2) continue;
            // Only externally bindable functions; hidden/protected/local
            // implementations cannot be reliably preempted with LD_PRELOAD.
            if (defined && ((b[p + 4] >> 4) !== 1 && (b[p + 4] >> 4) !== 2 || (b[p + 5] & 3) !== 0)) continue;
            var name = b.readUInt32LE(p), end = b.indexOf(0, strings + name);
            if (name >= nstrings || end < strings || end >= strings + nstrings) throw Error('bad symbol name');
            var s = b.toString('ascii', strings + name, end);
            if (selected.indexOf(s) >= 0 && out.indexOf(s) < 0) out.push(s);
        }
    }
    return out;
}
function imports(b) { return dynamicSymbols(b, SYMBOLS, false); }
function commandProbe(file) {
    try {
        var b = read(file);
        if (dynamicSymbols(b, [COMMAND_SYMBOL], true).length !== 1)
            return {state:'unavailable', reason:'event command symbol hidden or absent; no firmware offsets guessed'};
        return {state:'awaiting_runtime_binding', reason:'public event command export found; actual interception requires vehicle test',
            sha256:require('crypto').createHash('sha256').update(b).digest('hex')};
    } catch (e) { return {state:'unavailable', reason:e.code || e.message}; }
}
// Profile derived from the complete vehicle export, not a firmware version guess.
function virtualProbe(target, file) {
    try {
        if (!dynamicSymbols(target, ['CinemoCreateCarPlay'], false).length)
            return {state:'unavailable', reason:'Cinemo factory import absent'};
        var b = read(file), sha = require('crypto').createHash('sha256').update(b).digest('hex');
        if (sha !== 'a4ead81b5c57b29e66079f12784d2ede363f220f99a836022112b05741e8508f')
            return {state:'unavailable', reason:'Cinemo virtual ABI not fingerprinted', sha256:sha};
        var e = locator.elf, located = locator.locate(target);
        if (!located.selfstart.ok) throw Error('requestStream unavailable');
        var im = new e.Image(target, e.parseElf(target)), fn = im.func(located.selfstart.requestStream);
        // The observed path obtains the virtual ShowUI entry at +0x58, passes
        // original this/URL/UUID, then calls it. Reject a different ABI.
        var code = target.slice(fn.off, fn.end);
        if (code.indexOf(Buffer.from('4c8b6858','hex')) < 0 ||
            code.indexOf(Buffer.from('4c89e7488b304c89f241ffd5','hex')) < 0)
            return {state:'unavailable', reason:'requestStream virtual call ABI differs'};
        return {state:'awaiting_runtime_binding', profile:'cinemo-22.28.3-7eaabb0f', sha256:sha,
            reason:'validated virtual ShowUI(this, URL, UUID); runtime checks build ID, text and vtable'};
    } catch(e) { return {state:'unavailable', reason:e.code || e.message}; }
}
// Match the exported build and both executable ranges; unrelated resolution or
// media-sink patches may change the full-file hash without changing this ABI.
function cruiseProbe(target, virtual) {
    if (virtual.state === 'unavailable') return {state:'unavailable'};
    try {
        var scope = requestScope(target), e = locator.elf;
        var im = new e.Image(target, e.parseElf(target));
        var expected = Buffer.from('807d50007428837d48027422488d05727d3c004889de4889efc7442408010000004883c01048890424e89f000000','hex');
        if (scope.buildId !== '5de62156575d737391ea42254e778a97dbbb51f8' ||
            scope.value !== '181810:1819c0:720424d3' || im.va(0x181743) !== 0x181743 ||
            !target.slice(0x181743,0x181771).equals(expected)) throw Error('callback ABI differs');
        return {state:'awaiting_runtime_binding', profile:'carplay-22.28.3-5de62156',
            reason:'event-driven missing-picture recovery; 10s cooldown, maximum 3 retries; live frames retained'};
    } catch(e) { return {state:'unavailable', reason:'cruising callback fingerprint differs; original callback retained'}; }
}
// Scope adaptation to the existing second-screen request function. Never
// rewrite repository/initialURL/suggested-scene strings merely because they
// happen to contain the same URL. Offsets are discovered, not firmware guesses.
function requestScope(b) {
    var result = locator.locate(b), e = locator.elf;
    if (!result.selfstart.ok) throw Error('second-screen requestStream not recognized: ' + result.selfstart.reason);
    var im = new e.Image(b, e.parseElf(b)), fn = im.func(result.selfstart.requestStream);
    if (!fn || fn.off !== result.selfstart.requestStream || fn.end <= fn.off || fn.end - fn.off > 65536)
        throw Error('requestStream bounds unavailable');
    var reloc = e.relocated(im, [['trip', fn.off, fn.end - fn.off]]);
    if (reloc.all || reloc.edits.length) throw Error('requestStream has runtime relocations');
    var start = im.va(fn.off), last = im.va(fn.end - 1);
    if (start === null || last === null || last - start !== fn.end - fn.off - 1)
        throw Error('requestStream crosses ELF segments');
    var hash = 2166136261;
    for (var i = fn.off; i < fn.end; i++) hash = Math.imul(hash ^ b[i], 16777619) >>> 0;
    return { value: start.toString(16) + ':' + (last + 1).toString(16) + ':' + hash.toString(16),
        buildId: result.buildId, bytes: fn.end - fn.off };
}
function words(s) {
    var out = [], part = '', quote = '', escaped = false;
    for (var i = 0; i < s.length; i++) {
        var c = s[i];
        if (escaped) { part += c; escaped = false; }
        else if (c === '\\') escaped = true;
        else if (quote) { if (c === quote) quote = ''; else part += c; }
        else if (c === '"' || c === "'") quote = c;
        else if (/\s/.test(c)) { if (part) out.push(part); part = ''; }
        else part += c;
    }
    if (escaped || quote) throw Error('unrecognized service environment quoting');
    if (part) out.push(part);
    return out;
}
function environment(show) {
    var props = {};
    show.split('\n').forEach(function (l) { var at = l.indexOf('='); if (at >= 0) props[l.slice(0, at)] = l.slice(at + 1); });
    if (typeof props.Environment !== 'string' || (typeof props.EnvironmentFiles !== 'string' && typeof props.EnvironmentFile !== 'string') ||
        !/path=\/usr\/bin\/carplay(?:\s|\s*;)/.test(props.ExecStart || '')) throw Error('cannot verify carplay service environment/entry');
    // Older MGU systemd exposes singular EnvironmentFile. Inspect both keys
    // when present so a second external file cannot escape validation.
    ['EnvironmentFiles', 'EnvironmentFile'].forEach(function (key) {
        var files = (props[key] || '').replace(/\s*\(ignore_errors=(?:yes|no)\)/g, '').trim();
        if (files && words(files).some(function (f) { return f !== ENV; })) throw Error('external environment file: preserving existing CarPlay setup');
    });
    var preload = words(props.Environment).filter(function (v) { return v.indexOf('LD_PRELOAD=') === 0; });
    if (preload.length > 1) throw Error('ambiguous LD_PRELOAD');
    var entries = preload.length ? preload[0].slice(11).split(/[:\s]+/).filter(Boolean) : [];
    if (entries.some(function (p) { return !/^[A-Za-z0-9_./+-]+$/.test(p); })) throw Error('unsupported preload path syntax');
    entries = entries.filter(function (p) { return p !== LIB; });
    entries.push(LIB);
    return '# Managed by ParkReel trip_cards.js; stock preload retained.\n' +
        'LD_PRELOAD="' + entries.join(' ') + '"\nPARKREEL_TRIP_CARDS=1\n';
}
function atomic(file, data) {
    var tmp = file + '.part-' + process.pid;
    try {
        fs.writeFileSync(tmp, data, { mode: 0o644, flag: 'wx' });
        fs.renameSync(tmp, file);
    } finally { try { fs.unlinkSync(tmp); } catch (e) {} }
}
function setup(which, opts) {
    var o = opts || {}, home = o.home || HOME, env = path.join(home, 'trip-cards.env');
    var state = { schema: 1, state: 'disabled', reason: 'disabled', phoneRenderingVerified: false };
    var stage = 'target_read', literal = null;
    // Never retain an old adapter configuration after a failed compatibility check.
    function remove() { try { fs.unlinkSync(env); } catch (e) { if (e.code !== 'ENOENT') throw e; } }
    try {
        if (which !== 'activate' || fs.existsSync(path.join(home, 'trip-cards.disabled'))) { remove(); }
        else {
            var target = read(o.target || '/usr/bin/carplay');
            stage = 'public_string_imports';
            var symbols = imports(target);
            var provider = o.commandProvider || COMMAND_PROVIDER, command = commandProbe(provider);
            var virtual = virtualProbe(target, provider);
            var cruise = cruiseProbe(target, virtual);
            // The repository may obtain the scene from a shared library or
            // assemble it at runtime. A literal in the main ELF is not an ABI
            // requirement. Runtime adaptation still requires an exact scene
            // match and a hash-validated requestStream caller.
            literal = target.indexOf(Buffer.from('maps:/car/instrumentcluster')) >= 0;
            if (!symbols.length && command.state === 'unavailable' && virtual.state === 'unavailable')
                throw Error('no supported string, command or virtual ShowUI boundary; original projection retained');
            stage = 'request_scope';
            var scope = requestScope(target);
            stage = 'adapter_library';
            var lib = read(o.lib || LIB);
            if (!elf64(lib) || lib.indexOf(Buffer.from('parkreel-trip-cards:')) < 0) throw Error('trip card adapter missing/invalid');
            stage = 'service_environment';
            var show = o.show !== undefined ? o.show : cp.execFileSync('systemctl',
                ['show', 'carplay.service', '--all', '-p', 'Environment', '-p', 'EnvironmentFiles', '-p', 'EnvironmentFile', '-p', 'ExecStart'],
                { encoding: 'utf8', timeout: 4000, maxBuffer: 128 * 1024 });
            var config = environment(show) + 'PARKREEL_TRIP_REQUEST=' + scope.value + '\n';
            if (command.state !== 'unavailable') {
                if (!/^\/[A-Za-z0-9_./+-]+$/.test(provider)) throw Error('unsupported command provider path');
                config += 'PARKREEL_TRIP_COMMAND_PROVIDER=' + provider + '\n';
            }
            if (virtual.state !== 'unavailable') config += 'PARKREEL_TRIP_VIRTUAL=' + virtual.profile + '\n';
            if (cruise.state !== 'unavailable') config += 'PARKREEL_TRIP_CRUISE=' + cruise.profile + '\n';
            stage = 'environment_write';
            atomic(env, config);
            state = { schema: 1, state: 'prepared_for_next_start', symbols: symbols, requestScope: scope,
                stage: 'awaiting_process_start', urlLiteralInExecutable: literal,
                commandBoundary: command, virtualBoundary: virtual, cruising: cruise,
                reason: 'request instrumentcluster ShowUI with showETA=yes; runtime binding and phone rendering require vehicle test', phoneRenderingVerified: false };
        }
    } catch (e) {
        state.state = 'unsupported'; state.reason = e.message; state.stage = stage;
        if (literal !== null) state.urlLiteralInExecutable = literal;
        try { remove(); } catch (cleanup) { state.reason += '; cleanup: ' + cleanup.message; }
    }
    try { atomic(path.join(home, 'trip-cards-setup.json'), JSON.stringify(state) + '\n'); } catch (e) {}
    return state;
}
function suspend(home) {
    var dir = home || HOME;
    var state = setup('deactivate', {home: dir});
    atomic(path.join(dir, 'trip-cards.disabled'), 'Disabled by CarPlay boot recovery; inspect before re-enabling.\n');
    return state;
}
module.exports = { cruiseProbe: cruiseProbe, virtualProbe: virtualProbe, requestScope: requestScope, commandProbe: commandProbe, suspend: suspend, setup: setup, imports: imports, environment: environment, symbols: SYMBOLS };
if (require.main === module) {
    var cmd = process.argv[2];
    if (cmd !== 'activate' && cmd !== 'deactivate') throw Error('usage: node trip_cards.js activate|deactivate');
    console.log(JSON.stringify(setup(cmd)));
}
