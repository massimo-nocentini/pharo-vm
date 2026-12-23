// world.spec.mjs - browser test of the world page (build-wasm/web/world.html)
//
// usage: node world.spec.mjs WEB_DIR
//
// A plain node script, run by `make wasm-check-browser' and never a build
// dependency.  tests/wasm/lib/pw.mjs serves WEB_DIR (no COOP/COEP headers)
// and drives the page in each browser named by BROWSERS (default
// "chromium"); see there for PLAYWRIGHT_MODULE and SHOTS, which saves light
// and dark screenshots at 1280 and 360 px.  Each browser gets a context of
// its own, so its IndexedDB starts empty.  WEB_DIR must have the world
// image (manifest.json world: true).
//
// The world boots with tests/wasm/st/world-probe.st as well: the spec serves
// a vm-driver.js that adds it to the arguments and the files of the world.
// The probe writes /pharo/probe.json, which the spec reads through the
// page's PharoWorld.readFile, so it knows where the menus and windows are,
// what the Playground says and whether a debugger opened; the pixels of the
// canvas say that the world was painted, and the probe which fonts draw it:
// those of manifest.fonts, FreeType (with glyphs for a lambda and an arrow)
// or bitmap fonts, in the world image and in a stock image prepared by the
// page.  With cairo (manifest.json lists libcairo.so.2 in its libraries),
// the probe opens the windows that draw with Athens on request, when the
// spec writes their name into /pharo/probe-scene.txt: an Inspector on a
// Roassal canvas, whose Canvas view must show the canvas's green box, Code
// Changes (Epicea, whose graph Hiedra draws) and, on Pharo 12, the color
// picker, each without a morph that failed to draw, an Inspector that says
// 'Error while creating the inspector', or a debugger.  The spec drives the
// page with real pointer and keyboard events,
// and prints the cold first-frame (a first visit: nothing cached, an empty
// IndexedDB) and keystroke-to-canvas latencies.  An init script keeps the
// input records that world.js posts to the worker, for the checks of the
// wheel, the focus and the buttons, and the states of the status pill, the
// overlay and the notice.  Exits with status 1 if any check fails, the page
// logs an error, or a worker warns of an engine error or an exception of the
// display (what the emscripten runtime says goes to the console as
// warnings).
//
// Open is checked with the stock image of the build (WASM_DIR/image/stock),
// zipped by tests/wasm/lib/zip.mjs in a directory as files.pharo.org does,
// with a line added to its .sources (a .sources of its own): the page must
// prepare it for the world, then boot it, also from the image saved in
// this browser.  Then the world image of the Download check is dropped on
// the page, which boots it at once.  Each becomes a slot of its own, and
// Open asks first only when the world has input that is not saved.
//
// The images (vm-storage.js slots, images.js): a first visit to a site of
// several images (manifest.images) shows the launcher, which Escape (three
// times) does not close and where Enter starts the default image (gotoWorld gives the
// other first visits that image, ?fresh=); every other image of the
// catalog starts fresh and paints; the first Save makes a slot, which the
// URL (?slot=) and the link to the Console say; Images lists the slots,
// Save as makes another, which an Open of Images leaves for the first,
// Rename renames, Delete deletes, the focus staying in the dialog; a file written into /pharo is kept with
// the image (the tree) across a Save and a reload, and so is a .gitconfig in
// the home, /pharo/home, which is the HOME of the world (the probe says it)
// before and after.  Settings (git-proxy.js)
// on the world page: the site's default (pw.mjs serves a dead local one),
// None, which a reload keeps, and a proxy of the user's, given to the VM;
// the "git" messages of the worker give the note of the public proxy once,
// and say why a request failed.

import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { run, decodePNG, dropFiles } from './lib/pw.mjs';
import { imageZip } from './lib/zip.mjs';

const here = path.dirname(fileURLToPath(import.meta.url));
const scratch = process.env.TEST_DIR || os.tmpdir();
fs.mkdirSync(scratch, { recursive: true });
const tmp = fs.mkdtempSync(path.join(scratch, 'world-spec-'));
process.on('exit', () => fs.rmSync(tmp, { recursive: true, force: true }));
const probeSource = fs.readFileSync(path.join(here, 'st', 'world-probe.st'), 'utf8');
// appended to vm-driver.js: the world boots with the probe
const probePatch = `
;(function () {
  // world.spec.mjs: boot the world with tests/wasm/st/world-probe.st
  var D = self.PharoVMDriver, start = D.start, vmArgs = D.vmArgs, probe = ${JSON.stringify(probeSource)};
  D.vmArgs = function (mode, image) {
    var args = vmArgs(mode, image);
    return mode === 'world' ? args.concat(['st', '/pharo/st/world-probe.st']) : args;
  };
  D.start = function (create, o) {
    o.files = (o.files || []).concat([{ path: '/pharo/st/world-probe.st', data: probe }]);
    return start(create, o);
  };
})();
`;

// What the warnings of the workers must not say
const ENGINE_ERRORS = /RuntimeError|RangeError|Aborted|unreachable|signature_mismatch|unsupported syscall|webDisplay\./;
// The record types of OSWebDriver
const PRESS = 2, RELEASE = 3, WHEEL = 4, KEY_DOWN = 5, KEY_UP = 6, FOCUS = 9;

// The stock image of the build, zipped as files.pharo.org does, with a
// .sources of its own; written once
const SOURCES_TAIL = '\r"world.spec.mjs: a .sources of its own"\r';
let stockZip = null;
function zipStock(webDir) {
  if (stockZip) return stockZip;
  const stock = path.join(webDir, '..', 'image', 'stock');
  const sources = fs.readdirSync(stock).find(f => f.endsWith('.sources'));
  stockZip = { path: path.join(tmp, 'stock12.zip'), name: 'Pharo12.0-SNAPSHOT-64bit-world.image',
               ownSize: fs.statSync(path.join(stock, sources)).size + SOURCES_TAIL.length };
  fs.writeFileSync(stockZip.path, imageZip(stock, { base: 'Pharo12.0-SNAPSHOT-64bit-world', folder: 'world', sourcesTail: SOURCES_TAIL }));
  return stockZip;
}

// What the probe says of the fonts that draw the world, against those of
// the build (manifest.fonts): '' when they are those, else what differs
function wrongFonts(p, fonts) {
  const freetype = fonts === 'freetype', wrong = [];
  if (!p.fonts) return 'the probe says no fonts';
  for (const which of ['default', 'code', 'menu', 'windowTitle', 'menubar']) {
    const cls = p.fonts[which];
    if (freetype ? cls !== 'FreeTypeFont' : !cls || cls === 'FreeTypeFont') wrong.push(which + ' ' + cls);
  }
  // (an image with a fonts.st family set — ModernBluecurveFonts ('Luxi Sans' + 'Noto Sans Mono') in the batteries image, or NotoSansFonts / GoogleSans / GoogleSansFonts — keeps it; the others have the stock fonts)
  const sets = p.fonts.sets || [];
  const activeSet = ('inUse' in p.fonts) ? p.fonts.inUse
    : (sets.includes('NotoSansFonts') ? 'NotoSansFonts'
    : (sets.includes('GoogleSans') ? 'GoogleSans'
    : (sets.includes('GoogleSansFonts') ? 'GoogleSansFonts' : null)));
  const familyBySet = {
    GoogleSans: ['Google Sans', 'Google Sans Code'],
    GoogleSansFonts: ['Google Sans Flex', 'Google Sans Code'],
    GoogleSansFlexFonts: ['Google Sans Flex', 'Google Sans Code'],
    NotoSansFonts: ['Noto Sans', 'Noto Sans Mono'],
    NotoFonts: ['Noto Sans', 'Noto Sans Mono'],
    ModernBluecurveFonts: ['Luxi Sans', 'Noto Sans Mono'],
    LuxiSansFonts: ['Luxi Sans', 'Luxi Mono'],
    LuxiFonts: ['Luxi Sans', 'Luxi Mono'],
  };
  const expected = familyBySet[activeSet] || null;
  const expectedUi = expected ? expected[0] : 'Source Sans Pro';
  if (freetype && p.fonts.family !== expectedUi) wrong.push('family ' + p.fonts.family);
  if (freetype && expected && p.fonts.codeFamily !== expected[1]) wrong.push('code family ' + p.fonts.codeFamily);
  // (Luxi has no \u03bb)
  if (freetype && p.latinGlyphs !== true) wrong.push('glyphs for \u00e9\u2026 ' + p.latinGlyphs);
  if (p.glyphs !== (freetype && !/^Luxi/.test(expectedUi))) wrong.push('glyphs for \u03bb\u2026 ' + p.glyphs);
  return wrong.length ? `not the ${fonts} fonts of the build: ${wrong.join(', ')}` : '';
}
// The fonts that a preparation sets up, as world.js names them
const fontsNamed = fonts => fonts === 'freetype' ? 'FreeType' : 'bitmap';

const median = a => { const s = a.slice().sort((x, y) => x - y); return s.length ? s[Math.floor((s.length - 1) / 2)] : NaN; };
const center = b => [(b[0] + b[2]) / 2, (b[1] + b[3]) / 2];
const inside = (p, b) => p[0] >= b[0] && p[0] < b[2] && p[1] >= b[1] && p[1] < b[3];

await run(async t => {
  const { page, check, assert, manifest } = t;
  if (!manifest.world) throw new Error(t.webDir + '/manifest.json has no world image (world: false)');
  // The catalog of the site: on a first visit to a site of several, the
  // launcher shows, so gotoWorld names the default image (?fresh=), unless
  // told the choice ({slot} or {fresh}) or that the launcher is wanted (null)
  const catalog = manifest.images && manifest.images.length ? manifest.images : [{ id: manifest.imageId || 'default', default: true }];
  const defaultId = catalog.find(e => e.default).id;
  // (the launcher's own default, which may be another: WASM_WORLD_DEFAULT.  The other checks start the
  // default image of the site, which is smaller: Chromium closes on a drop of a much larger one, whose
  // bytes go through one message of DevTools, dropFiles)
  const worldId = manifest.worldImageId || defaultId;
  const multi = catalog.length >= 2;
  const worldUrl = choice => t.base + 'world.html' +
    (choice === null ? '' : choice && choice.slot ? '?slot=' + choice.slot : choice && choice.fresh ? '?fresh=' + choice.fresh
     : multi ? '?fresh=' + defaultId : '');
  const gotoWorld = (pg, choice) => pg.goto(worldUrl(choice));
  // the slots saved in this browser, as vm-storage.js lists them, and the
  // image of the page
  const slotsOf = (pg = page) => pg.evaluate(() => PharoStorage.open().list());
  const choice = (pg = page) => pg.evaluate(() => window.PharoWorld.choice);
  const imageUrl = '/' + manifest.files.find(f => f.path === manifest.image).url;
  const siteSources = manifest.files.find(f => f.path.endsWith('.sources'));
  const sourcesUrl = '/' + siteSources.url;

  const withProbe = async route => {
    const body = fs.readFileSync(path.join(t.webDir, 'vm-driver.js'), 'utf8');
    route.fulfill({ contentType: 'text/javascript', body: body + probePatch });
  };
  await t.context.route('**/vm-driver.js*', withProbe);

  // world.js logs a crash of the VM, with the Smalltalk stacks, as a warning
  page.on('console', m => {
    if (/^pharo: /.test(m.text())) console.log('  # the VM crashed: ' + m.text().split('\n').slice(0, 12).join('\n  #   '));
  });
  // vm-worker.js passes on what the runtime says (onDiag) as warnings
  const diag = [];
  page.on('worker', w => w.on('console', m => { if (ENGINE_ERRORS.test(m.text())) diag.push(m.text()); }));

  // The input records that world.js posts, and the worker it posts them to,
  // with what it tells it of the git proxy; and the states of the pill, the
  // texts of the overlay and of the notice
  await page.addInitScript(() => {
    const post = Worker.prototype.postMessage;
    window.__records = [];
    window.__gitPosts = [];
    Worker.prototype.postMessage = function (m, transfer) {
      window.__worker = this;
      if (m && m.type === 'display' && m.kind === 'event') window.__records.push(m.event);
      if (m && (m.type === 'init' || m.type === 'gitProxy')) window.__gitPosts.push([m.type, m.gitProxy]);
      return post.call(this, m, transfer);
    };
    window.__log = { states: [], overlays: [], notices: [] };
    document.addEventListener('DOMContentLoaded', () => {
      const watch = (id, f, log) => new MutationObserver(() => log.push(f(document.getElementById(id))))
        .observe(document.getElementById(id), { attributes: true, childList: true, characterData: true, subtree: true });
      watch('status', e => e.dataset.state, window.__log.states);
      watch('overlay-text', e => e.textContent, window.__log.overlays);
      watch('notice-text', e => e.textContent, window.__log.notices);
    });
  });
  const clearLog = () => page.evaluate(() => { for (const k in window.__log) window.__log[k].length = 0; });
  const log = () => page.evaluate(() => window.__log);
  // the dialogs of f, answered with accept
  async function accepting(f) {
    const dialogs = [];
    const dialog = d => { dialogs.push(d.message() || d.type()); d.accept(); };
    page.on('dialog', dialog);
    try { await f(); } finally { page.off('dialog', dialog); }
    return dialogs;
  }
  const noticeSays = (re, timeout = 30000) =>
    page.waitForFunction(src => !document.getElementById('notice').hidden &&
                         new RegExp(src).test(document.getElementById('notice-text').textContent), re.source, { timeout });
  const records = () => page.evaluate(() => window.__records.splice(0));
  // the records of these types, as [type, a, mods & 0xFF, buttons, c, d]
  const kinds = (list, ...types) => list.filter(r => types.includes(r[0])).map(r => [r[0], r[4], r[5] & 0xff, r[5] >> 8, r[6], r[7]]);
  const sinkFocused = () => page.evaluate(() => document.activeElement === document.getElementById('sink'));
  // what the page does with a beforeunload, here a synthetic one
  const asksBeforeUnload = () => page.evaluate(() => {
    const e = new Event('beforeunload', { cancelable: true });
    dispatchEvent(e);
    return e.defaultPrevented;
  });

  const stats = () => page.evaluate(() => window.PharoWorld.stats);
  const waitState = (st, timeout = 30000) =>
    page.waitForFunction(s => window.PharoWorld && window.PharoWorld.state === s, st, { timeout });
  const frames = () => page.evaluate(() => window.PharoWorld.stats.frames);
  const canvasBox = () => page.locator('#world').boundingBox();
  const shoot = async () => decodePNG(await page.locator('#world').screenshot());
  // the canvas's pixels in a rectangle of the world, as a string of RGBA
  const region = (shot, b) => {
    const parts = [];
    for (let y = Math.max(0, b[1]); y < Math.min(shot.height, b[3]); y++)
      parts.push(shot.data.subarray((y * shot.width + Math.max(0, b[0])) * 4, (y * shot.width + Math.min(shot.width, b[2])) * 4).toString('hex'));
    return parts.join('');
  };

  // The probe written after the call that pred accepts, on the page pg
  async function probeOn(pg, what, pred, timeout = 30000) {
    const t0 = Date.now();
    let first = null, last = null;
    for (;;) {
      let p = null;
      try {
        p = JSON.parse(await pg.evaluate(() => window.PharoWorld.readFile('/pharo/probe.json')
          .then(d => new TextDecoder().decode(d))));
      } catch (e) { /* not yet, or being written */ }
      if (p && p.seq) {
        if (first === null) first = p.seq;
        last = p;
        if (p.seq > first && pred(p)) return p;
      }
      if (Date.now() - t0 > timeout) {
        const shown = await pg.evaluate(() => [document.getElementById('status-text').textContent,
                                                 document.getElementById('notice-text').textContent]);
        throw new Error('timed out after ' + timeout + ' ms waiting for ' + what + '; the page says ' + JSON.stringify(shown) +
                        '; probe: ' + JSON.stringify(last).slice(0, 1200));
      }
      await pg.waitForTimeout(100);
    }
  }
  const probe = (what, pred, timeout) => probeOn(page, what, pred, timeout);
  // A click at a point of the world
  async function click(p, button = 'left') {
    const box = await canvasBox();
    await page.mouse.click(box.x + p[0], box.y + p[1], { button, delay: 30 });
  }
  const menuItem = (p, label) => {
    for (const m of p.menus) for (const i of m.items) if (i.label === label) return i;
    return null;
  };
  // How many pixels of the colour rgb ([r, g, b]) a screenshot has in a
  // rectangle of the world
  function pixelsOf(shot, b, rgb) {
    let n = 0;
    for (let y = Math.max(0, b[1]); y < Math.min(shot.height, b[3]); y++)
      for (let x = Math.max(0, b[0]); x < Math.min(shot.width, b[2]); x++) {
        const i = (y * shot.width + x) * 4;
        if (shot.data[i] === rgb[0] && shot.data[i + 1] === rgb[1] && shot.data[i + 2] === rgb[2]) n++;
      }
    return n;
  }
  // What is wrong with the windows that a scene of the probe opened, or ''
  function sceneWrong(p) {
    const wrong = [];
    if (p.scene.error) wrong.push('it raised ' + p.scene.error);
    if (p.debugger) wrong.push('a debugger opened');
    for (const w of p.scene.windows) {
      if (w.error) wrong.push(`${w.label}: the probe raised ${w.error}`);
      if (w.inspectorError) wrong.push(`${w.label}: 'Error while creating the inspector'`);
      if (w.failing && w.failing.length) wrong.push(`${w.label}: morphs that failed to draw: ${w.failing.join(' ')}`);
    }
    return wrong.join('; ');
  }
  // A point of the desktop, right of every window
  const desktop = p => {
    const x = p.world[0] - 30, y = Math.round(p.world[1] / 2);
    assert(!p.windows.some(w => inside([x, y], w.bounds)), 'a free point of the desktop');
    return [x, y];
  };
  // A paste, as a browser makes it: Ctrl+V, then the paste event with the
  // text, here 100 ms later, so that the world runs in between: the page
  // must hold the key back until the text went.  (Firefox hides the data
  // of a DataTransfer given to a synthetic event, not of one the event has.)
  const paste = text => page.evaluate(async text => {
    const sink = document.getElementById('sink');
    const key = type => sink.dispatchEvent(new KeyboardEvent(type, { key: 'v', code: 'KeyV', ctrlKey: true, bubbles: true, cancelable: true }));
    key('keydown');
    await new Promise(r => setTimeout(r, 100));
    const data = new DataTransfer(), event = new ClipboardEvent('paste', { bubbles: true, cancelable: true });
    data.setData('text/plain', text);
    Object.defineProperty(event, 'clipboardData', { value: data });
    sink.dispatchEvent(event);
    key('keyup');
  }, text);

  // Browse > Playground: a new Playground, in front
  async function openPlayground() {
    p = await probe('the world', p => p.menubar.length);
    const n = p.windows.filter(w => w.label === 'Playground').length;
    // Pharo 15 under Firefox sometimes ignores the first click after the
    // focus checks above, which leave pressed buttons and Shift released by
    // the page: click again, at most twice, and say so
    for (let tries = 1; ; tries++) {
      await click(center(p.menubar.find(i => i.label === 'Browse').bounds));
      try {
        p = await probe('the Browse menu', p => menuItem(p, 'Playground'), tries < 3 ? 5000 : 30000);
        break;
      } catch (e) {
        if (tries === 3) throw e;
        console.log(`  # the Browse menu did not open after click ${tries}: click again`);
      }
    }
    await click(center(menuItem(p, 'Playground').bounds));
    p = await probe('a new Playground', p => p.playground && p.menus.length === 0 &&
                    p.windows.filter(w => w.label === 'Playground').length > n);
  }
  // Ctrl+D on code pasted into the Playground in front
  async function doIt(code) {
    await click(center(p.playground.bounds));
    await page.keyboard.press('Control+a');
    await paste(code);
    p = await probe('the Playground saying ' + code, p => p.playground.text === code);
    await page.keyboard.press('Control+d');
  }

  let p, t0;
  await check('the page loads, without cross-origin isolation or SharedArrayBuffer', async () => {
    t0 = Date.now();
    await gotoWorld(page);
    assert(await page.title() === 'Pharo World', 'title ' + await page.title());
    const [isolated, sab] = await page.evaluate(() => [self.crossOriginIsolated, typeof SharedArrayBuffer]);
    assert(isolated === false && sab === 'undefined', `crossOriginIsolated ${isolated}, SharedArrayBuffer ${sab}`);
  });

  await check('the world paints within 60 s', async () => {
    await page.waitForFunction(() => window.PharoWorld.stats.frames > 0, null, { timeout: 60000 });
    const s = await stats();
    console.log(`  # cold first frame ${s.firstFrameAt.toFixed(0)} ms after the navigation (${Date.now() - t0} ms here; ` +
                `nothing cached, an empty IndexedDB, ${manifest.fonts} fonts)`);
    await waitState('running');
    assert(await page.isHidden('#overlay'), 'the loading card is gone');
    assert(/^Pharo - /.test(await page.title()), 'the title of the image: ' + await page.title());
    const box = await canvasBox();
    assert(String(s.firstFrameSize) === [Math.round(box.width), Math.round(box.height)].join(','),
           `the first frame ${s.firstFrameSize} has the size of the canvas ${box.width}x${box.height}`);
    const shot = await shoot(), counts = new Map();
    for (let i = 0; i < shot.data.length; i += 4) {
      const k = shot.data.readUInt32LE(i);
      counts.set(k, (counts.get(k) || 0) + 1);
    }
    const top = Math.max(...counts.values()) / (shot.width * shot.height);
    assert(counts.size > 64 && top < 0.9, `a non-uniform canvas: ${counts.size} colours, the commonest ${(100 * top).toFixed(1)}%`);
  });

  await check('the world has the size of the canvas, one pixel per CSS pixel', async () => {
    const box = await canvasBox();
    p = await probe('a World of the canvas size', p => p.world[0] === Math.round(box.width) && p.world[1] === Math.round(box.height));
    assert(p.driver === 'OSWebDriver', 'driver ' + p.driver);
    const bitmap = await page.$eval('#world', c => [c.width, c.height]);
    assert(bitmap[0] === p.world[0] && bitmap[1] === p.world[1], 'the canvas bitmap ' + bitmap);
  });

  await check(`the world draws its text with the fonts of the build: ${manifest.fonts === 'freetype' ? 'FreeType, which has glyphs for \u03bb\u2192' : 'bitmap fonts'}`, async () => {
    assert(manifest.fonts === 'freetype' || manifest.fonts === 'bitmap', 'manifest.fonts ' + manifest.fonts);
    p = await probe('the fonts of the world', p => p.fonts);
    const wrong = wrongFonts(p, manifest.fonts);
    assert(!wrong, wrong);
  });

  await check('a right click on the desktop opens the world menu; Escape closes it', async () => {
    const at = desktop(p), before = await shoot();
    await click(at, 'right');
    try {
      p = await probe('the world menu', p => p.menus.length > 0);
      const items = p.menus[0].items.map(i => i.bounds);
      const bounds = items.reduce((b, i) => [Math.min(b[0], i[0]), Math.min(b[1], i[1]), Math.max(b[2], i[2]), Math.max(b[3], i[3])]);
      // the probe runs every 100 ms, so the frames of the menu came by now
      await page.waitForTimeout(200);
      assert(region(await shoot(), bounds) !== region(before, bounds), 'the canvas shows the menu at ' + bounds);
    } finally {
      await page.keyboard.press('Escape');
    }
    p = await probe('the menu closed', p => p.menus.length === 0);
  });

  await check('the wheel sends notches, positive away from the user, where the pointer is', async () => {
    const at = desktop(p), box = await canvasBox();
    await page.mouse.move(box.x + at[0], box.y + at[1]);
    await records();
    await page.mouse.wheel(0, 120);
    await page.waitForFunction(() => window.__records.some(r => r[0] === 4));
    const wheel = (await records()).filter(r => r[0] === WHEEL);
    assert(wheel.length === 1 && Math.abs(wheel[0][2] - at[0]) <= 1 && Math.abs(wheel[0][3] - at[1]) <= 1 &&
           wheel[0][6] === 0 && wheel[0][7] === -3, 'one record [4, t, x, y, 0, mods, 0, -3]: ' + JSON.stringify(wheel));
  });

  await check('a second button pressed while one is held keeps the focus, and both are pressed and released', async () => {
    const at = desktop(p), box = await canvasBox();
    await page.mouse.move(box.x + at[0], box.y + at[1]);
    assert(await sinkFocused(), 'the sink has the focus');
    await records();
    await page.mouse.down({ button: 'left' });
    await page.waitForTimeout(50);
    await page.mouse.down({ button: 'right' });
    await page.waitForTimeout(50);
    await page.mouse.up({ button: 'right' });
    await page.waitForTimeout(50);
    await page.mouse.up({ button: 'left' });
    await page.waitForTimeout(200);
    const got = kinds(await records(), PRESS, RELEASE, FOCUS).map(r => r.slice(0, 2).concat(r[3]));
    assert(JSON.stringify(got) === '[[2,1,1],[2,3,5],[3,3,1],[3,1,0]]',
           'press 1, press 3, release 3, release 1 as [type, button, buttons held], and no focus record: ' + JSON.stringify(got));
    assert(await sinkFocused(), 'the sink keeps the focus');
    p = await probe('the world after the chord', p => p.seq);
    if (p.menus.length) {
      await page.keyboard.press('Escape');
      p = await probe('no menu', p => p.menus.length === 0);
    }
  });

  await check('losing the focus releases the keys and buttons held, then says so', async () => {
    const at = desktop(p), box = await canvasBox();
    await page.mouse.move(box.x + at[0], box.y + at[1]);
    await page.keyboard.down('Shift');
    await page.mouse.down();
    await page.waitForTimeout(100);
    await records();
    await page.evaluate(() => document.getElementById('sink').blur());
    const got = kinds(await records(), KEY_UP, RELEASE, FOCUS);
    await page.mouse.up();
    await page.keyboard.up('Shift');
    assert(JSON.stringify(got) === JSON.stringify([[KEY_UP, 0x400000e1, 0, 1, 225, 0], [RELEASE, 1, 0, 0, 0, 0], [FOCUS, 0, 0, 0, 0, 0]]),
           'key up Shift without modifiers, release 1, focus 0, as [type, a, mods, buttons, c, d]: ' + JSON.stringify(got));
    // a click gives it back
    await click(at);
    await page.waitForFunction(() => document.activeElement === document.getElementById('sink'));
    assert(kinds(await records(), FOCUS).some(r => r[1] === 1), 'focus 1 again');
    // Shift and a press on the desktop may open the menu of the morphs there
    p = await probe('the world after the blur', p => p.seq);
    if (p.menus.length) {
      await page.keyboard.press('Escape');
      p = await probe('no menu', p => p.menus.length === 0);
    }
  });

  await check('Browse > Playground, typing 3 + 4, Ctrl+P shows 7', async () => {
    await openPlayground();
    await click(center(p.playground.bounds));
    await page.waitForTimeout(300);
    const keys = (await stats()).keyToFrame.length;
    for (const ch of '3 + 4') {
      const n = await frames();
      await page.keyboard.type(ch);
      await page.waitForFunction(n => window.PharoWorld.stats.frames > n, n);
    }
    p = await probe('the typed text', p => p.playground.text === '3 + 4');
    const before = await shoot();
    await page.keyboard.press('Control+p');
    p = await probe('7 printed', p => p.printed.includes('7'));
    assert(p.playground.text === '3 + 4', 'the Playground keeps its text: ' + JSON.stringify(p.playground.text));
    assert(region(await shoot(), p.playground.bounds) !== region(before, p.playground.bounds), 'the canvas shows it');
    const k = (await stats()).keyToFrame.slice(keys);
    console.log(`  # keystroke to canvas: median ${median(k).toFixed(1)} ms, max ${Math.max(...k).toFixed(1)} ms, ${k.length} keys`);
  });

  await check('typing 56 more keys, each painted, and Ctrl+P prints what they say', async () => {
    await click(center(p.playground.bounds));          // closes the popover
    p = await probe('no popover', p => p.printed.length === 0);
    await page.keyboard.press('Control+a');
    const text = 'Smalltalk version size + 1000 factorial printString size';
    const keys = (await stats()).keyToFrame.length;
    for (const ch of text) {
      const n = await frames();
      await page.keyboard.type(ch);
      await page.waitForFunction(n => window.PharoWorld.stats.frames > n, n);
    }
    p = await probe('the typed text', p => p.playground.text === text);
    await page.keyboard.press('Control+p');
    p = await probe('a number printed', p => p.printed.some(s => /^\d+$/.test(s)));
    const k = (await stats()).keyToFrame.slice(keys);
    console.log(`  # keystroke to canvas: median ${median(k).toFixed(1)} ms, max ${Math.max(...k).toFixed(1)} ms, ${k.length} keys`);
    assert(k.length >= 50, k.length + ' keys timed');
  });

  await check('a paste: Ctrl+V waits for the text of the paste event', async () => {
    await click(center(p.playground.bounds));          // closes the popover
    p = await probe('no popover', p => p.printed.length === 0);
    await page.keyboard.press('Control+a');
    await paste('6 * 7');
    p = await probe('the pasted text', p => p.playground.text === '6 * 7');
  });

  // The windows that draw with cairo, which the probe opens on request
  const cairo = (manifest.libraries || []).includes('libcairo.so.2');
  let requests = 0;
  // the scene name, once it ran and its windows opened (as opened says)
  async function scene(name, opened, timeout = 60000) {
    const n = ++requests;
    // (the worker answers with an fs-result, which world.js ignores: no
    // request of its own has that id)
    await page.evaluate(name => window.__worker.postMessage({ type: 'fs', op: 'writeFile', path: '/pharo/probe-scene.txt',
                                                               data: name, id: -1 }), name);
    p = await probe('the scene ' + name, p => p.scene && p.scene.request === n && p.scene.done && opened(p.scene.windows, p.scene), timeout);
    return p;
  }
  // the windows of the scene that draw with Athens, and have drawn
  const drawn = ws => ws.filter(w => (w.athens || []).some(a => a.surface));
  if (!cairo) console.log('  # skip the windows that draw with cairo: manifest.json lists no libcairo.so.2 in its libraries');
  if (cairo) await check('an Inspector on a Roassal canvas shows its Canvas, drawn with cairo', async () => {
    const t1 = Date.now();
    p = await scene('roassal', ws => drawn(ws).length > 0);
    console.log('  # the Inspector drew its Canvas in ' + (Date.now() - t1) + ' ms');
    const wrong = sceneWrong(p);
    assert(!wrong, wrong);
    // the frames of the canvas came by now (the probe runs every 100 ms)
    await page.waitForTimeout(500);
    const w = drawn(p.scene.windows)[0], green = pixelsOf(await shoot(), w.bounds, [0, 255, 0]);
    assert(green >= 400, `the canvas shows the green box of the Roassal canvas in ${w.label} at ${w.bounds}: ${green} green pixels`);
    console.log(`  # ${green} green pixels of the box in ${w.label}`);
    if (t.shots) await page.screenshot({ path: t.shot('world-roassal.png') });
  });
  if (cairo) await check('Code Changes (Epicea) opens, and its graph draws', async () => {
    p = await scene('epicea', ws => drawn(ws).length > 0);
    const wrong = sceneWrong(p);
    assert(!wrong, wrong);
  });
  if (cairo) await check('the color picker of the Settings opens, drawn with Roassal (when the image has it: Pharo 12)', async () => {
    p = await scene('colorPicker', (ws, s) => s.absent || drawn(ws).length > 0);
    if (p.scene.absent) {
      assert(p.major > 12, 'Pharo ' + p.major + ' has no SpColorPickerWindow');
      console.log('  # Pharo ' + p.major + ' has no SpColorPickerWindow');
    }
    const wrong = sceneWrong(p);
    assert(!wrong, wrong);
  });
  if (cairo) await check('the windows of the scenes close', async () => {
    p = await scene('close', ws => ws.length === 0);
    assert(!p.scene.error, 'it raised ' + p.scene.error);
  });

  await check('a viewport resize resizes the world', async () => {
    await page.setViewportSize({ width: 1000, height: 700 });
    const box = await canvasBox();
    p = await probe('a World of the new size', p => p.world[0] === Math.round(box.width) && p.world[1] === Math.round(box.height));
    await page.waitForFunction(([w, h]) => {
      const c = document.getElementById('world');
      return c.width === w && c.height === h;
    }, p.world);
    await page.setViewportSize({ width: 1280, height: 800 });
    const back = await canvasBox();
    p = await probe('a World of the first size', p => p.world[0] === Math.round(back.width) && p.world[1] === Math.round(back.height));
  });

  await check('toolbar Stop during a busy loop opens a debugger', async () => {
    await doIt('[ true ] whileTrue');
    await waitState('busy', 15000);
    const t1 = Date.now();
    await page.click('#stop');
    p = await probe('a debugger', p => p.debugger, 30000);
    console.log('  # Stop to debugger (probe) in ' + (Date.now() - t1) + ' ms');
    await waitState('running');
  });

  let downloaded = null;
  await check('Download gives the image (at least 50 MB) and its .changes', async () => {
    const files = [];
    const got = d => files.push(d);
    page.on('download', got);
    try {
      await page.click('#download');
      const t1 = Date.now();
      while (files.length < 2 && Date.now() - t1 < 30000) await page.waitForTimeout(100);
    } finally { page.off('download', got); }
    assert(files.length === 2, files.length + ' downloads');
    const sizes = {}, saved = {};
    for (const d of files) {
      const file = saved[d.suggestedFilename()] = path.join(tmp, t.name + '-' + d.suggestedFilename());
      await d.saveAs(file);
      sizes[d.suggestedFilename()] = fs.statSync(file).size;
    }
    assert(sizes['Pharo.image'] >= 50e6 && sizes['Pharo.changes'] > 0, 'files ' + JSON.stringify(sizes));
    downloaded = { image: saved['Pharo.image'], changes: saved['Pharo.changes'] };
  });

  await check('a long primitive that never yields shows Busy; Stop then replaces the worker', async () => {
    // findString: in a long string is one primitive, without a single check
    // for interrupts: no slice ends, nothing comes, and the 3 s watchdog
    // replaces the worker.  A forked process starts it when its Delay ends,
    // so the slice before slept, and only the silence of the worker says
    // that the VM is busy
    await openPlayground();
    await doIt("[ (Delay forMilliseconds: 2500) wait. (String new: 1000000 withAll: $a) findString: (String new: 8000 withAll: $a), 'b' startingAt: 1 ] fork");
    await page.waitForTimeout(1500);
    assert(await page.evaluate(() => window.PharoWorld.state) === 'running', 'idle before the primitive');
    await waitState('busy', 15000);
    const t1 = Date.now(), starts = (await stats()).starts;
    await page.click('#stop');
    await page.waitForFunction(n => /VM restarted/.test(document.getElementById('notice-text').textContent) &&
                               !document.getElementById('notice').hidden &&
                               window.PharoWorld.stats.starts > n && window.PharoWorld.stats.frames > 0,
                               starts, { timeout: 90000 });
    const ms = Date.now() - t1;
    console.log('  # replaced, and painted again, in ' + ms + ' ms');
    assert(ms >= 2900, 'not before the 3 s watchdog');
    await waitState('running');
    p = await probe('the world again', p => p.driver === 'OSWebDriver' && p.menubar.length);
  });

  await check('Smalltalk exit: 3 shows the exit and offers Restart, which boots the world again', async () => {
    await openPlayground();
    await doIt('Smalltalk exit: 3');
    await waitState('exited');
    assert(await page.textContent('#status-text') === 'Exited (3)', 'status ' + await page.textContent('#status-text'));
    assert(/exit code 3/.test(await page.textContent('#notice-text')) && await page.textContent('#notice-action') === 'Restart',
           'the notice ' + await page.textContent('#notice-text'));
    assert(await page.isDisabled('#stop') && await page.isDisabled('#save') && !(await page.isDisabled('#download')),
           'Stop and Save off, Download on');
    const starts = (await stats()).starts;
    await page.click('#notice-action');
    await page.waitForFunction(n => window.PharoWorld.stats.starts > n && window.PharoWorld.stats.frames > 0, starts,
                               { timeout: 60000 });
    await waitState('running');
    p = await probe('the world again', p => p.driver === 'OSWebDriver');
  });

  await check('with input not saved the page asks before it goes; another tab\'s save offers Save', async () => {
    await openPlayground();
    assert(await page.evaluate(() => window.PharoWorld.unsaved) && await asksBeforeUnload(), 'unsaved, and beforeunload asks');
    // as vm-worker.js says when another tab saved over the image it booted
    await page.evaluate(() => window.__worker.dispatchEvent(new MessageEvent('message', { data: { type: 'superseded' } })));
    assert(/Another tab has replaced the image/.test(await page.textContent('#notice-text')) &&
           await page.textContent('#notice-action') === 'Save', 'the notice ' + await page.textContent('#notice-text'));
    await records();
    await page.click('#notice-action');
    assert(kinds(await records(), 11).length === 1, 'a save request');
    await page.waitForFunction(() => /saved in this browser/.test(document.getElementById('notice-text').textContent) &&
                               !document.getElementById('notice').hidden, null, { timeout: 120000 });
    await waitState('running');
    assert(!(await page.evaluate(() => window.PharoWorld.unsaved)) && !(await asksBeforeUnload()), 'saved: beforeunload lets the page go');
  });

  let first = null;                     // the slot of the first save
  await check('Save, reload: the world boots from IndexedDB, as it was saved', async () => {
    await openPlayground();
    await click(center(p.playground.bounds));
    await paste('#savedInThisBrowser');
    p = await probe('the marker in the Playground', p => p.playground.text === '#savedInThisBrowser');
    await page.click('#save');
    await page.waitForFunction(() => /saved in this browser/.test(document.getElementById('notice-text').textContent) &&
                               !document.getElementById('notice').hidden, null, { timeout: 120000 });
    await waitState('running');
    // the slot that the first save made (a slot of its own, never main: a
    // tab of an earlier build would save over main), which the URL and the
    // link to the Console say
    first = (await choice()).slot;
    assert(first && first !== 'main' && page.url().endsWith('/world.html?slot=' + first), 'the image is a slot: ' + page.url());
    assert(await page.getAttribute('#console', 'href') === 'index.html?slot=' + first, 'the Console link ' +
           await page.getAttribute('#console', 'href'));
    const n = t.requests.length, dialogs = [];
    const dialog = d => { dialogs.push(d.type()); d.accept(); };
    page.on('dialog', dialog);
    try {
      await page.reload();
      await page.waitForFunction(() => window.PharoWorld && window.PharoWorld.stats.frames > 0, null, { timeout: 60000 });
    } finally { page.off('dialog', dialog); }
    assert(!dialogs.length, 'saved, so no dialog: ' + dialogs);
    const served = t.requests.slice(n);
    assert(!served.includes(imageUrl), 'the image is not fetched again: ' + served.join(' '));
    assert(/Started the image saved in this browser/.test(await page.textContent('#notice-text')), 'the note');
    p = await probe('the Playground, as saved', p => p.playground && p.playground.text === '#savedInThisBrowser');
  });

  await check('a reload after input not saved asks first (beforeunload)', async () => {
    await waitState('running');
    await click(center(p.playground.bounds));
    await page.keyboard.type('x');
    await page.waitForFunction(() => window.PharoWorld.unsaved);
    const dialogs = [];
    const dialog = d => { dialogs.push(d.type()); d.accept(); };
    page.on('dialog', dialog);
    try {
      await page.reload();
      await page.waitForFunction(() => window.PharoWorld && window.PharoWorld.stats.frames > 0, null, { timeout: 60000 });
    } finally { page.off('dialog', dialog); }
    assert(dialogs.join() === 'beforeunload', 'one beforeunload dialog: ' + dialogs);
    await waitState('running');
    p = await probe('the world, as saved', p => p.playground && p.playground.text === '#savedInThisBrowser');
  });

  await check('what cannot be opened: the notice says why, offers another, and the world goes on', async () => {
    const notImage = path.join(tmp, 'notes.image');
    fs.writeFileSync(notImage, 'these are notes, not an image');
    // input that is not saved: Open asks first
    await click(center(p.playground.bounds));
    await page.keyboard.type('y');
    await page.waitForFunction(() => window.PharoWorld.unsaved);
    const starts = (await stats()).starts;
    const dialogs = await accepting(async () => {
      await page.setInputFiles('#open-file', notImage);
      await noticeSays(/^notes\.image is not a Pharo image that this VM can run \(its header says format \d+, not 68021\)\.$/);
    });
    assert(dialogs.length === 1 && dialogs[0] === 'Open notes.image as a new image? What the world did since it was last saved is lost.',
           'asked ' + dialogs);
    assert(await page.textContent('#notice-action') === 'Open another' && await page.isVisible('#notice-action'), 'Open another');
    assert((await stats()).starts === starts && await page.evaluate(() => window.PharoWorld.state) === 'running', 'the world goes on');
    p = await probe('the world still', p => p.driver === 'OSWebDriver');
  });

  await check('Open a stock Pharo zip: unpacked, prepared for the world, saved with its .sources, and the world opens', async () => {
    const z = zipStock(t.webDir);
    const starts = (await stats()).starts, n = t.requests.length, t1 = Date.now();
    await clearLog();
    const dialogs = await accepting(async () => {
      await page.setInputFiles('#open-file', z.path);
      await page.waitForFunction(n => window.PharoWorld.stats.starts >= n + 2 && window.PharoWorld.stats.frames > 0, starts,
                                 { timeout: 240000 });
    });
    console.log('  # unpacked, prepared, and painted in ' + (Date.now() - t1) + ' ms');
    assert(dialogs.length === 1 && dialogs[0] === 'Open ' + z.name + ' as a new image? What the world did since it was last saved is lost.',
           'asked ' + dialogs);
    // a slot of its own, which the world runs now; the first is still there
    const now = await choice(), all = await slotsOf();
    assert(now.slot && now.slot !== first && all.some(s => s.slot === first) && all.some(s => s.slot === now.slot),
           'the slots ' + JSON.stringify([now, all.map(s => [s.slot, s.name])]));
    assert(page.url().endsWith('?slot=' + now.slot), 'the URL ' + page.url());
    await waitState('running');
    const l = await log();
    assert(l.notices.some(s => /^Unpacking stock12\.zip… [1-9]\d?%$/.test(s)), 'the progress ' + JSON.stringify(l.notices.slice(0, 4)));
    assert(l.states.includes('preparing') && l.overlays.some(s => /^Preparing the image for the world/.test(s)),
           'Preparing shown: ' + JSON.stringify(l.states) + ' ' + JSON.stringify(l.overlays));
    const prepared = `The image is prepared for the world (OSWindow-Web and ${fontsNamed(manifest.fonts)} fonts), and saved in this browser as '${z.name}'.`;
    assert((await page.textContent('#notice-text')).startsWith(prepared), 'the notice ' + await page.textContent('#notice-text'));
    const served = t.requests.slice(n);
    assert(!served.includes(imageUrl) && !served.includes(sourcesUrl), 'fetched ' + served.join(' '));
    p = await probe('the world of the prepared image', p => p.driver === 'OSWebDriver' && p.menubar.length);
    const wrong = wrongFonts(p, manifest.fonts);
    assert(!wrong, 'the page prepared ' + wrong);
    const size = await page.evaluate(f => window.PharoWorld.readFile(f).then(d => d.length), '/pharo/' + siteSources.path);
    assert(size === z.ownSize, 'its own .sources: ' + size);
  });

  await check('reload: the prepared image boots from IndexedDB, with its own .sources', async () => {
    const z = zipStock(t.webDir), n = t.requests.length;
    await clearLog();
    const dialogs = await accepting(async () => {
      await page.reload();
      await page.waitForFunction(() => window.PharoWorld && window.PharoWorld.stats.frames > 0, null, { timeout: 60000 });
    });
    assert(!dialogs.length, 'dialogs ' + dialogs);
    const served = t.requests.slice(n);
    assert(!served.includes(imageUrl) && !served.includes(sourcesUrl), 'fetched ' + served.join(' '));
    assert(!(await log()).states.includes('preparing'), 'prepared already');
    assert(/Started the image saved in this browser/.test(await page.textContent('#notice-text')), 'the note');
    p = await probe('the world', p => p.driver === 'OSWebDriver' && p.menubar.length);
    const size = await page.evaluate(f => window.PharoWorld.readFile(f).then(d => d.length), '/pharo/' + siteSources.path);
    assert(size === z.ownSize, 'its own .sources: ' + size);
  });

  await check('a drop of the downloaded world image and its .changes boots it at once, and keeps it', async () => {
    assert(downloaded, 'nothing downloaded');
    const starts = (await stats()).starts, n = t.requests.length;
    await clearLog();
    let drop;
    const dialogs = await accepting(async () => {
      drop = await dropFiles(page, [downloaded.image, downloaded.changes]);
      await page.waitForFunction(n => window.PharoWorld.stats.starts > n && window.PharoWorld.stats.frames > 0, starts, { timeout: 90000 });
      await noticeSays(/^The opened image is now kept in this browser as '[^']*Pharo\.image'\.$/, 60000);
    });
    assert(drop.shown && drop.took && drop.hidden, 'the drop ' + JSON.stringify(drop));
    // (no input since the prepared image started: nothing to lose)
    assert(!dialogs.length, 'asked ' + dialogs);
    assert((await stats()).starts === starts + 1 && !(await log()).states.includes('preparing'), 'no preparation');
    assert((await log()).notices.some(s => /^Started the opened image, [^ ]*Pharo\.image\.$/.test(s)), 'the note');
    assert(t.requests.slice(n).includes(sourcesUrl) && !t.requests.slice(n).includes(imageUrl), 'the .sources of the site');
    await waitState('running');
    p = await probe('the world of the dropped image', p => p.driver === 'OSWebDriver' && p.menubar.length);
  });

  await check('File in button and dropping a .st file on the world file it into the running image', async () => {
    const st = n => path.join(tmp, t.name + '-world-filein' + n + '.st');
    for (const n of [1, 2, 3, 4])
      fs.writeFileSync(st(n), `'/pharo/world-filein${n}.txt' asFileReference writeStreamDo: [ :s | s nextPutAll: 'v${n}' ]!\n`);
    // until the image wrote the file (a predicate of waitForFunction that
    // answers a promise would be taken as true at once)
    const wrote = async (n, ms = 15000) => {
      const p = '/pharo/world-filein' + n + '.txt', until = Date.now() + ms;
      for (;;) {
        const text = await page.evaluate(p => window.PharoWorld.readFile(p).then(d => new TextDecoder().decode(d), () => null), p);
        if (text === 'v' + n) return;
        assert(Date.now() < until, p + ' not written: ' + JSON.stringify(text));
        await new Promise(r => setTimeout(r, 200));
      }
    };
    await page.setInputFiles('#file-in-input', st(1));
    await noticeSays(/^Filing in .*world-filein1\.st in the world\.$/, 10000);
    await wrote(1);
    const d = await dropFiles(page, [st(2)]);
    assert(d.shown && d.took && d.hidden, 'the .st drop ' + JSON.stringify(d));
    await noticeSays(/^Filing in .*world-filein2\.st in the world\.$/, 10000);
    await wrote(2);
    // two requests in a row: each has its list, neither is lost
    await page.setInputFiles('#file-in-input', st(3));
    await page.setInputFiles('#file-in-input', st(4));
    await wrote(3);
    await wrote(4);
    const left = await page.evaluate(() => window.PharoWorld.fs('listDir', '/pharo').then(r => r.entries));
    assert(!left.some(n => n.startsWith('.web-file-in')), 'no list left: ' + JSON.stringify(left));
  });

  // ---- the images saved in this browser (images.js)

  // Images open, and its saved rows: [slot, name, running, href of the Console]
  async function imageRows(pg = page) {
    if (!(await pg.$eval('#images-dialog', d => d.open).catch(() => false))) await pg.click('#images');
    await pg.waitForSelector('#images-dialog[open]', { timeout: 10000 });
    // (the list is read from IndexedDB, after the dialog shows)
    await pg.waitForFunction(() => document.querySelectorAll('#images-saved li[data-slot]').length > 0 ||
                             !document.querySelector('#images-saved .empty').hidden, null, { timeout: 10000 });
    return pg.$$eval('#images-saved li[data-slot]', l => l.map(li => [li.dataset.slot, li.querySelector('.name').textContent,
      !!li.querySelector('.badge'), (li.querySelector('[data-act="other"]') || {}).href || null]));
  }
  const closeImages = (pg = page) => pg.evaluate(() => window.PharoWorld.images.close());
  // the world started again, on the image of the page, and painted
  const restarted = (n, timeout = 120000) =>
    page.waitForFunction(n => window.PharoWorld.stats.starts > n && window.PharoWorld.stats.frames > 0, n, { timeout });

  await check('Images lists the images of the site and those saved in this browser; the one that runs says so', async () => {
    const rows = await imageRows(), now = (await choice()).slot, all = await slotsOf();
    assert(rows.length === all.length && all.length >= 3, 'rows ' + JSON.stringify(rows) + ' slots ' + JSON.stringify(all.map(s => s.slot)));
    assert(JSON.stringify(rows.map(r => r[0])) === JSON.stringify(all.map(s => s.slot)), 'newest first: ' + JSON.stringify(rows));
    assert(rows.filter(r => r[2]).map(r => r[0]).join() === now, 'the running one: ' + JSON.stringify(rows) + ' ' + now);
    assert(rows.every(r => r[3] === t.base + 'index.html?slot=' + r[0]), 'links to the Console: ' + JSON.stringify(rows));
    const fresh = await page.$$eval('#images-fresh [data-fresh]', l => l.map(b => [b.dataset.fresh, b.querySelector('.label').textContent]));
    assert(JSON.stringify(fresh.map(f => f[0])) === JSON.stringify(catalog.map(e => e.id)), 'fresh ' + JSON.stringify(fresh));
    assert(await page.isVisible('#images-close') && await page.isVisible('#images-open-file'), 'Close and Open a file…');
    if (t.shots) await page.screenshot({ path: t.shot('world-images.png') });
    await page.keyboard.press('Escape');
    assert(await page.$eval('#images-dialog', d => !d.open), 'Escape closes it');
    assert(await page.getAttribute('#console', 'href') === 'index.html?slot=' + now, 'the Console link');
  });

  await check('a file written into /pharo is kept with the image: Save, reload, it is there; so is the home of the world, /pharo/home', async () => {
    const file = '/pharo/pharo-local/world-spec/kept.txt', dir = '/pharo/pharo-local/world-spec/empty';
    // (the global configuration of git, in the HOME of the VM: vm-worker.js)
    const gitconfig = '/pharo/home/.gitconfig', user = '[user]\n\tname = World Spec\n';
    const mtime = Date.UTC(2024, 1, 2, 3, 4, 5);
    const before = await probe('the home', q => 'home' in q);
    assert(before.home === '/pharo/home', 'the HOME of the world: ' + JSON.stringify(before.home));
    await page.evaluate(([file, dir, mtime, gitconfig, user]) => Promise.all([
      window.PharoWorld.fs('writeFile', file, { data: 'kept by world.spec\n', mode: 0o100600, mtime }),
      window.PharoWorld.fs('writeFile', gitconfig, { data: user }),
      window.PharoWorld.fs('mkdir', dir, { mode: 0o40750 })]), [file, dir, mtime, gitconfig, user]);
    await page.evaluate(() => { document.getElementById('notice-text').textContent = ''; });
    await page.click('#save');
    await noticeSays(/^The image is saved in this browser as '[^']*' \(/, 120000);
    await waitState('running');
    const kept = (await slotsOf()).find(s => s.slot === (/[?&]slot=([^&]+)/.exec(page.url()) || [])[1]);
    assert(kept && kept.treeFiles >= 2, 'the slot keeps files: ' + JSON.stringify(kept));
    await accepting(async () => {
      await page.reload();
      await page.waitForFunction(() => window.PharoWorld && window.PharoWorld.stats.frames > 0, null, { timeout: 90000 });
    });
    const text = await page.evaluate(f => window.PharoWorld.readFile(f).then(d => new TextDecoder().decode(d)), file);
    assert(text === 'kept by world.spec\n', 'the file ' + JSON.stringify(text));
    const st = await page.evaluate(f => window.PharoWorld.fs('stat', f), file);
    assert((st.mode & 0o777) === 0o600 && st.mtime === mtime, 'its mode and time: ' + JSON.stringify(st));
    const d = await page.evaluate(f => window.PharoWorld.fs('stat', f), dir);
    assert((d.mode & 0o170000) === 0o040000, 'the empty directory: ' + JSON.stringify(d));
    const home = await page.evaluate(f => window.PharoWorld.readFile(f).then(d => new TextDecoder().decode(d)), gitconfig);
    assert(home === user, 'the .gitconfig of the home: ' + JSON.stringify(home));
    const after = await probe('the home after the reload', q => 'home' in q);
    assert(after.home === '/pharo/home', 'the HOME of the world after the reload: ' + JSON.stringify(after.home));
    await waitState('running');
  });

  await check('Save as makes a slot of its own, bound from then on; Images starts the first again, renames and deletes', async () => {
    const first = (await choice()).slot, n0 = (await slotsOf()).length;
    p = await probe('the world', p => p.driver === 'OSWebDriver' && p.menubar.length);
    let asked = null;
    const answer = d => { asked = [d.type(), d.message(), d.defaultValue()]; d.accept('World copy'); };
    page.once('dialog', answer);
    await page.evaluate(() => { document.getElementById('notice-text').textContent = ''; });
    await page.click('#save-as');
    await noticeSays(/^The image is saved in this browser as 'World copy' \(/, 120000);
    await waitState('running');
    assert(asked && asked[0] === 'prompt' && asked[1] === 'Save as a new image named' && / copy$/.test(asked[2]),
           'asked ' + JSON.stringify(asked));
    assert(await page.textContent('#notice-action') === 'Rename', 'Rename offered');
    const copy = (await choice()).slot;
    assert(copy && copy !== first && page.url().endsWith('?slot=' + copy), 'a new slot: ' + copy + ' ' + page.url());
    let rows = await imageRows();
    assert(rows.length === n0 + 1 && rows.some(r => r[0] === copy && r[1] === 'World copy' && r[2]), 'rows ' + JSON.stringify(rows));
    // the first one again
    const starts = (await stats()).starts;
    await page.click(`#images-saved li[data-slot="${first}"] [data-act="open"]`);
    await restarted(starts);
    await waitState('running');
    assert((await choice()).slot === first && page.url().endsWith('?slot=' + first), 'the first again: ' + page.url());
    assert(/^Started the image saved in this browser on /.test(await page.textContent('#notice-text')), 'the note');
    // Rename the copy, then Delete it
    rows = await imageRows();
    page.once('dialog', d => d.accept('World copy renamed'));
    await page.click(`#images-saved li[data-slot="${copy}"] [data-act="rename"]`);
    await page.waitForFunction(copy => [...document.querySelectorAll('#images-saved li[data-slot]')].some(li =>
      li.dataset.slot === copy && li.querySelector('.name').textContent === 'World copy renamed'), copy, { timeout: 10000 });
    // the rows were made again: the focus stays on the button, not on the
    // body, whose keys go to the world
    assert(await page.evaluate(copy => {
      const a = document.activeElement;
      return a && a.dataset.act === 'rename' && a.closest('li').dataset.slot === copy;
    }, copy), 'the focus after Rename: ' + await page.evaluate(() => document.activeElement.outerHTML.slice(0, 80)));
    let confirmed = null;
    page.once('dialog', d => { confirmed = d.message(); d.accept(); });
    await page.click(`#images-saved li[data-slot="${copy}"] [data-act="delete"]`);
    await page.waitForFunction(copy => ![...document.querySelectorAll('#images-saved li[data-slot]')].some(li => li.dataset.slot === copy),
                               copy, { timeout: 10000 });
    assert(confirmed === "Delete 'World copy renamed' from this browser?", 'asked ' + confirmed);
    assert(await page.evaluate(() => document.getElementById('images-dialog').contains(document.activeElement)),
           'the focus after Delete: ' + await page.evaluate(() => document.activeElement.tagName));
    assert(!(await slotsOf()).some(s => s.slot === copy) && (await stats()).starts === starts + 1, 'deleted, and the world goes on');
    await closeImages();
  });

  await check('Images, closed by Escape, Close or the backdrop, gives the keyboard back to the world; a fresh image keeps the focus', async () => {
    p = await probe('the world', p => p.driver === 'OSWebDriver' && p.menubar.length);
    const active = () => page.evaluate(() => (document.activeElement || {}).id || document.activeElement.tagName);
    for (const how of ['Escape', 'Close', 'backdrop']) {
      await click(desktop(p));
      assert(await sinkFocused(), how + ': the world has the keyboard');
      await page.click('#images');
      await page.waitForSelector('#images-dialog[open]');
      if (how === 'Escape') await page.keyboard.press('Escape');
      else if (how === 'Close') await page.click('#images-close');
      else await page.mouse.click(4, 4);
      await page.waitForFunction(() => !document.getElementById('images-dialog').open);
      // (the close event, which gives it back, follows the close)
      await page.waitForFunction(() => document.activeElement === document.getElementById('sink'), null, { timeout: 2000 })
        .catch(() => {});
      assert(await active() === 'sink', how + ': the focus is on ' + await active());
    }
    // the list is made again when the window gets the focus back: a fresh
    // image that had the focus has it again (Enter would start another)
    await page.click('#images');
    await page.waitForSelector('#images-dialog[open] #images-fresh [data-fresh]');
    const ids = await page.$$eval('#images-fresh [data-fresh]', l => l.map(b => b.dataset.fresh));
    const id = ids[ids.length - 1];
    await page.focus(`#images-fresh [data-fresh="${id}"]`);
    const before = await page.$('#images-fresh [data-fresh="' + id + '"]');
    await page.evaluate(() => window.dispatchEvent(new Event('focus')));
    await page.waitForFunction(b => !b.isConnected, before);
    await page.waitForTimeout(300);
    assert(await page.evaluate(() => document.activeElement && document.activeElement.dataset.fresh) === id,
           'the focus is on ' + await page.evaluate(() => document.activeElement.outerHTML.slice(0, 60)));
    await page.keyboard.press('Escape');
    await waitState('running');
  });

  await check('a VM that ended runs no slot: Images opens its slot again', async () => {
    const now = (await choice()).slot;
    assert(now, 'the world runs a slot');
    await openPlayground();
    await doIt('Smalltalk exit: 3');
    await waitState('exited');
    await page.click('#notice-close');
    const rows = await imageRows();
    const row = rows.find(r => r[0] === now);
    assert(row && !row[2], 'the slot does not run: ' + JSON.stringify(rows));
    const starts = (await stats()).starts;
    await page.click(`#images-saved li[data-slot="${now}"] [data-act="open"]`);
    await restarted(starts);
    await waitState('running');
    assert((await choice()).slot === now, 'the slot again: ' + JSON.stringify(await choice()));
    p = await probe('the world again', p => p.driver === 'OSWebDriver' && p.menubar.length);
  });

  // Settings: the git proxy of the world page (git-proxy.js), and what the
  // worker says of git's requests (its "git" messages, here posted to the
  // page as it would)
  const gitSent = () => page.evaluate(() => window.__gitPosts);
  const lastGit = async () => JSON.stringify((await gitSent()).slice(-1));
  const stored = () => page.evaluate(() => localStorage.getItem('pharo-wasm.gitProxy'));
  const mode = () => page.evaluate(() => ['default', 'none', 'custom'].find(m => document.getElementById('git-proxy-mode-' + m).checked));
  const DEFAULT = t.servedManifest().gitProxyDefault || '', DEFAULT_ORIGIN = DEFAULT ? new URL(DEFAULT).origin : '';
  if (manifest.git && manifest.gitHttp) await check('Settings on the world page: the default, None (kept across a reload), a proxy of one\'s own', async () => {
    assert(await page.isVisible('#settings'), 'Settings shown');
    assert(JSON.stringify((await gitSent()).filter(m => m[0] === 'init').slice(-1)) === '[["init",null]]', 'the default: ' +
           JSON.stringify(await gitSent()));
    await page.click('#settings');
    assert(await page.$eval('#settings-dialog', d => d.open) && await mode() === 'default', 'the dialog, on the default');
    assert(await page.textContent('#git-proxy-default-url') === DEFAULT_ORIGIN, 'the default named');
    if (t.shots) await page.screenshot({ path: t.shot('world-settings.png') });
    await page.click('#git-proxy-mode-none');
    await page.click('#settings-save');
    assert(await stored() === 'none' && await lastGit() === '[["gitProxy",""]]', 'None: ' + await stored() + ' ' + await lastGit());
    await accepting(async () => {
      await page.reload();
      await page.waitForFunction(() => window.PharoWorld && window.PharoWorld.stats.frames > 0, null, { timeout: 90000 });
    });
    assert(await lastGit() === '[["init",""]]', 'None after a reload: ' + await lastGit());
    await page.click('#settings');
    assert(await mode() === 'none', 'None shown: ' + await mode());
    await page.fill('#git-proxy', 'http://127.0.0.1:9/world/');
    assert(await mode() === 'custom', 'typing chooses custom');
    await page.press('#git-proxy', 'Enter');
    assert(await stored() === 'http://127.0.0.1:9/world/' && await lastGit() === '[["gitProxy","http://127.0.0.1:9/world/"]]',
           'custom: ' + await lastGit());
    await page.click('#settings');
    await page.click('#git-proxy-mode-default');
    await page.click('#settings-save');
    assert(await stored() === null && await lastGit() === '[["gitProxy",null]]', 'the default again: ' + await lastGit());
    await waitState('running');
  });

  await check('git\'s first request through the site\'s default says so once; a failed one says why, with Settings', async () => {
    const git = m => page.evaluate(m => window.__worker.dispatchEvent(new MessageEvent('message', { data: Object.assign({ type: 'git' }, m) })), m);
    const notice = () => page.evaluate(() => document.getElementById('notice').hidden ? '' : document.getElementById('notice-text').textContent);
    const origin = 'http://127.0.0.1:9';
    await page.evaluate(() => { localStorage.removeItem('pharo-wasm.gitProxyNoted'); document.getElementById('notice').hidden = true; });
    await git({ event: 'request', method: 'GET', host: 'github.com', proxy: origin, status: 200, error: '' });
    assert(await notice() === 'Git requests (Iceberg clones, Metacello github://) go through the public CORS proxy ' + origin +
           ', which sees what you clone.', 'the note: ' + await notice());
    assert(await page.textContent('#notice-action') === 'Settings', 'Settings offered');
    await page.click('#notice-action');
    assert(await page.$eval('#settings-dialog', d => d.open), 'the notice opens Settings');
    await page.keyboard.press('Escape');
    await git({ event: 'request', method: 'GET', host: 'github.com', proxy: origin, status: 200, error: '' });
    assert(await notice() === '', 'twice: ' + await notice());
    await git({ event: 'failed', method: 'POST', host: 'github.com', proxy: origin, status: -1, error: 'x' });
    assert(await notice() === 'The git proxy ' + origin + ' did not answer.', 'down: ' + await notice());
    await git({ event: 'failed', method: 'GET', host: 'github.com', proxy: '', status: -1, error: 'x' });
    assert(await notice() === "The browser blocked git's request to github.com (CORS): git over HTTPS needs a proxy here.",
           'CORS: ' + await notice());
    await page.click('#notice-close');
    await waitState('running');
  });

  await check('Delete all lets a fresh world that was not saved go on, with what was done in it', async () => {
    const n = (await slotsOf()).length;
    assert(n > 0, 'saved images to delete');
    let starts = (await stats()).starts;
    await accepting(async () => {
      await page.click('#images');
      await page.waitForSelector('#images-dialog[open] #images-fresh [data-fresh]');
      await page.click(`#images-fresh [data-fresh="${defaultId}"]`);
      await restarted(starts);
    });
    await waitState('running');
    assert((await choice()).fresh === defaultId, 'fresh: ' + JSON.stringify(await choice()));
    p = await probe('the fresh world', p => p.driver === 'OSWebDriver' && p.menubar.length);
    await click(desktop(p));
    await page.waitForFunction(() => window.PharoWorld.unsaved);
    starts = (await stats()).starts;
    const dialogs = await accepting(async () => {
      await page.click('#images');
      await page.waitForSelector('#images-dialog[open] #images-delete-all:not([hidden])');
      await page.click('#images-delete-all');
      await noticeSays(/^Deleted every image saved in this browser; the image that runs here was not saved, and goes on\.$/);
    });
    assert(JSON.stringify(dialogs) === JSON.stringify(['Delete every image saved in this browser (' + n + ')?']),
           'asked ' + JSON.stringify(dialogs));
    assert((await stats()).starts === starts && await page.evaluate(() => window.PharoWorld.unsaved) &&
           (await choice()).fresh === defaultId, 'the world goes on: ' + JSON.stringify(await choice()));
    assert(!(await slotsOf()).length, 'nothing saved any more');
    await closeImages();
    await waitState('running');
    p = await probe('the world still', p => p.driver === 'OSWebDriver');
  });

  if (t.shots) {
    await page.keyboard.press('Escape');
    for (const scheme of ['light', 'dark']) {
      await page.emulateMedia({ colorScheme: scheme });
      await page.setViewportSize({ width: 1280, height: 800 });
      await page.waitForTimeout(800);             // the world follows the size
      await page.screenshot({ path: t.shot(`world-${scheme}-1280.png`) });
      await page.setViewportSize({ width: 360, height: 740 });
      await page.waitForTimeout(800);
      await page.screenshot({ path: t.shot(`world-${scheme}-360.png`) });
    }
    await page.emulateMedia({ colorScheme: 'light' });
    await page.setViewportSize({ width: 1280, height: 800 });
  }

  await check('dark and light: prefers-color-scheme sets the page around the world', async () => {
    const bg = () => page.evaluate(() => getComputedStyle(document.body).backgroundColor);
    await page.emulateMedia({ colorScheme: 'light' });
    const light = await bg();
    await page.emulateMedia({ colorScheme: 'dark' });
    const dark = await bg();
    assert(light !== dark && light !== 'rgba(0, 0, 0, 0)' && dark !== 'rgba(0, 0, 0, 0)', `backgrounds ${light} ${dark}`);
    await page.emulateMedia({ colorScheme: 'light' });
  });

  await check('header items never overlap and stay inside the viewport at desktop and mobile widths', async () => {
    try {
      for (const width of [1440, 1410, 1280, 1250, 1100, 1024, 900, 760, 360, 320]) {
        await page.setViewportSize({ width, height: 740 });
        const o = await page.evaluate(() => {
          const d = document.documentElement;
          const cw = d.clientWidth;
          const hdr = document.querySelector('header.top');
          const statusEl = document.getElementById('status-text');
          const origStatus = statusEl ? statusEl.textContent : null;
          const measure = () => {
            const items = [...hdr.querySelectorAll('a.brand, button, a.btn, .pill, select')]
              .filter(e => e.offsetParent !== null)
              .map(e => {
                const r = e.getBoundingClientRect();
                let left = r.left, right = r.right, top = r.top, bottom = r.bottom;
                if (e.classList.contains('brand')) {
                  const img = e.querySelector('img');
                  if (img) {
                    const ir = img.getBoundingClientRect();
                    left = Math.min(left, ir.left);
                    right = Math.max(right, ir.right);
                    top = Math.min(top, ir.top);
                    bottom = Math.max(bottom, ir.bottom);
                  }
                }
                return { id: e.id || e.className.split(/\s+/)[0] || e.tagName, left, right, top, bottom };
              })
              .filter(i => i.right > i.left && i.bottom > i.top);
            const overlaps = [];
            for (let i = 0; i < items.length; i++) {
              for (let j = i + 1; j < items.length; j++) {
                const a = items[i], b = items[j];
                if (a.left < b.right - 1 && b.left < a.right - 1 && a.top < b.bottom - 1 && b.top < a.bottom - 1) {
                  overlaps.push(a.id + '/' + b.id);
                }
              }
            }
            const oob = items
              .filter(i => i.left < -0.5 || i.right > cw + 0.5 || i.top < -0.5)
              .map(i => `${i.id}(${Math.round(i.left)}..${Math.round(i.right)}/${cw})`);
            const clipped = [...hdr.querySelectorAll('.label')]
              .filter(e => e.offsetParent !== null && e.scrollWidth > e.clientWidth + 1)
              .map(e => e.textContent.trim());
            const hdrHeight = Math.round(hdr.getBoundingClientRect().height);
            return { cw, sw: d.scrollWidth, hdrHeight, count: items.length, overlaps, oob, clipped };
          };
          const live = measure();
          let longStatus = null;
          if (statusEl) {
            try {
              statusEl.textContent = 'Exited (127)';
              longStatus = measure();
            } finally {
              statusEl.textContent = origStatus;
            }
          }
          let settingsRightHit = null;
          if (cw === 1280) {
            const s = document.getElementById('settings');
            const sr = s.getBoundingClientRect();
            const hit = document.elementFromPoint(sr.right - 4, (sr.top + sr.bottom) / 2);
            settingsRightHit = !!(hit && s.contains(hit));
          }
          return { live, longStatus, settingsRightHit };
        });
        for (const m of [o.live, o.longStatus].filter(Boolean)) {
          assert(m.count >= 10 && m.sw <= m.cw && !m.overlaps.length && !m.oob.length && !m.clipped.length
            && (width < 760 || m.hdrHeight <= 60),
            `width ${width}: ${JSON.stringify(m)}`);
        }
        if (width === 1280) assert(o.settingsRightHit === true, '1280 px right half of #settings must hit #settings');
      }
    } finally {
      await page.setViewportSize({ width: 1280, height: 800 });
    }
  });

  for (const width of [360, 320]) await check(`no horizontal scroll at ${width} px, 16 px gutters, the world follows`, async () => {
    await page.setViewportSize({ width, height: 740 });
    const box = await canvasBox();
    p = await probe('a World of the narrow canvas', p => p.world[0] === Math.round(box.width) && p.world[1] === Math.round(box.height));
    const o = await page.evaluate(() => {
      const d = document.documentElement;
      const wide = [...document.querySelectorAll('body *')].filter(e => {
        const r = e.getBoundingClientRect();
        return r.width && (r.right > d.clientWidth + 0.5 || r.left < -0.5) && getComputedStyle(e).visibility !== 'hidden';
      }).map(e => e.tagName + (e.id ? '#' + e.id : ''));
      return { sw: d.scrollWidth, cw: d.clientWidth, bw: document.body.scrollWidth, wide: wide.slice(0, 5) };
    });
    assert(o.sw <= o.cw && o.bw <= o.cw && !o.wide.length, JSON.stringify(o));
    const gutter = await page.$eval('#stage', e => [e.getBoundingClientRect().left,
                                                    document.documentElement.clientWidth - e.getBoundingClientRect().right]);
    assert(gutter.every(g => g >= 15.5 && g <= 16.5), '16 px gutters, got ' + gutter);
    await page.setViewportSize({ width: 1280, height: 800 });
  });

  await check('without OffscreenCanvas the page says so, and points to the Console', async () => {
    const f = await t.context.newPage();
    t.watch(f);
    await f.addInitScript(() => { delete HTMLCanvasElement.prototype.transferControlToOffscreen; });
    await f.goto(t.base + 'world.html');
    await f.waitForFunction(() => document.getElementById('status').dataset.state === 'error', null, { timeout: 10000 });
    assert(/OffscreenCanvas/.test(await f.textContent('#notice-text')), 'notice: ' + await f.textContent('#notice-text'));
    assert(await f.isVisible('#notice-link') && await f.getAttribute('#notice-link', 'href') === 'index.html', 'a link to the Console');
    await f.close();
  });

  await check('from file:// the page explains that it needs HTTP', async () => {
    const f = await t.context.newPage();
    t.watch(f);
    await f.goto('file://' + path.join(t.webDir, 'world.html'));
    await f.waitForFunction(() => document.getElementById('status').dataset.state === 'error', null, { timeout: 10000 });
    assert(/served over HTTP/.test(await f.textContent('#notice-text')), 'notice: ' + await f.textContent('#notice-text'));
    await f.close();
  });

  await check('at devicePixelRatio 2 the world has the size of the canvas in CSS pixels, and draws in device pixels', async () => {
    const context = await t.browser.newContext({ viewport: { width: 1000, height: 700 }, deviceScaleFactor: 2 });
    try {
      await context.route('**/vm-driver.js*', withProbe);
      const f = await context.newPage();
      t.watch(f);
      await gotoWorld(f);
      let q = await probeOn(f, 'a World in a Form of twice its size',
                            q => q.display && q.display[0] === 2 * q.world[0] && q.display[1] === 2 * q.world[1], 120000);
      await f.waitForFunction(([w, h]) => {
        const c = document.getElementById('world');
        return c.width === w && c.height === h;
      }, q.display);
      // the canvas shows at the size of the stage, which is that of the World
      const box = await f.locator('#world').boundingBox();
      const stage = await f.evaluate(() => { const s = document.getElementById('world').parentElement; return [s.clientWidth, s.clientHeight]; });
      assert(Math.abs(box.width - stage[0]) < 1 && Math.abs(box.height - stage[1]) < 1,
             'the canvas shows at the size of the stage: ' + JSON.stringify([box, stage]));
      assert(q.world[0] === stage[0] && q.world[1] === stage[1], 'a World of the stage in CSS pixels: ' + JSON.stringify([q.world, stage]));
      // a point of the desktop: over a window, a temporary cursor (an
      // I-beam, say) would offset the hand by its hot spot
      const at = [q.world[0] - 12, q.world[1] - 9];
      assert(!q.windows.some(w => inside(at, w.bounds)), 'no window at ' + at + ': ' + JSON.stringify(q.windows.map(w => w.bounds)));
      await f.mouse.move(box.x + at[0], box.y + at[1]);
      q = await probeOn(f, 'the hand where the mouse is, in CSS pixels', q => q.hand[0] === at[0] && q.hand[1] === at[1]);
      await f.close();
    } finally { await context.close(); }
  });

  if (!multi) console.log('  # one image in the catalog: no launcher, and no other image to start fresh');
  else await check('a first visit shows the launcher: no VM, Escape stays, Enter starts the default; Images starts the others fresh', async () => {
    const context = await t.browser.newContext({ viewport: { width: 1280, height: 800 } });
    try {
      // (no route of the context: every request reaches t.requests' route of
      // its own context only, so the requests of this one are counted here)
      const fetched = [];
      await context.route('**/*', r => { fetched.push(new URL(r.request().url()).pathname); r.continue(); });
      const f = await context.newPage();
      t.watch(f);
      await gotoWorld(f, null);
      await f.waitForSelector('#images-dialog[open]', { timeout: 30000 });
      await f.waitForFunction(() => document.getElementById('status').dataset.state === 'choosing');
      const fresh = await f.$$eval('#images-fresh [data-fresh]', l => l.map(b => b.dataset.fresh));
      assert(JSON.stringify(fresh) === JSON.stringify(catalog.map(e => e.id)), 'the images of the site: ' + JSON.stringify(fresh));
      assert(await f.isHidden('#images-close'), 'no Close');
      assert(await f.evaluate(() => document.activeElement && document.activeElement.dataset.fresh) === worldId, 'the default has the focus');
      assert(!f.workers().length && (await f.evaluate(() => window.PharoWorld.stats.starts)) === 0, 'no VM');
      assert(/^Choose a Pharo image/.test(await f.textContent('#overlay-text')), 'the overlay: ' + await f.textContent('#overlay-text'));
      if (t.shots) await f.screenshot({ path: t.shot('world-launcher.png') });
      // (a browser honours the cancel event only for the first Escapes)
      for (let i = 1; i <= 3; i++) {
        await f.keyboard.press('Escape');
        await f.waitForTimeout(200);
        assert(await f.$eval('#images-dialog', d => d.open), 'Escape ' + i + ' closed the launcher');
      }
      assert(await f.evaluate(() => document.activeElement && document.activeElement.dataset.fresh) === worldId,
             'the default has the focus again');
      await f.keyboard.press('Enter');
      await f.waitForFunction(() => window.PharoWorld.stats.frames > 0, null, { timeout: 120000 });
      assert(f.url().endsWith('/world.html?fresh=' + worldId), 'the default, fresh: ' + f.url());
      assert(/^Started a fresh /.test(await f.textContent('#notice-text')), 'the note ' + await f.textContent('#notice-text'));
      // every other image of the site starts fresh, from its own files
      for (const e of catalog.filter(e => e.id !== worldId)) {
        const n = fetched.length, starts = await f.evaluate(() => window.PharoWorld.stats.starts);
        await f.click('#images');
        await f.waitForSelector('#images-dialog[open]');
        await f.click(`#images-fresh [data-fresh="${e.id}"]`);
        await f.waitForFunction(n => window.PharoWorld.stats.starts > n && window.PharoWorld.stats.frames > 0, starts, { timeout: 120000 });
        const image = e.files.find(x => x.path === 'Pharo.image');
        assert(fetched.slice(n).includes('/' + image.url), e.id + ' fetched ' + JSON.stringify(fetched.slice(n)));
        assert(f.url().endsWith('/world.html?fresh=' + e.id) && JSON.stringify(await choice(f)) === JSON.stringify({ fresh: e.id }),
               'the URL ' + f.url());
        assert(await f.textContent('#notice-text') === 'Started a fresh ' + e.label + '. Save keeps it in this browser.',
               'the note ' + await f.textContent('#notice-text'));
        await f.waitForFunction(() => window.PharoWorld.state === 'running', null, { timeout: 60000 });
        console.log(`  # ${e.label} (${e.id}) paints`);
      }
      assert(!(await slotsOf(f)).length, 'nothing saved');
      await f.close();
    } finally { await context.close(); }
  });

  if (multi) await check('the launcher: a file opened there that does not start shows the launcher again, saying why', async () => {
    assert(downloaded, 'nothing downloaded');
    const broken = path.join(tmp, 'broken-' + t.name + '.image');
    fs.writeFileSync(broken, fs.readFileSync(downloaded.image).subarray(0, 1 << 20));
    const context = await t.browser.newContext({ viewport: { width: 1280, height: 800 } });
    try {
      const f = await context.newPage();
      await gotoWorld(f, null);
      await f.waitForSelector('#images-dialog[open]', { timeout: 30000 });
      await f.waitForFunction(() => document.getElementById('status').dataset.state === 'choosing');
      await f.setInputFiles('#open-file', broken);
      await f.waitForFunction(() => window.PharoWorld.stats.starts > 0, null, { timeout: 30000 });
      await f.waitForFunction(() => document.getElementById('status').dataset.state === 'choosing' &&
                              document.getElementById('images-dialog').open, null, { timeout: 90000 });
      const note = await f.textContent('#images-note');
      assert(/^The opened image did not start; it was not kept\. /.test(note), 'the launcher says ' + JSON.stringify(note));
      assert(await f.isHidden('#images-close') && JSON.stringify(await choice(f)) === '{}' && f.url().endsWith('/world.html'),
             'the launcher, no image: ' + f.url());
      assert(!(await slotsOf(f)).length, 'nothing kept');
      await f.close();
    } finally { await context.close(); }
  });

  // The Bloc image (packaging/bloc, docs/Bloc.md), when the site has it as
  // the image of id bloc: its world opens the welcome window, a space of
  // Bloc in a Morphic host, whose buffers are PharoBlocMorphicForms that
  // cairo draws into (the VM has no SurfacePlugin); its pane is light, with
  // text and buttons drawn by Alexandrie.  A click on its first button,
  // Mini browser (at the same place of the window on every build: Toplo
  // v0.12.0 lays it out with the fonts that Alexandrie embeds), opens a
  // second space, Toplo's mini browser.
  const bloc = catalog.find(e => e.id === 'bloc');
  if (!bloc) console.log('# skip the Bloc image: the site has no image of id bloc');
  else await check('the Bloc image: the welcome window, a space of Bloc, draws, and Mini browser opens another', async () => {
    await accepting(() => gotoWorld(page, { fresh: 'bloc' }));
    await waitState('running', 120000);
    const welcome = p => p.windows.find(w => w.label === 'Welcome to Bloc and Toplo');
    const p = await probe('the welcome window of Bloc', welcome, 120000);
    const b = welcome(p).bounds;
    // the pane, inside the frame of the window: mostly light, in more than a few colours
    const inner = [b[0] + 10, b[1] + 40, b[2] - 10, b[3] - 10];
    let light = 0, total = 0, colours = new Set();
    for (const t0 = Date.now(); Date.now() - t0 < 30000; await page.waitForTimeout(500)) {
      const shot = await shoot();
      light = 0; total = 0; colours = new Set();
      for (let y = inner[1]; y < inner[3]; y += 2) for (let x = inner[0]; x < inner[2]; x += 2) {
        const i = (y * shot.width + x) * 4, [r, g, bl] = [shot.data[i], shot.data[i + 1], shot.data[i + 2]];
        total++;
        if (r > 230 && g > 230 && bl > 230) light++;
        colours.add((r << 16) | (g << 8) | bl);
      }
      if (light > total / 2 && colours.size > 20) break;
    }
    assert(light > total / 2 && colours.size > 20,
           `the pane of the welcome window: ${light} light pixels of ${total}, ${colours.size} colours`);
    await click([b[0] + 69, b[1] + 232]);
    await probe('the Mini browser', q => q.windows.some(w => w.label === 'Mini browser'), 60000);
    console.log(`  # the welcome window: ${light} light pixels of ${total}, ${colours.size} colours; Mini browser opened`);
  });

  // The Glamorous Toolkit image (packaging/gtoolkit, docs/GToolkit.md), when
  // the site has it as the image of id gtoolkit: its world opens GtWorld in a
  // Morphic host space whose buffers are PharoGToolkitMorphicForms drawn by
  // Sparta-Cairo (the VM has no SurfacePlugin and no libSkia).
  const gtoolkit = catalog.find(e => e.id === 'gtoolkit');
  if (!gtoolkit) console.log('# skip the Glamorous Toolkit image: the site has no image of id gtoolkit');
  else await check('the Glamorous Toolkit image: GtWorld opens and draws via Sparta-Cairo', async () => {
    await accepting(() => gotoWorld(page, { fresh: 'gtoolkit' }));
    await waitState('running', 180000);
    const gtWin = p => p.windows.find(w => w.label === 'Glamorous Toolkit');
    const p = await probe('the Glamorous Toolkit window', gtWin, 120000);
    const b = gtWin(p).bounds;
    const inner = [b[0] + 10, b[1] + 40, b[2] - 10, b[3] - 10];
    let light = 0, total = 0, colours = new Set();
    for (const t0 = Date.now(); Date.now() - t0 < 45000; await page.waitForTimeout(500)) {
      const shot = await shoot();
      light = 0; total = 0; colours = new Set();
      for (let y = inner[1]; y < inner[3]; y += 2) for (let x = inner[0]; x < inner[2]; x += 2) {
        const i = (y * shot.width + x) * 4, [r, g, bl] = [shot.data[i], shot.data[i + 1], shot.data[i + 2]];
        total++;
        if (r > 220 && g > 220 && bl > 220) light++;
        colours.add((r << 16) | (g << 8) | bl);
      }
      if (light > total / 2 && colours.size > 20) break;
    }
    assert(light > total / 2 && colours.size > 20,
           `the Glamorous Toolkit window: ${light} light pixels of ${total}, ${colours.size} colours`);
    console.log(`  # Glamorous Toolkit window: ${light} light pixels of ${total}, ${colours.size} colours`);

    // Open Browse > Playground, edit with Backspace, select with Shift+ArrowLeft,
    // and InspectIt with Ctrl+G: verifies PharoGToolkit-Web keyboard handling and
    // PharoGToolkitParagraph editing/selection/evaluation in Chromium.
    await click(center(p.menubar.find(i => i.label === 'Browse').bounds));
    const menuP = await probe('the Browse menu (gtoolkit)', q => menuItem(q, 'Playground'), 30000);
    await click(center(menuItem(menuP, 'Playground').bounds));
    const pgWin = q => q.windows.find(w => w.label === 'Playground');
    const pgP = await probe('the Glamorous Toolkit Playground window', q => pgWin(q) && q.menus.length === 0, 45000);
    const pb = pgWin(pgP).bounds;
    // Focus the snippet editor in the left pane of GT Playground
    await click([pb[0] + 100, pb[1] + 180]);
    await page.waitForTimeout(400);
    await page.keyboard.type('10 + 3299', { delay: 25 });
    await page.waitForTimeout(300);
    await page.keyboard.press('Backspace');
    await page.waitForTimeout(150);
    await page.keyboard.press('Backspace');
    await page.waitForTimeout(200);
    await page.keyboard.down('Shift');
    await page.keyboard.press('ArrowLeft');
    await page.keyboard.up('Shift');
    await page.keyboard.press('ArrowRight');
    await page.keyboard.down('Control');
    await page.keyboard.press('g');
    await page.keyboard.up('Control');
    // The right half of GT Playground opens the live Inspector pane (white card with dark text)
    const rightPane = [Math.round((pb[0] + pb[2]) / 2) + 30, pb[1] + 120, pb[2] - 30, pb[3] - 40];
    let rLight = 0, rTotal = 0, rColours = new Set();
    for (const t0 = Date.now(); Date.now() - t0 < 20000; await page.waitForTimeout(400)) {
      const shot = await shoot();
      rLight = 0; rTotal = 0; rColours = new Set();
      for (let y = rightPane[1]; y < rightPane[3]; y += 2) for (let x = rightPane[0]; x < rightPane[2]; x += 2) {
        const i = (y * shot.width + x) * 4, [r, g, bl] = [shot.data[i], shot.data[i + 1], shot.data[i + 2]];
        rTotal++;
        if (r > 245 && g > 245 && bl > 245) rLight++;
        rColours.add((r << 16) | (g << 8) | bl);
      }
      if (rLight > rTotal / 3 && rColours.size > 10) break;
    }
    const afterP = await probe('after Ctrl+G InspectIt', () => true, 15000);
    assert(!afterP.debugger, 'unexpected debugger after GT Playground InspectIt: ' + JSON.stringify(afterP.debugger));
    assert(rLight > rTotal / 3 && rColours.size > 10,
           `GT Playground Inspector pane did not paint: ${rLight}/${rTotal} white, ${rColours.size} colours`);
    console.log(`  # GT Playground InspectIt pane: ${rLight}/${rTotal} white, ${rColours.size} colours`);
  });

  await check('no worker warned of an engine error or an exception of the display', async () => {
    assert(!diag.length, diag.slice(0, 5).join(' | '));
  });
});
