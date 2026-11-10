// SPDX-License-Identifier: GPL-3.0-or-later
// Pull clusterMask() out of the debug console and dump it on a grid, so the
// JS copy can be diffed against the shader model in tools/shape_probe.py.
// Anything printed here that differs from the Python side means the console
// is drawing a silhouette the car will not draw.
const fs = require('fs');
const path = require('path');

const html = fs.readFileSync(
  path.join(__dirname, '..', 'docs', 'fullview', 'G08-debug-console.html'), 'utf8');

function grab(name) {
  const at = html.indexOf('function ' + name + '(');
  if (at < 0) throw new Error('no function ' + name);
  let i = html.indexOf('{', at), depth = 0;
  for (; i < html.length; i++) {
    if (html[i] === '{') depth++;
    else if (html[i] === '}' && --depth === 0) break;
  }
  return html.slice(at, i + 1);
}

const src = grab('clampArch') + '\n' + grab('clusterMask');
const build = new Function('clamp', src + '\nreturn {clusterMask, clampArch};');
const clamp = (v, a, b) => Math.min(b, Math.max(a, v));
const { clusterMask } = build(clamp);

const HW = 794, HH = 312, R = 272, A = 40;
const c = { trx: R, try: R, brx: R, bry: R };

const out = [];
for (let px = -800; px <= 800; px += 25) {
  for (let py = -330; py <= 0; py += 10) {
    out.push(px + ',' + py + ',' + clusterMask(px, py, HW, HH, c, A).toFixed(6));
  }
}
// the join and the apex, where a mismatch would show
for (const px of [0, 100, 260, 400, 480, 520, 530, 545, 560, 563, 564, 600, 700, 794]) {
  for (const py of [-312, -300, -280, -272, -270, -260, -200, -100, 0]) {
    out.push(px + ',' + py + ',' + clusterMask(px, py, HW, HH, c, A).toFixed(6));
  }
}
console.log(out.join('\n'));
