#!/usr/bin/env node
// gtoolkit-world-harness.mjs - the Glamorous Toolkit world in pharo-web.js + display-worker.js
//
// Runs the prepared web-gtoolkit image (manifest.images id 'gtoolkit') on the
// browser VM (pharo-web.js + pharo-web.wasm) in node with a memory framebuffer,
// verifying what 80-world-harness.sh checks for Morphic images adapted to
// Glamorous Toolkit's Bloc/Brick UI (where GtWorld auto-opens, Browse >
// Playground opens GT's Bloc Playground rather than Rubric StPlayground, and
// the desktop has GT's minimalist backdrop):
//
//   1. First frame 1024x768, opaque, > 100 colours;
//   2. Probe: OSWorldRenderer + OSWebDriver, FreeType fonts (Source Sans Pro,
//      Source Code Pro, glyphs for λ→), menubar with Browse & Glamorous Toolkit;
//   3. Auto-opened 'Glamorous Toolkit' (GtWorld) window paints multi-coloured
//      Sparta-Cairo content into PharoGToolkitMorphicForm;
//   4. Clicking Browse > Playground opens GT's Bloc Playground window;
//   5. Resize to 800x600 and 2x HiDPI (800x600 CSS / 1600x1200 device pixels);
//   6. Burst of 400 mouse moves merges cleanly in the ring;
//   7. Save request snapshots the image (HOST_IMAGE_SAVED, > 200 MB);
//   8. Zero stderr and zero engine/display errors.

import { createRequire } from 'node:module';
import fs from 'node:fs';
import path from 'node:path';
import zlib from 'node:zlib';
import { fileURLToPath } from 'node:url';

const require = createRequire(import.meta.url);
const here = path.dirname(fileURLToPath(import.meta.url));
const srcDir = path.join(here, '..', '..');
const webDir = path.resolve(process.argv[2] || 'build-wasm/web');
const web = name => path.join(srcDir, 'packaging', 'emscripten', 'web', name);
const Driver = require(web('vm-driver.js'));
const PharoDisplay = require(web('display-worker.js'));
const createPharoVM = require(path.join(webDir, 'pharo-web.js'));
const { HOST_IMAGE_SAVED } = Driver;
const manifest = JSON.parse(fs.readFileSync(path.join(webDir, 'manifest.json'), 'utf8'));
const wasmModule = new WebAssembly.Module(fs.readFileSync(path.join(webDir, 'pharo-web.wasm')));
const probeSource = fs.readFileSync(path.join(here, 'st', 'world-probe.st'));

const WIDTH = 1024, HEIGHT = 768;
const MOVE = 1, PRESS = 2, RELEASE = 3, SAVE = 11;
const ENGINE_ERRORS = /RuntimeError|RangeError|Aborted|unreachable|signature_mismatch|unsupported syscall|webDisplay\./;

const entry = (manifest.images || []).find(i => i.id === 'gtoolkit');
if (!entry || !entry.world) {
  console.log(`${webDir}/manifest.json has no world image gtoolkit`);
  process.exit(1);
}

function worldFiles() {
  const files = (manifest.libraries || []).map(name => ({ path: '/pharo/' + name, data: new Uint8Array(0) }));
  for (const f of entry.files) {
    const data = fs.readFileSync(path.join(webDir, f.url));
    files.push({ path: '/pharo/' + f.path, data: data[0] === 0x1f && data[1] === 0x8b ? zlib.gunzipSync(data) : data });
  }
  for (const p of manifest.st || []) files.push({ path: '/pharo/' + p, data: fs.readFileSync(path.join(webDir, p)) });
  files.push({ path: '/pharo/st/world-probe.st', data: probeSource });
  return files;
}

const now = () => performance.now();
const sleep = ms => new Promise(r => setTimeout(r, ms));
const center = b => [Math.round((b[0] + b[2]) / 2), Math.round((b[1] + b[3]) / 2)];
const menuItem = (p, label) => {
  for (const m of p.menus || []) {
    const i = m.items.find(x => x.label === label);
    if (i) return i;
  }
  return null;
};

const waiters = [];
const notify = () => { while (waiters.length) waiters.shift()(); };
const nextEvent = ms => new Promise(r => {
  let done = false;
  const wake = () => { if (!done) { done = true; clearTimeout(t); r(); } };
  const t = setTimeout(wake, ms);
  waiters.push(wake);
});

async function waitFor(what, pred, ms = 30000) {
  const t0 = now();
  for (;;) {
    const v = pred();
    if (v) return v;
    const left = ms - (now() - t0);
    if (left <= 0) throw new Error('timed out after ' + ms + ' ms waiting for ' + what);
    await nextEvent(Math.min(left, 100));
  }
}

let S = null;
let passes = 0, failures = 0;
function assert(cond, msg) { if (!cond) throw new Error(msg || 'assertion failed'); }

function page(kind, fields) {
  PharoDisplay.onMessage(Object.assign({ type: 'display', kind }, fields), S.drv);
}
const ts = () => Math.round(now()) | 0;
let mouse = { x: 0, y: 0, buttons: 0 };
function record(type, a = 0, c = 0, d = 0, mods = 0) {
  page('event', { event: [type, ts(), mouse.x, mouse.y, a, mods | (mouse.buttons << 8), c, d] });
}
function move(x, y) {
  mouse.x = x;
  mouse.y = y;
  record(MOVE);
}
async function click(x, y, button = 1) {
  move(x, y);
  mouse.buttons |= [0, 1, 2, 4][button];
  record(PRESS, button);
  await sleep(30);
  mouse.buttons &= ~[0, 1, 2, 4][button];
  record(RELEASE, button);
}

let lastProbe = null;
function readProbe() {
  try {
    const p = JSON.parse(S.drv.FS.readFile('/pharo/probe.json', { encoding: 'utf8' }));
    if (p && p.seq) lastProbe = p;
  } catch { /* being written */ }
  return lastProbe;
}
async function probe(what, pred, ms = 30000) {
  const after = (readProbe() || { seq: 0 }).seq;
  return waitFor(what, () => {
    const p = readProbe();
    return p && p.seq > after && pred(p) && p;
  }, ms);
}

async function startSession() {
  const s = { out: '', err: '', states: [], host: [], msgs: [], frames: [], exit: null, crash: null, diag: '' };
  const dec = { 1: new TextDecoder(), 2: new TextDecoder() };
  s.display = PharoDisplay.create({ width: WIDTH, height: HEIGHT }, m => {
    s.msgs.push(m);
    if (m.kind === 'frame') s.frames.push({ t: now(), frame: m.frame, width: m.width, height: m.height,
                                            rects: s.display.frame.rects });
    notify();
  });
  s.t0 = now();
  s.drv = await Driver.start(createPharoVM, {
    args: Driver.vmArgs('world', '/pharo/' + manifest.image).concat(['st', '/pharo/st/world-probe.st']),
    files: worldFiles(),
    wasmModule,
    config: { webDisplay: s.display },
    schedule: f => setImmediate(f),
    later: (f, ms) => setTimeout(f, ms),
    onOutput: (fd, bytes) => {
      const text = dec[fd].decode(bytes, { stream: true });
      s.out += text;
      if (fd === 2) s.err += text;
      notify();
    },
    onState: st => { s.states.push({ t: now(), st }); notify(); },
    onHost: (kind, text) => { s.host.push({ t: now(), kind, text }); notify(); },
    onExit: code => { s.exit = { code }; notify(); },
    onCrash: (message, stack, stacks) => { s.crash = { message, stack, stacks }; notify(); },
    onDiag: t => {
      s.diag += t;
      process.stderr.write('[diag] ' + t + (/\n$/.test(t) ? '' : '\n'));
    },
  });
  S = s;
  if (!s.drv) return s;
  s.display.handle({ kind: 'attach' }, s.drv);
  page('resize', { width: WIDTH, height: HEIGHT });
  s.drv.begin();
  return s;
}

async function check(name, fn) {
  try {
    await fn();
    passes++;
    console.log('ok - ' + name);
  } catch (e) {
    failures++;
    console.log('not ok - ' + name);
    console.log('  ' + (e && e.message ? e.message : String(e)));
  }
}

(async () => {
  console.log(`gtoolkit-world-harness: ${entry.id} (${entry.label})`);

  let started = false;
  await check('1 first frame 1024x768, opaque, multi-coloured', async () => {
    await startSession();
    assert(S.drv, 'start answered null: ' + JSON.stringify(S.crash));
    const first = await waitFor('a first frame', () => S.frames[0], 90000);
    assert(first.width === WIDTH && first.height === HEIGHT, `first frame ${first.width}x${first.height}`);
    const frame = S.display.frame;
    const px = new Uint32Array(frame.data.buffer, frame.data.byteOffset, WIDTH * HEIGHT);
    const counts = new Map();
    let opaque = true;
    for (const v of px) { counts.set(v, (counts.get(v) || 0) + 1); if (v >>> 24 !== 255) opaque = false; }
    assert(opaque, 'every pixel opaque');
    assert(counts.size > 100, `expected > 100 colours, got ${counts.size}`);
    console.log(`#   first frame in ${(first.t - S.t0).toFixed(0)} ms, ${counts.size} colours`);
    started = true;
  });
  if (!started) process.exit(1);

  let p;
  await check('2 probe: OSWebDriver, FreeType fonts (λ→), menubar with Browse and Glamorous Toolkit', async () => {
    p = await probe('World at 1024x768', q => q.world && q.world[0] === WIDTH && q.world[1] === HEIGHT);
    assert(p.renderer === 'OSWorldRenderer' && p.driver === 'OSWebDriver', `renderer=${p.renderer} driver=${p.driver}`);
    assert(p.menubar.some(i => i.label === 'Browse'), 'Browse in menubar');
    assert(p.menubar.some(i => i.label === 'Glamorous Toolkit'), 'Glamorous Toolkit in menubar');
    assert(p.fonts && p.fonts.default === 'FreeTypeFont' && p.fonts.family === 'Source Sans Pro', 'default font: ' + JSON.stringify(p.fonts));
    assert(p.glyphs === true && p.codeGlyphs === true, `glyphs=${p.glyphs} codeGlyphs=${p.codeGlyphs}`);
    assert(!p.error, p.error);
  });

  await check('3 PharoGToolkitWelcome auto-opens GtWorld and draws via Sparta-Cairo', async () => {
    const gtWin = q => (q.windows || []).find(w => w.label === 'Glamorous Toolkit');
    p = await probe('Glamorous Toolkit window', gtWin, 60000);
    const b = gtWin(p).bounds;
    const x0 = Math.max(0, b[0] + 10), y0 = Math.max(0, b[1] + 40);
    const x1 = Math.min(WIDTH, b[2] - 10), y1 = Math.min(HEIGHT, b[3] - 10);
    let colours = new Set(), light = 0, total = 0;
    for (const t0 = now(); now() - t0 < 30000; await sleep(400)) {
      const f = S.display.frame;
      colours = new Set(); light = 0; total = 0;
      for (let y = y0; y < y1; y += 2) for (let x = x0; x < x1; x += 2) {
        const i = (y * f.width + x) * 4;
        const r = f.data[i], g = f.data[i + 1], bl = f.data[i + 2];
        total++;
        if (r > 220 && g > 220 && bl > 220) light++;
        colours.add((r << 16) | (g << 8) | bl);
      }
      if (light > total / 2 && colours.size > 20) break;
    }
    assert(light > total / 2 && colours.size > 20, `GtWorld interior: ${light}/${total} light, ${colours.size} colours`);
    console.log(`#   GtWorld ${b}: ${light}/${total} light, ${colours.size} colours`);
  });

  await check('4 Browse > Playground opens Glamorous Toolkit Playground window', async () => {
    const browse = p.menubar.find(i => i.label === 'Browse');
    await click(...center(browse.bounds));
    p = await probe('Browse menu', q => menuItem(q, 'Playground'));
    await click(...center(menuItem(p, 'Playground').bounds));
    p = await probe('Playground window', q => (q.windows || []).some(w => w.label === 'Playground') && q.menus.length === 0, 45000);
  });

  await check('5 resize to 800x600 and 2x HiDPI (1600x1200)', async () => {
    const t1 = now();
    page('resize', { width: 800, height: 600 });
    await waitFor('800x600 frame', () => S.frames.find(f => f.t > t1 && f.width === 800 && f.height === 600));
    p = await probe('World 800x600', q => q.world[0] === 800 && q.world[1] === 600);
    const t2 = now();
    page('resize', { width: 800, height: 600, pixelWidth: 1600, pixelHeight: 1200 });
    await waitFor('1600x1200 frame', () => S.frames.find(f => f.t > t2 && f.width === 1600 && f.height === 1200));
    p = await probe('HiDPI display 1600x1200', q => q.world[0] === 800 && q.display && q.display[0] === 1600);
    const t3 = now();
    page('resize', { width: WIDTH, height: HEIGHT });
    await waitFor('1024x768 frame', () => S.frames.find(f => f.t > t3 && f.width === WIDTH && f.height === HEIGHT));
    p = await probe('World 1024x768 again', q => q.world[0] === WIDTH && q.world[1] === HEIGHT);
  });

  await check('6 burst of 400 mouse moves merges cleanly', async () => {
    for (let i = 0; i < 400; i++) move(100 + i, 200 + (i % 50));
    p = await probe('hand at (499, 249)', q => q.hand[0] === 499 && q.hand[1] === 249);
    assert(S.display.backlog === 0, 'backlog cleared');
  });

  await check('7 save request snapshots the image (HOST_IMAGE_SAVED)', async () => {
    const before = S.host.length;
    record(SAVE);
    const saved = await waitFor('HOST_IMAGE_SAVED', () => S.host.slice(before).find(h => h.kind === HOST_IMAGE_SAVED), 120000);
    assert(saved.text === '/pharo/Pharo.image', 'saved path: ' + saved.text);
    const size = S.drv.FS.stat('/pharo/Pharo.image').size;
    assert(size > 200e6, `expected > 200 MB image, got ${size}`);
  });

  await check('8 zero stderr and zero engine/display errors', async () => {
    assert(!S.err, 'stderr: ' + JSON.stringify(S.err.slice(0, 600)));
    const bad = S.diag.split('\n').filter(line => ENGINE_ERRORS.test(line));
    assert(!bad.length, 'diag: ' + bad.slice(0, 5).join(' | '));
    assert(!S.exit && !S.crash, 'VM still running');
  });

  console.log(`# ${passes + failures} cases, ${passes} passed, ${failures} failed`);
  process.exit(failures ? 1 : 0);
})();
