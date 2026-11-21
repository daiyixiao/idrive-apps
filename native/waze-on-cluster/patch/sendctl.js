// Send newline-delimited JSON to waze-on-cluster's control socket and print
// whatever it answers. Values are strings (its parser reads them as text):
//   node /tmp/sendctl.js '{"cmd":"speed","test":"68"}' '{"cmd":"limit","limit":"30"}'
'use strict';
var net = require('net');
var SOCK = process.env.WOC_CTL || '/dev/shm/waze-on-cluster/ctl.sock';
var lines = process.argv.slice(2);
if (!lines.length) { console.log('usage: sendctl.js <json> [json...]'); process.exit(1); }
var s = net.connect(SOCK, function () { s.write(lines.join('\n') + '\n'); });
s.on('data', function (d) { process.stdout.write(d.toString()); });
s.on('error', function (e) { console.log('ERR ' + e.message); process.exit(1); });
setTimeout(function () { try { s.end(); } catch (e) {} process.exit(0); }, 900);
