'use strict';
// Run the on-console hub patcher (built natively as out/hubpatch_test) on every hub
// dump that has a map in tools/fidmaps, and compare with the PC tools: same
// functions as the map, same module ids as out/deltas/deltas.h, and a delta
// byte-identical to out/deltas/<map>.delta.
//   node tools/tests/hubpatch_test.js [dumps dir] [test binary]
const fs = require('fs');
const path = require('path');
const crypto = require('crypto');
const { execFileSync } = require('child_process');

const ROOT = path.join(__dirname, '..', '..');
const [DUMPS = path.join(ROOT, 'dumps'), BIN = path.join(ROOT, 'out', 'hubpatch_test')] = process.argv.slice(2);
const sha1 = b => crypto.createHash('sha1').update(b).digest('hex');
const dumpBySha = new Map();
for (const f of fs.readdirSync(DUMPS)) if (f.endsWith('.hbc')) dumpBySha.set(sha1(fs.readFileSync(path.join(DUMPS, f))), path.join(DUMPS, f));

const deltasH = fs.readFileSync(path.join(ROOT, 'out', 'deltas', 'deltas.h'), 'utf8');
const modsOf = {};
for (const m of deltasH.matchAll(/\/\* (\S+\.delta) \*\//g)) modsOf[m[1]] = null;
const names = Object.keys(modsOf);
[...deltasH.matchAll(/wh_delta_(\d+)_end, "([^"]*)" \}/g)].forEach(m => { modsOf[names[+m[1]]] = m[2]; });

// The test binary is a Linux build; on Windows run it through WSL.
const wslPath = p => path.resolve(p).replace(/^([A-Za-z]):/, (_, d) => `/mnt/${d.toLowerCase()}`).replace(/\\/g, '/');
const run = args => process.platform === 'win32'
  ? execFileSync('wsl', ['-e', wslPath(BIN), ...args.map(wslPath)], { encoding: 'utf8', stdio: ['ignore', 'pipe', 'pipe'] })
  : execFileSync(BIN, args, { encoding: 'utf8', stdio: ['ignore', 'pipe', 'pipe'] });

let bad = 0;
for (const f of fs.readdirSync(path.join(ROOT, 'tools', 'fidmaps')).filter(f => f.endsWith('.json')).sort()) {
  const map = JSON.parse(fs.readFileSync(path.join(ROOT, 'tools', 'fidmaps', f), 'utf8'));
  const hub = dumpBySha.get(map.source_sha1);
  if (!hub) { console.log(`${f}: no dump, skipped`); continue; }
  const delta = path.join(ROOT, 'out', 'deltas', f.replace(/\.json$/, '.delta'));
  let out;
  try { out = run([hub, delta]); }
  catch (e) { console.log(`${f}: FAIL ${e.stdout || ''}${e.stderr || ''}`); bad++; continue; }
  const r = JSON.parse(out);
  const errs = [];
  map.targets.forEach((t, i) => { if (r.fids[i] !== t.fid) errs.push(`${t.name} F${r.fids[i]} != map F${t.fid}`); });
  if (r.hubmods !== modsOf[path.basename(delta)]) errs.push(`modules ${r.hubmods} != ${modsOf[path.basename(delta)]}`);
  if (r.same !== 1) errs.push(`delta differs (${r.dlen} bytes)`);
  console.log(`${f}: ${errs.length ? 'FAIL ' + errs.join('; ') : `ok (delta ${r.dlen} bytes, identical)`}`);
  bad += errs.length ? 1 : 0;
}
console.log(bad ? `${bad} FAILED` : 'ALL OK');
process.exit(bad ? 1 : 0);
