// page.spec.mjs - browser test of the Console page (build-wasm/web/index.html)
//
// usage: node page.spec.mjs WEB_DIR
//
// A plain node script, run by `make wasm-check-browser' and never a build
// dependency.  tests/wasm/lib/pw.mjs serves WEB_DIR (no COOP/COEP headers)
// and drives the page in each browser named by BROWSERS (default
// "chromium"); see there for PLAYWRIGHT_MODULE and SHOTS, which saves light
// and dark screenshots at 1280 and 360 px.  Each browser gets a context of
// its own, so its IndexedDB starts empty.  Exits with status 1 if any check
// fails or the page logs an error.
//
// Open is checked with zips that tests/wasm/lib/zip.mjs writes: the stock
// image of the build (WASM_DIR/image/stock), zipped in a directory as
// files.pharo.org does, with a line added to its .sources, so that it is a
// .sources of its own, which the saved image must keep; one cut short, one
// without an image and a damaged one.  The Download of a check is opened
// again, dropped with the .sources of the site.  OPEN_ZIPS names more zips
// to open (paths separated by colons, such as Pharo downloads of
// files.pharo.org): each must be unpacked and started with its own
// .sources, whether its image then runs the REPL or not.
//
// The images: the Console boots the image of ?slot= (the URL then says the
// image that runs, and so does the link to the world); an opened image
// becomes a slot of its own, never over another; Delete deletes the slot
// of the Console only (two slots); Images lists the slots, and starts
// another one; Save as makes a new slot.
//
// Settings, the CORS proxy of git's requests, is checked in contexts of
// their own, on any build: one without libgit2's smart-HTTP transport is
// given a manifest that says it has it, so that the page shows Settings.
// The site's default (pw.mjs serves a manifest whose gitProxyDefault is a
// dead local proxy) goes to the worker as null, and the start note names
// it; tabbing through the empty field of a proxy of one's own leaves the
// choice as it was; a proxy typed in is checked, shown with its origin,
// kept in localStorage and given to the worker (init.gitProxy, then
// "gitProxy"), also by the world page; None keeps 'none' and gives '',
// Default removes the key and gives null; a ?gitProxy= or #gitProxy= of
// the URL is ignored; without localStorage it holds for the session.  What
// the worker says of git's requests (its "git" messages) gives a note
// once, or why a request failed.  A clone through the proxy is
// git.spec.mjs's.
//
// The Console is the first of two tabs, Console and Notebook (whose checks
// are notebook.spec.mjs's): while the Notebook shows, Esc, Ctrl+C and
// Ctrl+L do nothing to the Console, and a drop on the page neither shows the
// Console's #drop nor opens an image.  No page may violate the
// Content-Security-Policy of index.html.

import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { run, dropFiles } from './lib/pw.mjs';
import { zip, imageZip } from './lib/zip.mjs';

const tmp = fs.mkdtempSync(path.join(process.env.TEST_DIR || os.tmpdir(), 'page-spec-'));
process.on('exit', () => fs.rmSync(tmp, { recursive: true, force: true }));

// The zips of the checks of Open, written once
const SOURCES_TAIL = '\r"page.spec.mjs: a .sources of its own"\r';
let zips = null;
function specZips(webDir) {
  if (zips) return zips;
  const stock = path.join(webDir, '..', 'image', 'stock'), base = 'Pharo12.0-SNAPSHOT-64bit-spec';
  const sources = fs.readdirSync(stock).find(f => f.endsWith('.sources'));
  zips = { base, own: path.join(tmp, 'spec12.zip'), cut: path.join(tmp, 'cut.zip'), noImage: path.join(tmp, 'no-image.zip'),
           damaged: path.join(tmp, 'damaged.zip'), ownSize: fs.statSync(path.join(stock, sources)).size + SOURCES_TAIL.length };
  const full = imageZip(stock, { base, folder: base, sourcesTail: SOURCES_TAIL });
  fs.writeFileSync(zips.own, full);
  fs.writeFileSync(zips.cut, full.subarray(0, full.length >> 1));
  fs.writeFileSync(zips.noImage, zip([{ name: 'README.txt', data: 'no image here' }, { name: 'Pharo.changes', data: 'x' }]));
  const image = Buffer.alloc(100000, 1);
  image.writeUInt32LE(68021, 0);
  fs.writeFileSync(zips.damaged, zip([{ name: 'Damaged.image', data: image, method: 0, crc: 1 }, { name: 'Damaged.changes', data: 'x' }]));
  return zips;
}
const esc = s => s.replace(/[.*+?^${}()|[\]\\]/g, '\\$&');

// The violations of the Content-Security-Policy, which an init script of
// each context reports through __cspViolation
const CSP_INIT = () => document.addEventListener('securitypolicyviolation', e => {
  if (window.__cspViolation) window.__cspViolation(e.violatedDirective + ' ' + (e.blockedURI || '') + ' at ' + location.href);
});

await run(async t => {
  const { page, check, assert, manifest } = t;
  const imageUrl = '/' + manifest.files.find(f => f.path === manifest.image).url;
  const changesUrl = '/' + manifest.files.find(f => f.path === manifest.image.replace(/\.image$/, '.changes')).url;
  const siteSources = manifest.files.find(f => f.path.endsWith('.sources'));
  const sourcesUrl = '/' + siteSources.url;
  // the size of the .sources that the image reads
  const sourcesSize = `(FileLocator imageDirectory / '${siteSources.path}') size`;

  const term = () => page.$eval('#term', e => e.textContent);
  const waitStatus = (st, timeout = 30000) =>
    page.waitForFunction(s => document.getElementById('status').dataset.state === s, st, { timeout });
  // text after the last mark, so earlier output never satisfies a check
  let markAt = 0;
  const mark = async () => { markAt = (await term()).length; };
  const since = async () => (await term()).slice(markAt);
  const waitSince = (re, timeout = 30000) =>
    page.waitForFunction(([src, fl, at]) => new RegExp(src, fl).test(document.getElementById('term').textContent.slice(at)),
                         [re.source, re.flags, markAt], { timeout });
  async function enter(text) {
    await mark();
    await page.fill('#line', text);
    await page.press('#line', 'Enter');
  }
  async function evalTo(text, re, timeout) {
    await enter(text);
    await waitSince(re, timeout);
    await waitStatus('waiting', timeout);
  }
  // waits for the prompt of a fresh VM
  const started = async (timeout = 90000) => {
    await waitStatus('waiting', timeout);
    await waitSince(/(^|\n)st> $/, timeout);
  };
  const reload = async () => { markAt = 0; await page.reload(); await started(); };
  // an evaluation runs: the page says so at once, the worker after a slice
  const waitBusy = () => page.waitForFunction(() => /^(running|busy)$/.test(document.getElementById('status').dataset.state));
  const requestsSince = n => t.requests.slice(n);
  // The page's confirm dialogs: onDialog(f) answers the next one with f,
  // accept() accepts it.  One listener for all, so that an answer that a
  // failed check left unused is replaced, never run twice; a dialog that no
  // check expects is dismissed
  let nextDialog = null;
  page.on('dialog', d => { const f = nextDialog; nextDialog = null; if (f) f(d); else d.dismiss(); });
  const onDialog = f => { nextDialog = f; };
  const accept = () => onDialog(d => d.accept());
  // another tab of the page, up to its first prompt
  async function tab() {
    const p = await t.context.newPage();
    t.watch(p);
    await p.goto(t.base + 'index.html');
    await p.waitForFunction(() => document.getElementById('status').dataset.state === 'waiting' &&
                            /(^|\n)st> $/.test(document.getElementById('term').textContent), null, { timeout: 90000 });
    return p;
  }
  async function evalIn(p, text, re, timeout = 30000) {
    const at = (await p.$eval('#term', e => e.textContent)).length;
    await p.fill('#line', text);
    await p.press('#line', 'Enter');
    await p.waitForFunction(([src, at]) => new RegExp(src).test(document.getElementById('term').textContent.slice(at)) &&
                            document.getElementById('status').dataset.state === 'waiting', [re.source, at], { timeout });
  }
  const saveAndWait = async () => {
    await page.evaluate(() => { document.getElementById('notice-text').textContent = ''; });
    await page.click('#save');
    await page.waitForFunction(() => /saved in this browser/.test(document.getElementById('notice-text').textContent) &&
                               !document.getElementById('notice').hidden, null, { timeout: 60000 });
  };

  // What the workers warn of (vm-worker.js passes on what the runtime and the
  // driver say, onDiag, as warnings) must not be an engine error or a
  // callback that threw, but while a check expects a crash
  const ENGINE_ERRORS = /RuntimeError|RangeError|Aborted|unreachable|signature_mismatch|unsupported syscall|^vm-driver: /;
  const diag = [];
  let crashing = false;
  const listen = p => p.on('worker', w => w.on('console', m => {
    if (!crashing && ENGINE_ERRORS.test(m.text())) diag.push(m.text());
  }));
  listen(page);
  t.context.on('page', listen);
  const csp = [];
  await t.context.exposeFunction('__cspViolation', s => { csp.push(s); });
  await t.context.addInitScript(CSP_INIT);
  // the notice, with its buttons, once it says what re matches
  const noticeSays = (p, re, timeout = 90000) =>
    p.waitForFunction(src => !document.getElementById('notice').hidden &&
                      new RegExp(src).test(document.getElementById('notice-text').textContent), re.source, { timeout });
  const buttons = p => p.evaluate(() => ['notice-action', 'notice-alt'].map(id => document.getElementById(id))
                                    .filter(b => !b.hidden).map(b => b.textContent));
  // the meta of the image saved in this browser that the Console runs (the
  // slot of its URL, vm-storage.js), or null
  const slotMeta = () => page.evaluate(async () => {
    const slot = window.PharoPage.bootChoice().slot;
    if (!slot) return null;
    const db = await new Promise((resolve, reject) => {
      const r = indexedDB.open('pharo-wasm', 1);
      r.onupgradeneeded = () => r.result.createObjectStore('files');
      r.onsuccess = () => resolve(r.result);
      r.onerror = () => reject(r.error);
    });
    try {
      return await new Promise(resolve => {
        const r = db.transaction('files').objectStore('files').get(slot === 'main' ? 'meta' : 'slot/' + slot + '/meta');
        r.onsuccess = () => resolve(r.result || null);
      });
    } finally { db.close(); }
  });
  // the slots saved in this browser, as vm-storage.js lists them, on page p
  const slotsOf = (p = page) => p.evaluate(() => PharoStorage.open().list());
  const choiceOf = (p = page) => p.evaluate(() => window.PharoPage.bootChoice());
  async function slotSays(pred, what, timeout = 30000) {
    let meta = null;
    for (const t0 = Date.now(); Date.now() - t0 < timeout; await page.waitForTimeout(200))
      if (pred(meta = await slotMeta())) return meta;
    throw new Error('the image saved in this browser is not ' + what + ': ' + JSON.stringify(meta));
  }

  // the texts of the status pill and of the notice, as they come
  await t.context.addInitScript(() => {
    window.statusLog = [];
    window.noticeLog = [];
    document.addEventListener('DOMContentLoaded', () => {
      for (const [id, log] of [['status-text', window.statusLog], ['notice-text', window.noticeLog]]) {
        const el = document.getElementById(id);
        if (el) new MutationObserver(() => log.push(el.textContent))
          .observe(el, { childList: true, characterData: true, subtree: true });
      }
    });
  });

  await check('the page loads, without cross-origin isolation or SharedArrayBuffer', async () => {
    await page.goto(t.base + 'index.html');
    assert(await page.title() === 'Pharo Console', 'title');
    const [isolated, sab] = await page.evaluate(() => [self.crossOriginIsolated, typeof SharedArrayBuffer]);
    assert(isolated === false && sab === 'undefined', `crossOriginIsolated ${isolated}, SharedArrayBuffer ${sab}`);
  });

  await check('progress reaches 100%, then the prompt appears', async () => {
    const t0 = Date.now();
    await started();
    const log = await page.evaluate(() => window.statusLog);
    const full = log.indexOf('Loading 100%'), starting = log.indexOf('Starting'), waiting = log.indexOf('Waiting for input');
    assert(full >= 0 && starting > full && waiting > starting, 'status ' + JSON.stringify(log.slice(0, 8)) + ' ... ' +
           JSON.stringify(log.slice(-4)));
    assert(log.filter(s => /^Loading \d+%$/.test(s)).length >= 5, 'progress shown');
    // (and the note of the git proxy of the site, on a build with git over HTTP)
    assert(/^("Git requests go through the proxy at [^"]*"\n)?st> $/.test(await term()), 'only the prompt: ' + JSON.stringify(await term()));
    console.log('  # prompt after ' + (Date.now() - t0) + ' ms');
  });

  await check('the Console is the first of two tabs, under the page\'s Content-Security-Policy', async () => {
    const tabs = await page.$$eval('[role="tab"]', l => l.map(e => [e.id, e.textContent.trim(), e.getAttribute('aria-selected')]));
    assert(JSON.stringify(tabs) === '[["tab-console","Console","true"],["tab-notebook","Notebook","false"]]', 'tabs ' + JSON.stringify(tabs));
    assert(await page.isVisible('#panel-console') && await page.isHidden('#panel-notebook'), 'the Console panel shows');
    assert(await page.$eval('#console', e => e.closest('#panel-console') !== null), 'the Console is in its panel');
    const meta = await page.$eval('meta[http-equiv="Content-Security-Policy"]', e => e.getAttribute('content'));
    assert(/default-src 'self'/.test(meta) && /script-src 'self' 'wasm-unsafe-eval'/.test(meta) && /object-src 'none'/.test(meta) &&
           /form-action 'none'/.test(meta), 'the policy: ' + meta);
    const vm = await page.$$eval('script[src]', l => l.map(e => e.getAttribute('src').replace(/\?.*/, '')));
    assert(JSON.stringify(vm) === JSON.stringify(['pwa.js', 'open-image.js', 'vm-storage.js', 'catalog.js', 'git-proxy.js', 'network-setting.js', 'interpreter-setting.js', 'images.js',
                                                  'channel-client.js', 'page.js', 'notebook-lib.js', 'notebook-st.js', 'nb-kernel.js', 'notebook.js']),
           'the scripts: ' + vm);
  });

  await check('3+4 and Enter gives 7; Transcript output', async () => {
    await evalTo('3+4', /\n7\nst> $/);
    assert(/^("[^"]*"\n)?st> 3\+4\n7\n/.test(await term()), 'input echoed after the prompt');
    await evalTo("Transcript show: 'hello'; cr. #shown", /hello\n#shown\nst> $/);
    // the form of the line submits nowhere (its form-action is 'none')
    await mark();
    await page.fill('#line', '5 * 5');
    await page.click('#send');
    await waitSince(/\n25\nst> $/);
    assert(page.url().split('?')[0] === t.base + 'index.html', 'the page went to ' + page.url());
  });

  await check('multi-line input with Shift+Enter', async () => {
    await mark();
    await page.fill('#line', '| a |');
    await page.press('#line', 'Shift+Enter');
    await page.keyboard.type('a := 6 * 7.');
    await page.press('#line', 'Shift+Enter');
    await page.keyboard.type('a');
    assert((await page.inputValue('#line')).split('\n').length === 3, 'newlines inserted');
    await page.press('#line', 'Enter');
    await waitSince(/\n42\nst> $/);
  });

  await check('history: ArrowUp recalls the last input', async () => {
    await page.focus('#line');
    await page.press('#line', 'ArrowUp');
    assert(await page.inputValue('#line') === '| a |\na := 6 * 7.\na', 'got ' + JSON.stringify(await page.inputValue('#line')));
    await page.press('#line', 'ArrowDown');
    assert(await page.inputValue('#line') === '', 'back to the empty draft');
  });

  await check('errors go to stderr, styled', async () => {
    await evalTo('nil foo', /MessageNotUnderstood[\s\S]*st> $/);
    assert(await page.$eval('#term', e => [...e.querySelectorAll('.err')].some(s => /^Error: MessageNotUnderstood/.test(s.textContent))),
           'error text in an .err span');
  });

  await check('Stop during an endless loop prints Interrupted.', async () => {
    await enter('[true] whileTrue');
    await waitStatus('busy');
    await page.waitForTimeout(300);
    const t1 = Date.now();
    await page.click('#stop');
    await waitSince(/Interrupted\.\n/, 5000);
    await waitStatus('waiting');
    console.log('  # stopped in ' + (Date.now() - t1) + ' ms');
    await evalTo('3 + 4', /\n7\nst> $/);
  });

  await check('Esc stops too', async () => {
    await enter('1 to: SmallInteger maxVal do: [ :i | ]');
    await waitStatus('busy');
    await page.press('#line', 'Escape');
    await waitSince(/Interrupted\.\n/, 5000);
    await waitStatus('waiting');
  });

  await check('Stop in a long primitive that never yields restarts the worker', async () => {
    // findString: in a long string is one primitive, without a single check
    // for interrupts: no slices end, no messages come, and the 3 s watchdog
    // replaces the worker
    await enter("(String new: 1000000 withAll: $a) findString: (String new: 8000 withAll: $a), 'b' startingAt: 1");
    await waitBusy();
    await page.waitForTimeout(500);
    const t1 = Date.now();
    await page.click('#stop');
    await waitSince(/VM restarted \(unsaved changes lost\)"\n[\s\S]*st> $/, 90000);
    await waitStatus('waiting');
    const ms = Date.now() - t1;
    console.log('  # replaced in ' + ms + ' ms');
    assert(ms >= 2900, 'not before the 3 s watchdog');
    await evalTo('5 + 5', /\n10\nst> $/);
  });

  await check('a Delay shows Sleeping, then the result', async () => {
    await enter('(Delay forSeconds: 2) wait. #woke');
    await waitStatus('sleeping', 5000);
    await waitSince(/#woke\nst> $/, 10000);
    await waitStatus('waiting');
  });

  // the slot of the first save
  let first = null;
  await check('Save, reload: the image comes from IndexedDB, with its marker', async () => {
    await evalTo('Smalltalk at: #PageMarker put: 777', /\n777\nst> $/);
    await mark();
    await saveAndWait();
    // the REPL answers in a slice after the one that saved
    await waitSince(/\na SnapshotOperation\nst> $/);
    assert(!(await page.isDisabled('#reset')), 'Reset enabled');
    // the first save makes a slot of its own, never main (a tab of an
    // earlier build would save over main), which the URL and the world's
    // link say
    first = (await choiceOf()).slot;
    assert(first && first !== 'main' && page.url().endsWith('/index.html?slot=' + first), 'the URL ' + page.url());
    assert(await page.getAttribute('#world', 'href') === 'world.html?slot=' + first, 'the world link ' + await page.getAttribute('#world', 'href'));
    const n = t.requests.length;
    await reload();
    const served = requestsSince(n);
    assert(!served.includes(imageUrl) && !served.includes(changesUrl), 'not fetched again: ' + served.join(' '));
    assert(served.includes(sourcesUrl), 'the .sources is fetched');
    assert(/Started the image saved in this browser/.test(await term()), 'note: ' + JSON.stringify(await term()));
    await evalTo('Smalltalk at: #PageMarker', /\n777\nst> $/);
  });

  await check('Esc while Starting (before the first prompt) restarts nothing', async () => {
    const p = await t.context.newPage();
    t.watch(p);
    try {
      await p.goto(t.base + 'index.html');
      // Esc as soon as the page says Starting
      await p.waitForFunction(() => {
        if (document.getElementById('status').dataset.state !== 'starting') return false;
        document.dispatchEvent(new KeyboardEvent('keydown', { key: 'Escape', bubbles: true }));
        return true;
      }, null, { timeout: 90000, polling: 5 });
      await p.waitForFunction(() => document.getElementById('status').dataset.state === 'waiting', null, { timeout: 90000 });
      await p.waitForTimeout(3500);                 // past the watchdog
      const text = await p.$eval('#term', e => e.textContent);
      assert(!/VM restarted/.test(text) && /(^|\n)st> $/.test(text), 'term ' + JSON.stringify(text));
    } finally { await p.close(); }
  });

  await check('while the Notebook tab shows, Esc, Ctrl+C, Ctrl+L and a drop do nothing to the Console', async () => {
    // a context of its own: the tab shown is kept in its localStorage
    const context = await t.browser.newContext();
    try {
      await context.exposeFunction('__cspViolation', s => { csp.push(s); });
      await context.addInitScript(CSP_INIT);
      const p = await context.newPage();
      t.watch(p);
      listen(p);
      await p.goto(t.base + 'index.html');
      await p.waitForFunction(() => document.getElementById('status').dataset.state === 'waiting' &&
                              /(^|\n)st> $/.test(document.getElementById('term').textContent), null, { timeout: 90000 });
      const shown = sel => p.evaluate(sel => {
        const e = document.querySelector(sel);
        return !!e && e.getClientRects().length > 0 && getComputedStyle(e).visibility !== 'hidden';
      }, sel);
      const st = () => p.$eval('#status', e => e.dataset.state);
      await p.fill('#line', '[true] whileTrue');
      await p.press('#line', 'Enter');
      await p.waitForFunction(() => document.getElementById('status').dataset.state === 'busy');
      await p.click('#tab-notebook');
      assert(!(await shown('#status')) && !(await shown('#panel-console')) && await shown('#panel-notebook'), 'the Notebook shows');
      const text = await p.$eval('#term', e => e.textContent);
      await p.focus('#tab-notebook');
      for (const key of ['Escape', 'Control+c', 'Control+l']) await p.keyboard.press(key);
      await p.waitForTimeout(1000);
      assert(await st() === 'busy', 'the Console was stopped: ' + await st());
      assert(await p.$eval('#term', e => e.textContent) === text, 'the terminal changed');
      // a drop of a zip on the page: no #drop, no Open
      const z = specZips(t.webDir);
      const d = await dropFiles(p, [z.noImage]);
      assert(!d.shown && d.hidden, 'the drop ' + JSON.stringify(d));
      await p.waitForTimeout(1000);
      assert(!/no-image\.zip/.test(await p.textContent('#notice-text')), 'opened: ' + await p.textContent('#notice-text'));
      // back on the Console, Esc stops it
      await p.click('#tab-console');
      assert(await shown('#status') && await shown('#panel-console'), 'the Console shows');
      await p.focus('#line');
      await p.keyboard.press('Escape');
      await p.waitForFunction(at => /Interrupted\.\n/.test(document.getElementById('term').textContent.slice(at)), text.length,
                              { timeout: 5000 });
      await p.waitForFunction(() => document.getElementById('status').dataset.state === 'waiting', null, { timeout: 5000 });
      await p.close();
    } finally { await context.close(); }
  });

  await check('two tabs: once one saves, the other says so and stores no .changes over it', async () => {
    // the image of the slot reads its sources at offsets of its own .changes
    const b = await tab();
    try {
      assert(/Started the image saved in this browser/.test(await b.$eval('#term', e => e.textContent)), 'b from the slot');
      await evalTo("Object compile: 'tabProbeP ^ ''the source of this tab''' classified: 'spec'. #p", /\n#p\nst> $/);
      await saveAndWait();
      await waitStatus('waiting');
      await evalIn(b, "Object compile: 'tabProbeQ ^ ''the other tab wrote this, at the same offset''' classified: 'spec'. #q",
                   /\n#q\nst> $/);
      await b.waitForFunction(() => /Another tab has replaced/.test(document.getElementById('notice-text').textContent) &&
                              !document.getElementById('notice').hidden, null, { timeout: 15000 });
      assert(await b.textContent('#notice-action') === 'Save', 'b offers Save');
    } finally { await b.close(); }
    await reload();
    await evalTo('(Object >> #tabProbeP) sourceCode', /\nst> $/);
    assert(/'tabProbeP \^ ''the source of this tab'''\nst> $/.test(await since()), 'the source ' + JSON.stringify(await since()));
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
    const byName = {};
    for (const d of files) {
      byName[d.suggestedFilename()] = path.join(tmp, t.name + '-' + d.suggestedFilename());
      await d.saveAs(byName[d.suggestedFilename()]);
    }
    const image = byName['Pharo.image'], changes = byName['Pharo.changes'];
    assert(image && changes, 'names ' + Object.keys(byName));
    assert(fs.statSync(image).size >= 50e6, 'image of ' + fs.statSync(image).size + ' bytes');
    assert(fs.statSync(changes).size > 0, 'a .changes');
    downloaded = { image, changes };
  });

  await check('Save as makes a slot of its own; Images lists both and starts the other; ?slot= boots one; Delete deletes it alone', async () => {
    assert((await choiceOf()).slot === first, 'the Console runs the first slot: ' + JSON.stringify(await choiceOf()));
    await evalTo('Smalltalk at: #CopyMarker put: 5', /\n5\nst> $/);
    let asked = null;
    onDialog(d => { asked = [d.type(), d.message(), d.defaultValue()]; d.accept('Spec copy'); });
    await page.evaluate(() => { document.getElementById('notice-text').textContent = ''; });
    await page.click('#save-as');
    await noticeSays(page, /^The image is saved in this browser as 'Spec copy' \(/, 60000);
    await waitStatus('waiting');
    assert(asked && asked[0] === 'prompt' && asked[1] === 'Save as a new image named', 'asked ' + JSON.stringify(asked));
    assert(await page.textContent('#notice-action') === 'Rename', 'Rename offered');
    const copy = (await choiceOf()).slot;
    assert(copy && copy !== first && page.url().endsWith('?slot=' + copy), 'bound to a new slot: ' + copy + ' ' + page.url());
    let all = await slotsOf();
    assert(all.length === 2 && all.some(s => s.slot === first) && all.some(s => s.slot === copy && s.name === 'Spec copy'),
           'two slots: ' + JSON.stringify(all.map(s => [s.slot, s.name])));

    // Images: both, the one that runs said so; Open starts the other
    await page.click('#images');
    await page.waitForSelector('#images-dialog[open] #images-saved li[data-slot]', { timeout: 10000 });
    const rows = await page.$$eval('#images-saved li[data-slot]', l => l.map(li => [li.dataset.slot,
      li.querySelector('.name').textContent, !!li.querySelector('.badge'), li.querySelector('[data-act="other"]').getAttribute('href')]));
    assert(rows.length === 2 && rows.some(r => r[0] === copy && r[2] && r[3] === 'world.html?slot=' + copy) &&
           rows.some(r => r[0] === first && !r[2]), 'rows ' + JSON.stringify(rows));
    const fresh = await page.$$eval('#images-fresh [data-fresh]', l => l.map(b => b.dataset.fresh));
    assert(fresh.length === (manifest.images || [1]).length, 'the fresh images ' + JSON.stringify(fresh));
    await mark();
    await page.click('#images-saved li[data-slot="' + first + '"] [data-act="open"]');
    await waitSince(/Started the image saved in this browser[^\n]*\n[\s\S]*st> $/, 90000);
    await waitStatus('waiting');
    assert(await page.$eval('#images-dialog', d => !d.open), 'the dialog closed');
    assert((await choiceOf()).slot === first && page.url().endsWith('?slot=' + first), 'the first again: ' + page.url());
    await evalTo('Smalltalk at: #CopyMarker ifAbsent: [ #none ]', /\n#none\nst> $/);

    // ?slot= of another tab boots that one; its Delete deletes it alone
    const b = await t.context.newPage();
    t.watch(b);
    try {
      await b.goto(t.base + 'index.html?slot=' + copy);
      await b.waitForFunction(() => document.getElementById('status').dataset.state === 'waiting' &&
                              /(^|\n)st> $/.test(document.getElementById('term').textContent), null, { timeout: 90000 });
      assert(/"Started the image saved in this browser on [^"]*: 'Spec copy' \(Pharo [\d.]+\)\."/.test(await b.$eval('#term', e => e.textContent)),
             'the note ' + JSON.stringify(await b.$eval('#term', e => e.textContent)));
      await evalIn(b, 'Smalltalk at: #CopyMarker ifAbsent: [ #none ]', /\n5\nst> $/);
      b.once('dialog', d => { asked = d.message(); d.accept(); });
      await b.click('#reset');
      await b.waitForFunction(() => /"Deleted the image saved in this browser \('Spec copy'\)\."[\s\S]*st> $/.test(
        document.getElementById('term').textContent), null, { timeout: 90000 });
      assert(asked === "Delete 'Spec copy' from this browser, and start again?", 'asked ' + asked);
      all = await slotsOf();
      assert(all.length === 1 && all[0].slot === first, 'the first is left: ' + JSON.stringify(all.map(s => s.slot)));
      await b.waitForFunction(() => document.getElementById('status').dataset.state === 'waiting', null, { timeout: 30000 });
      assert(!/[?&]slot=/.test(b.url()) || b.url().endsWith('?slot=' + first), 'the URL ' + b.url());
      await evalIn(b, 'Smalltalk at: #PageMarker', /\n777\nst> $/);
    } finally { await b.close(); }
  });

  await check('Reset deletes the saved image and starts the original one', async () => {
    const n = t.requests.length;
    await mark();
    accept();
    await page.click('#reset');
    await waitSince(/Deleted the image saved in this browser[\s\S]*st> $/, 90000);
    await waitStatus('waiting');
    assert(requestsSince(n).includes(imageUrl), 'the image is fetched again');
    assert(await page.isDisabled('#reset'), 'nothing to reset');
    await evalTo('Smalltalk at: #PageMarker ifAbsent: [ #none ]', /\n#none\nst> $/);
  });

  await check('Open starts the downloaded image and keeps it once it prompts, also across a reload', async () => {
    assert(downloaded, 'nothing downloaded');
    await mark();
    accept();                             // what was evaluated since the start is lost
    await page.setInputFiles('#open-file', [downloaded.image, downloaded.changes]);
    await waitSince(/"Started the opened image, [^"]*Pharo\.image, with the \.sources of this site, [^"]*\."\n[\s\S]*st> $/, 90000);
    await waitStatus('waiting');
    await noticeSays(page, /The opened image is now kept in this browser/, 30000);
    assert(!(await page.isDisabled('#reset')), 'Reset enabled');
    await evalTo('Smalltalk at: #PageMarker', /\n777\nst> $/);
    const n = t.requests.length;
    await reload();
    assert(!requestsSince(n).includes(imageUrl), 'restored, not fetched');
    await evalTo('Smalltalk at: #PageMarker', /\n777\nst> $/);
  });

  await check('an opened image that does not start is not kept: Restart starts the saved image', async () => {
    assert(downloaded, 'nothing downloaded');
    const broken = path.join(tmp, t.name + '-broken.image');
    fs.writeFileSync(broken, fs.readFileSync(downloaded.image).subarray(0, 1 << 20));
    const was = (await choiceOf()).slot, kept = (await slotsOf()).find(s => s.slot === was);
    assert(kept && kept.name, 'the Console runs a slot: ' + JSON.stringify(await choiceOf()));
    crashing = true;
    try {
      await mark();
      accept();                           // (what was evaluated since the last save is lost)
      await page.setInputFiles('#open-file', [broken]);
      await waitStatus('crashed', 90000);
      await noticeSays(page, /^The opened image did not start; it was not kept\.$/, 5000);
      assert(JSON.stringify(await buttons(page)) === '["Restart"]', 'buttons ' + JSON.stringify(await buttons(page)));
      // the saved image is still there: Delete may delete it, and says
      // which; another upload asks nothing (no VM runs, nothing is lost),
      // and fails the same way
      assert(!(await page.isDisabled('#reset')), 'Delete is disabled');
      let asked = null;
      onDialog(d => { asked = d.message(); d.dismiss(); });
      await page.click('#reset');
      assert(asked === "Delete '" + kept.name + "' from this browser, and start again?", 'Delete asked ' + JSON.stringify(asked));
      assert((await slotsOf()).some(s => s.slot === kept.slot), 'nothing deleted');
      asked = null;
      onDialog(d => { asked = d.message(); d.dismiss(); });
      const at = await page.evaluate(() => window.statusLog.length);
      await page.setInputFiles('#open-file', [broken]);
      await page.waitForFunction(at => window.statusLog.slice(at).includes('Crashed'), at, { timeout: 90000 });
      onDialog(null);
      assert(asked === null, 'asked ' + JSON.stringify(asked));
      await mark();
      await page.click('#notice-action');
      await waitSince(/Started the image saved in this browser[\s\S]*st> $/, 90000);
      await waitStatus('waiting');
    } finally { crashing = false; }
    await evalTo('Smalltalk at: #PageMarker', /\n777\nst> $/);
  });

  await check('what cannot be opened: the notice says why, offers another, and the session goes on', async () => {
    const z = specZips(t.webDir);
    for (const [file, re] of [[z.cut, /^cut\.zip is not a zip file, or not a whole one/],
                              [z.noImage, /^no-image\.zip holds no \.image file\.$/],
                              [z.damaged, /^damaged\.zip: Damaged\.image is damaged \(its CRC-32 does not match\)$/]]) {
      await page.evaluate(() => { document.getElementById('notice-text').textContent = ''; });
      accept();                           // (a zip of an image asks before it unpacks)
      await page.setInputFiles('#open-file', file);
      await noticeSays(page, re, 30000);
      assert(JSON.stringify(await buttons(page)) === '["Open another"]', 'buttons ' + JSON.stringify(await buttons(page)));
      assert(await page.$eval('#status', e => e.dataset.state) === 'waiting', 'the VM goes on');
    }
    onDialog(null);
    await evalTo('Smalltalk at: #PageMarker', /\n777\nst> $/);
  });

  await check('Open a Pharo zip: unpacked, with the progress; started with its own .sources; kept once it prompts', async () => {
    const z = specZips(t.webDir), before = await choiceOf();
    await mark();
    let asked = null;
    onDialog(d => { asked = d.message(); d.accept(); });
    await page.evaluate(() => { window.noticeLog.length = 0; });
    const n = t.requests.length;
    await page.setInputFiles('#open-file', z.own);
    await waitSince(new RegExp('"Starting ' + esc(z.base) + '\\.image from spec12\\.zip…"\\n[\\s\\S]*' +
                               '"Started the opened image, ' + esc(z.base) + '\\.image\\."\\n[\\s\\S]*st> $'), 90000);
    await waitStatus('waiting');
    assert(asked === 'Open ' + z.base + '.image as a new image? What you did since the last save is lost.',
           'asked ' + JSON.stringify(asked));
    // kept with its .sources (a stock image of a site with the world is
    // offered the preparation instead of the notice that says so), in a
    // slot of its own: the one before is still there
    await slotSays(m => m && m.sourcesName === siteSources.path && m.sourcesSize === z.ownSize && m.imageSize > 50e6,
                   'the opened one, with its .sources');
    const now = await choiceOf();
    assert(now.slot && now.slot !== before.slot && (await slotsOf()).some(s => s.slot === before.slot),
           'a new slot: ' + JSON.stringify([before, now, await slotsOf()]));
    await noticeSays(page, /The opened image is now kept in this browser|This image cannot open the Pharo world yet/, 30000);
    const log = await page.evaluate(() => window.noticeLog);
    assert(log.some(s => /^Unpacking spec12\.zip… [1-9]\d?%$/.test(s)) && log.includes('Unpacking spec12.zip… 100%'),
           'progress ' + JSON.stringify(log.slice(0, 6)));
    const served = requestsSince(n);
    assert(![imageUrl, changesUrl, sourcesUrl].some(u => served.includes(u)), 'fetched ' + served.join(' '));
    await evalTo(sourcesSize, new RegExp('\\n' + z.ownSize + '\\nst> $'));
    await evalTo('(Object >> #printString) sourceCode lines first', /\n'printString'\nst> $/);
    await evalTo('Smalltalk at: #PageMarker ifAbsent: [ #none ]', /\n#none\nst> $/);
  });

  await check('reload: the opened image boots from IndexedDB, with its own .sources', async () => {
    const z = specZips(t.webDir);
    const n = t.requests.length;
    await reload();
    const served = requestsSince(n);
    assert(![imageUrl, changesUrl, sourcesUrl].some(u => served.includes(u)), 'fetched ' + served.join(' '));
    assert(/Started the image saved in this browser/.test(await term()), 'from the slot');
    await evalTo(sourcesSize, new RegExp('\\n' + z.ownSize + '\\nst> $'));
  });

  await check('a drop of the downloaded image, its .changes and the .sources of the site opens it; that .sources is not kept', async () => {
    assert(downloaded, 'nothing downloaded');
    await mark();
    accept();                             // (what was evaluated since the last save is lost)
    const d = await dropFiles(page, [downloaded.image, downloaded.changes,
                                     path.join(t.webDir, '..', 'image', 'stock', siteSources.path)]);
    assert(d.shown && d.took && d.hidden, 'the drop ' + JSON.stringify(d));
    await waitSince(new RegExp('"Starting [^"]*Pharo\\.image with [^"]*Pharo\\.changes and ' + esc(siteSources.path) + '…"\\n' +
                               '[\\s\\S]*"Started the opened image, [^"]*Pharo\\.image\\."\\n[\\s\\S]*st> $'), 90000);
    await waitStatus('waiting');
    await noticeSays(page, /The opened image is now kept in this browser/, 30000);
    await slotSays(m => m && !m.sources && m.sourcesName === siteSources.path, 'without a .sources of its own');
    await evalTo('Smalltalk at: #PageMarker', /\n777\nst> $/);
    const n = t.requests.length;
    await reload();
    assert(requestsSince(n).includes(sourcesUrl) && !requestsSince(n).includes(imageUrl), 'restored, with the .sources of the site');
    await evalTo(sourcesSize, new RegExp('\\n' + siteSources.size + '\\nst> $'));
  });

  await check('File in button and dropping a .st file on the Console file it into the running image', async () => {
    const st1 = path.join(tmp, t.name + '-filein1.st');
    const st2 = path.join(tmp, t.name + '-filein2.st');
    fs.writeFileSync(st1, 'Smalltalk at: #ConsoleFileIn1 put: 41!\n');
    fs.writeFileSync(st2, 'Smalltalk at: #ConsoleFileIn2 put: 42!\n');
    await mark();
    await page.setInputFiles('#file-in-input', st1);
    await waitSince(/CodeImporter evaluateFileNamed: '\/pharo\/[^']*filein1\.st'[\s\S]*st> $/, 30000);
    await waitStatus('waiting');
    await evalTo('Smalltalk at: #ConsoleFileIn1', /\n41\nst> $/);
    await mark();
    const d = await dropFiles(page, [st2]);
    assert(d.shown && d.took && d.hidden, 'the .st drop ' + JSON.stringify(d));
    await waitSince(/CodeImporter evaluateFileNamed: '\/pharo\/[^']*filein2\.st'[\s\S]*st> $/, 30000);
    await waitStatus('waiting');
    await evalTo('Smalltalk at: #ConsoleFileIn2', /\n42\nst> $/);
    // a quote in the name is doubled in the literal; a control character
    // would end the line of the REPL: it becomes _
    await mark();
    await page.setInputFiles('#file-in-input', [
      { name: "o'filein3.st", mimeType: 'text/plain', buffer: Buffer.from('Smalltalk at: #ConsoleFileIn3 put: 43!\n') },
      { name: 'filein\t4.st', mimeType: 'text/plain', buffer: Buffer.from('Smalltalk at: #ConsoleFileIn4 put: 44!\n') }]);
    await waitSince(/\{ '\/pharo\/o''filein3\.st'\. '\/pharo\/filein_4\.st' \} do: \[ :p \| CodeImporter evaluateFileNamed: p \][\s\S]*st> $/, 30000);
    await waitStatus('waiting');
    await evalTo('(Smalltalk at: #ConsoleFileIn3) + (Smalltalk at: #ConsoleFileIn4)', /\n87\nst> $/);
  });

  // An image without OSWindow-Web, the stock one of the build, is offered
  // the preparation for the world page
  const stock = path.join(t.webDir, '..', 'image', 'stock');
  const stockImage = manifest.world && fs.existsSync(stock) && fs.readdirSync(stock).find(f => f.endsWith('.image'));
  if (stockImage) await check('Prepare for the world: an opened stock image gets OSWindow-Web, saved', async () => {
    assert(await page.isHidden('#world') === false, 'the world image links to the world');
    await mark();
    accept();                           // (what was evaluated since the last save is lost)
    await page.setInputFiles('#open-file', [path.join(stock, stockImage), path.join(stock, stockImage.replace(/\.image$/, '.changes'))]);
    await waitSince(/Started the opened image[\s\S]*st> $/, 90000);
    await waitStatus('waiting');
    await page.waitForFunction(() => /cannot open the Pharo world/.test(document.getElementById('notice-text').textContent));
    assert(await page.isHidden('#world'), 'no world link yet');
    await page.click('#notice-action');
    await page.waitForFunction(() => /saved in this browser/.test(document.getElementById('notice-text').textContent),
                               null, { timeout: 120000 });
    assert(await page.isVisible('#world'), 'the world link is shown');
    await waitStatus('waiting');
    await evalTo('Smalltalk hasClassNamed: #OSWebDriver', /\ntrue\nst> $/);
  });

  await check('a saved image that does not start: the notice offers to delete it next to Restart', async () => {
    // the image of the slot of the Console, cut short, as by a broken save
    const broken = (await choiceOf()).slot;
    assert(broken, 'the Console runs no slot: ' + JSON.stringify(await choiceOf()));
    await page.evaluate(async key => {
      const db = await new Promise((resolve, reject) => {
        const r = indexedDB.open('pharo-wasm', 1);
        r.onsuccess = () => resolve(r.result);
        r.onerror = () => reject(r.error);
      });
      const blob = await new Promise(resolve => {
        const r = db.transaction('files').objectStore('files').get(key);
        r.onsuccess = () => resolve(r.result);
      });
      // a Blob of its own: Firefox stores a slice of a stored Blob whole
      const cut = new Blob([await blob.slice(0, 1 << 20).arrayBuffer()]);
      await new Promise((resolve, reject) => {
        const tx = db.transaction('files', 'readwrite');
        tx.objectStore('files').put(cut, key);
        tx.oncomplete = resolve;
        tx.onabort = () => reject(tx.error);
      });
      db.close();
    }, broken === 'main' ? 'Pharo.image' : 'slot/' + broken + '/Pharo.image');
    crashing = true;
    try {
      markAt = 0;
      await page.reload();
      await page.waitForFunction(() => /^(crashed|exited)$/.test(document.getElementById('status').dataset.state),
                                 null, { timeout: 90000 });
      await noticeSays(page, /^The image saved in this browser did not start\.$/, 5000);
      assert(JSON.stringify(await buttons(page)) === '["Restart","Delete it"]',
             'buttons ' + JSON.stringify(await buttons(page)));
      await mark();
      accept();
      await page.click('#notice-alt');
      await waitSince(/Deleted the image saved in this browser[\s\S]*st> $/, 90000);
      await waitStatus('waiting');
    } finally { crashing = false; }
    // that slot alone is gone; the Console starts the image saved last of
    // the others
    const left = await slotsOf();
    assert(!left.some(s => s.slot === broken) && left.length > 0, 'the slots ' + JSON.stringify(left.map(s => s.slot)));
    assert((await choiceOf()).slot === left[0].slot, 'the Console runs ' + JSON.stringify(await choiceOf()));
    assert(/Started the image saved in this browser/.test(await since()), 'from a slot: ' + JSON.stringify(await since()));
    await evalTo('3 + 4', /\n7\nst> $/);
  });

  await check('Delete all: a fresh image not saved goes on; with the image that runs among them, the question says so', async () => {
    const id = manifest.imageId || (manifest.images && manifest.images[0].id) || 'default';
    let asked = null;
    onDialog(d => { asked = d.message(); d.accept(); });
    await mark();
    await page.click('#images');
    await page.waitForSelector('#images-dialog[open] #images-fresh [data-fresh]', { timeout: 10000 });
    await page.click('#images-fresh [data-fresh="' + id + '"]');
    await waitSince(/Restarting…"\n[\s\S]*st> $/, 90000);
    await waitStatus('waiting');
    assert((await choiceOf()).fresh === id, 'a fresh image: ' + JSON.stringify(await choiceOf()));
    await evalTo('Smalltalk at: #DeleteAllMarker put: 9', /\n9\nst> $/);
    const n = (await slotsOf()).length;
    assert(n > 0, 'slots to delete');
    asked = null;
    onDialog(d => { asked = d.message(); d.accept(); });
    await mark();
    await page.click('#images');
    await page.waitForSelector('#images-dialog[open] #images-delete-all:not([hidden])', { timeout: 10000 });
    await page.click('#images-delete-all');
    await waitSince(/"Deleted every image saved in this browser; the image that runs here was not saved, and goes on\."/, 30000);
    assert(asked === 'Delete every image saved in this browser (' + n + ')?', 'asked ' + JSON.stringify(asked));
    assert(!(await since()).includes('Restarting'), 'not restarted: ' + JSON.stringify(await since()));
    assert((await slotsOf()).length === 0, 'every slot deleted');
    assert((await choiceOf()).fresh === id, 'still the fresh image: ' + JSON.stringify(await choiceOf()));
    if (await page.$eval('#images-dialog', d => d.open)) await page.click('#images-close');
    await waitStatus('waiting');
    await evalTo('Smalltalk at: #DeleteAllMarker', /\n9\nst> $/);
    // saved, it runs a slot: Delete all names it (and is dismissed here)
    await saveAndWait();
    await waitStatus('waiting');
    const now = await choiceOf(), name = (await slotsOf()).find(s => s.slot === now.slot).name;
    asked = null;
    onDialog(d => { asked = d.message(); d.dismiss(); });
    await page.click('#images');
    await page.waitForSelector('#images-dialog[open] #images-delete-all:not([hidden])', { timeout: 10000 });
    await page.click('#images-delete-all');
    assert(asked === "Delete every image saved in this browser (1)? '" + name + "', which runs here, is one of them: " +
           'it starts again, and what it did since it was last saved is lost.', 'asked ' + JSON.stringify(asked));
    assert((await slotsOf()).length === 1, 'nothing deleted');
    await page.click('#images-close');
    onDialog(null);
    await evalTo('Smalltalk at: #DeleteAllMarker', /\n9\nst> $/);
  });

  if (t.shots) {
    await page.click('#clear');
    await evalTo('3 + 4', /\n7\nst> $/);
    await evalTo('100 factorial printString size', /\n158\nst> $/);
    await evalTo("'Hello from WebAssembly' reversed", /\nst> $/);
    await evalTo('(1 to: 10) collect: [ :i | i * i ]', /\nst> $/);
    await evalTo('Smalltalk vm architectureName', /'wasm64'\nst> $/);
    await evalTo('1/0', /ZeroDivide[\s\S]*st> $/);
    await page.fill('#line', '(1 to: 5) inject: 0 into: [ :a :b | a + b ]');
    if (await page.isVisible('#notice')) await page.click('#notice-close');
    await page.mouse.move(0, 0);
    for (const scheme of ['light', 'dark']) {
      await page.emulateMedia({ colorScheme: scheme });
      await page.setViewportSize({ width: 1280, height: 800 });
      await page.waitForTimeout(400);             // let colour transitions finish
      await page.screenshot({ path: t.shot(`console-${scheme}-1280.png`) });
      await page.setViewportSize({ width: 360, height: 740 });
      await page.waitForTimeout(200);
      await page.screenshot({ path: t.shot(`console-${scheme}-360.png`) });
    }
    await page.fill('#line', '');
    await page.emulateMedia({ colorScheme: 'light' });
    await page.setViewportSize({ width: 1280, height: 800 });
  }

  await check('dark and light: prefers-color-scheme, and the theme button over it', async () => {
    const bg = () => page.evaluate(() => getComputedStyle(document.body).backgroundColor);
    await page.emulateMedia({ colorScheme: 'light' });
    const light = await bg();
    await page.emulateMedia({ colorScheme: 'dark' });
    const dark = await bg();
    assert(light !== dark && light !== 'rgba(0, 0, 0, 0)' && dark !== 'rgba(0, 0, 0, 0)', `backgrounds ${light} ${dark}`);
    await page.click('#theme');                   // light, whatever the system says
    assert(await bg() === light && await page.textContent('#theme-label') === 'Light', 'theme light');
    await page.click('#theme');
    await page.emulateMedia({ colorScheme: 'light' });
    assert(await bg() === dark && await page.textContent('#theme-label') === 'Dark', 'theme dark');
    await page.click('#theme');
    assert(await bg() === light && await page.textContent('#theme-label') === 'System', 'theme system');
  });

  await check('Clear and Ctrl+L keep the prompt', async () => {
    const onlyPrompt = () => page.waitForFunction(() => document.getElementById('term').textContent === 'st> ',
                                                  null, { timeout: 5000 });
    await page.click('#clear');
    await onlyPrompt();
    await evalTo('2 + 2', /\n4\nst> $/);
    assert(await term() === 'st> 2 + 2\n4\nst> ', 'the input after the prompt: ' + JSON.stringify(await term()));
    await page.press('#line', 'Control+l');
    await onlyPrompt();
  });

  await check('long output streams and stays capped', async () => {
    await page.click('#clear');
    await enter('1 to: 30000 do: [ :i | Transcript show: i printString; cr ]. #done');
    await waitSince(/\n29999\n30000\n#done\nst> $/, 120000);
    await waitStatus('waiting');
    const n = await page.$eval('#term', e => e.textContent.split('\n').length);
    assert(n <= 20001, 'terminal capped at 20000 lines, has ' + n);
    await page.click('#clear');
    await evalTo('1 + 1', /\n2\nst> $/);
  });

  await check('more than 1 MiB of output: the page acks what it rendered, and the VM goes on to the end', async () => {
    // the worker pauses the VM above 1 MiB of output not acked: without the
    // acks of the page the Console would stall for good
    await page.click('#clear');
    const t1 = Date.now();
    await enter("1 to: 20000 do: [ :i | Transcript show: (i printPaddedWith: $0 to: 10) , (String new: 89 withAll: $x); cr ]. #done");
    await waitSince(/\n0000019999x{89}\n0000020000x{89}\n#done\nst> $/, 90000);
    await waitStatus('waiting');
    console.log('  # 2 MB in ' + (Date.now() - t1) + ' ms');
    const [n, c] = await page.$eval('#term', e => [e.textContent.split('\n').length, e.textContent.length]);
    assert(n <= 20001 && c <= 2000000, `terminal capped at 20000 lines and 2 MB, has ${n} lines, ${c} characters`);
    await page.click('#clear');
    await evalTo('1 + 1', /\n2\nst> $/);
  });

  await check('Clear while 1 MiB of output waits to be rendered acks it, and the VM goes on to the end', async () => {
    // The page's frames are held, so that the output piles up unrendered,
    // and so unacked, until the worker pauses the VM at 1 MiB.  Clear then
    // drops it: unless it acks what it dropped, the worker never resumes the
    // VM.  The page's posts to its worker and what the worker sends are
    // counted on the way (its prototype, which the page's worker uses).
    await page.click('#clear');
    await page.waitForFunction(() => document.getElementById('term').textContent === 'st> ', null, { timeout: 5000 });
    await page.evaluate(() => {
      const T = window.clearCheck = { frames: [], raf: window.requestAnimationFrame, post: Worker.prototype.postMessage,
                                      out: 0, acked: 0, counting: false };
      window.requestAnimationFrame = f => { T.frames.push(f); return -1; };
      Worker.prototype.postMessage = function (m, ...rest) {
        if (!T.counting) {
          T.counting = true;
          this.addEventListener('message', e => { if (e.data && e.data.type === 'output') T.out += e.data.text.length; });
        }
        if (m && m.type === 'ack') T.acked += m.chars;
        return T.post.call(this, m, ...rest);
      };
    });
    const counts = () => page.evaluate(() => ({ out: window.clearCheck.out, acked: window.clearCheck.acked }));
    const release = () => page.evaluate(() => {
      const T = window.clearCheck;
      window.requestAnimationFrame = T.raf;
      Worker.prototype.postMessage = T.post;
      for (const f of T.frames.splice(0)) f(performance.now());
    });
    try {
      await enter("1 to: 20000 do: [ :i | Transcript show: (i printPaddedWith: $0 to: 10) , (String new: 89 withAll: $x); cr ]. #done");
      // (polled from here: waitForFunction would wait for a frame)
      let c = await counts(), still = 0;
      for (const t0 = Date.now(); still < 4 && Date.now() - t0 < 60000; ) {
        await new Promise(r => setTimeout(r, 250));
        const d = await counts();
        still = d.out >= 1 << 20 && d.out === c.out ? still + 1 : 0;
        c = d;
      }
      assert(still >= 4 && c.acked === 0 && c.out < 20000 * 100,
             `the VM paused at 1 MiB, with nothing acked: ${c.out} characters sent, ${c.acked} acked`);
      const after = await page.evaluate(() => {
        const T = window.clearCheck, out = T.out;
        document.getElementById('clear').click();
        return { out, acked: T.acked };
      });
      assert(after.acked === after.out, `Clear acked ${after.acked} of the ${after.out} characters it dropped`);
    } finally {
      await release();
    }
    await waitSince(/\n0000019999x{89}\n0000020000x{89}\n#done\nst> $/, 90000);
    await waitStatus('waiting');
    await page.click('#clear');
    await evalTo('1 + 1', /\n2\nst> $/);
  });

  await check('Console header items never overlap and stay inside the viewport at desktop and mobile widths', async () => {
    try {
      for (const width of [1440, 1280, 1100, 1024, 900, 760, 360, 320]) {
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
            return { cw, sw: d.scrollWidth, count: items.length, overlaps, oob, clipped };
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
          return { live, longStatus };
        });
        for (const m of [o.live, o.longStatus].filter(Boolean)) {
          assert(m.count >= 3 && m.sw <= m.cw && !m.overlaps.length && !m.oob.length && !m.clipped.length,
            `width ${width}: ${JSON.stringify(m)}`);
        }
      }
    } finally {
      await page.setViewportSize({ width: 1280, height: 800 });
    }
  });

  for (const width of [360, 320]) await check(`no horizontal scroll at ${width} px, 16 px gutters`, async () => {
    await page.setViewportSize({ width, height: 740 });
    await evalTo("String new: 300 withAll: $x", /xxxxxxxxxx'\nst> $/);
    const o = await page.evaluate(() => {
      const d = document.documentElement;
      const wide = [...document.querySelectorAll('body *')].filter(e => {
        const r = e.getBoundingClientRect();
        return r.width && (r.right > d.clientWidth + 0.5 || r.left < -0.5) && getComputedStyle(e).visibility !== 'hidden';
      }).map(e => e.tagName + (e.id ? '#' + e.id : ''));
      return { sw: d.scrollWidth, cw: d.clientWidth, bw: document.body.scrollWidth, wide: wide.slice(0, 5) };
    });
    assert(o.sw <= o.cw && o.bw <= o.cw && !o.wide.length, JSON.stringify(o));
    const gutter = await page.$eval('#console', e => [e.getBoundingClientRect().left,
                                                      document.documentElement.clientWidth - e.getBoundingClientRect().right]);
    assert(gutter.every(g => g >= 15.5 && g <= 16.5), '16 px gutters, got ' + gutter);
    await page.setViewportSize({ width: 1280, height: 800 });
  });

  await check('Restart gives a fresh prompt', async () => {
    await mark();
    await page.click('#restart');
    await waitSince(/Restarting…"\n[\s\S]*st> $/, 90000);
    await waitStatus('waiting');
    await evalTo('3 * 3', /\n9\nst> $/);
  });

  await check('Smalltalk exit: 7 shows the exit and offers Restart; Download still works', async () => {
    await enter('Smalltalk exit: 7');
    await waitStatus('exited');
    await waitSince(/Pharo quit \(exit code 7\)/);
    assert(await page.textContent('#status-text') === 'Exited (7)', 'status');
    assert(await page.isVisible('#notice-action') && await page.textContent('#notice-action') === 'Restart', 'Restart offered');
    assert(await page.isDisabled('#line') && await page.isDisabled('#stop') && await page.isDisabled('#save'), 'input disabled');
    assert(!(await page.isDisabled('#download')), 'Download enabled');
    await mark();
    await page.click('#notice-action');
    await started();
    assert(!(await page.isVisible('#notice')), 'notice hidden again');
  });

  await check('Ctrl+D asks, then ends the session', async () => {
    let asked = '';
    onDialog(d => { asked = d.message(); d.accept(); });
    await mark();
    await page.focus('#line');
    await page.press('#line', 'Control+d');
    await waitStatus('exited');
    assert(/session ended/.test(await page.textContent('#notice-text')), 'notice');
    assert(/^End the session\?/.test(asked), 'confirmation asked: ' + JSON.stringify(asked));
    await page.click('#notice-action');
    await started();
  });

  // (last: they leave the image they opened in this browser)
  for (const z of (process.env.OPEN_ZIPS || '').split(':').filter(Boolean)) await check('Open ' + z + ': unpacked, started with its own .sources', async () => {
    await mark();
    accept();                             // (what was evaluated since the last save is lost)
    const n = t.requests.length;
    crashing = true;                      // it may not run the REPL
    try {
      await page.setInputFiles('#open-file', path.resolve(z));
      await waitSince(/"Started the opened image, [^"]*"\n/, 120000);
      const said = /"Started the opened image, ([^"]*)\."/.exec(await since())[1];
      assert(!/with the \.sources of this site/.test(said), 'its own .sources: ' + said);
      assert(!requestsSince(n).includes(sourcesUrl), 'the .sources of the site is not fetched');
      await page.waitForFunction(() => /^(waiting|exited|crashed)$/.test(document.getElementById('status').dataset.state) &&
                                 (document.getElementById('status').dataset.state !== 'waiting' ||
                                  /(^|\n)st> $/.test(document.getElementById('term').textContent)), null, { timeout: 120000 });
      const state = await page.$eval('#status', e => e.dataset.state);
      if (state === 'waiting') {
        await evalTo('Smalltalk version', /\nst> $/);
        console.log('  # ' + said + ' runs: ' + (await since()).trim().split('\n').slice(-2, -1)[0]);
      } else {
        console.log('  # ' + said + ' did not start: ' + await page.textContent('#notice-text') + ' / ' +
                    (await since()).trim().split('\n').filter(Boolean).slice(-3).join(' | ').slice(0, 300));
        await mark();
        await page.click('#notice-action');   // Restart: the saved image
        await started();
      }
    } finally { crashing = false; }
  });

  // Settings: the CORS proxy of git's requests.  In contexts of their own,
  // whose pages record what they tell their workers of it; a build without
  // libgit2's smart-HTTP transport gets a manifest that says it has it, for
  // the page to show Settings (its VM never reads the proxy then).  The
  // manifest is the one that pw.mjs serves, whose default proxy is a dead
  // local one (t.manifestOverride)
  const DEFAULT = t.servedManifest().gitProxyDefault || '';
  const DEFAULT_ORIGIN = DEFAULT ? new URL(DEFAULT).origin : '';
  async function gitContext(blockStorage) {
    const context = await t.browser.newContext();
    if (!(manifest.git && manifest.gitHttp)) {
      const body = JSON.stringify(Object.assign(t.servedManifest(), { git: true, gitHttp: true }));
      await context.route(url => url.pathname.endsWith('/manifest.json'),
                          route => route.fulfill({ contentType: 'application/json', body }));
    }
    await context.addInitScript(blocked => {
      window.gitProxySent = [];
      window.interruptsSent = 0;
      const post = Worker.prototype.postMessage;
      Worker.prototype.postMessage = function (m, ...rest) {
        if (m && (m.type === 'init' || m.type === 'gitProxy')) window.gitProxySent.push([m.type, m.gitProxy]);
        if (m && m.type === 'interrupt') window.interruptsSent++;
        if (m && m.type === 'init') window.__worker = this;
        return post.call(this, m, ...rest);
      };
      if (blocked) Object.defineProperty(window, 'localStorage', { configurable: true,
        get() { throw new DOMException('The operation is insecure.', 'SecurityError'); } });
    }, blockStorage);
    return context;
  }
  const EVIL = 'http://proxy-from-a-link.invalid/';
  const PROXY = 'http://127.0.0.1:9';
  // (a site of several images shows its launcher on a first visit: the
  // world page is given its default image)
  const images = t.manifest.images || [];
  const worldFirst = images.length >= 2 ? 'world.html?fresh=' + images.find(e => e.default).id + '&' : 'world.html?';
  const gitPage = async (context, file) => {
    const p = await context.newPage();
    t.watch(p);
    listen(p);
    const evil = 'gitProxy=' + encodeURIComponent(EVIL);
    await p.goto(t.base + (file === 'world.html' ? worldFirst + evil : file + '?' + evil) + '#' + evil);
    return p;
  };
  const prompt = p => p.waitForFunction(() => document.getElementById('status').dataset.state === 'waiting' &&
                                        /(^|\n)st> $/.test(document.getElementById('term').textContent), null, { timeout: 90000 });
  const sent = p => p.evaluate(() => window.gitProxySent);
  const lastSent = async p => JSON.stringify((await sent(p)).slice(-1));
  const stored = p => p.evaluate(() => localStorage.getItem('pharo-wasm.gitProxy'));
  const proxyState = p => p.$eval('#git-proxy-state', e => [e.dataset.kind, e.textContent]);
  const mode = p => p.evaluate(() => ['default', 'none', 'custom'].find(m => document.getElementById('git-proxy-mode-' + m).checked));
  const termOf = p => p.$eval('#term', e => e.textContent);
  async function typeProxy(p, text) {
    await p.fill('#git-proxy', text);
    await p.press('#git-proxy', 'Enter');
  }
  async function choose(p, which) {
    await p.click('#settings');
    await p.click('#git-proxy-mode-' + which);
    await p.click('#settings-save');
    assert(!(await p.$eval('#settings-dialog', d => d.open)), 'closed by Save');
  }

  await check('Settings: the site\'s default, a proxy typed in, None and Default again, kept in this browser, never taken from the URL', async () => {
    const context = await gitContext(false);
    const hosts = new Set();
    context.on('request', r => hosts.add(new URL(r.url()).host));
    try {
      const p = await gitPage(context, 'index.html');
      await prompt(p);
      assert(JSON.stringify(await sent(p)) === '[["init",null]]', 'init with the default: ' + JSON.stringify(await sent(p)));
      assert(await stored(p) === null, 'nothing stored from the URL');
      if (DEFAULT_ORIGIN)
        assert((await termOf(p)).includes('"Git requests go through the proxy at ' + DEFAULT_ORIGIN + ' (this site\'s default) (Settings)."'),
               'a note names the default: ' + JSON.stringify(await termOf(p)));
      assert(await p.isVisible('#settings'), 'Settings shown');

      // the default, then a proxy typed in: rejected, then accepted
      await p.click('#settings');
      assert(await p.$eval('#settings-dialog', d => d.open), 'the dialog opens');
      assert(await p.evaluate(() => document.activeElement.id) === 'network-enabled', 'on its first control');
      await p.keyboard.press('Tab');
      assert(await mode(p) === 'default' && await p.inputValue('#git-proxy') === '', 'the default, and an empty field');
      assert(JSON.stringify(await proxyState(p)) === JSON.stringify(['default', DEFAULT_ORIGIN ? 'Default: git requests go to ' + DEFAULT_ORIGIN + '.'
                                                                               : 'Default: no proxy, git requests go to the repository itself.']),
             'the default: ' + await proxyState(p));
      assert(await p.textContent('#git-proxy-default-url') === DEFAULT_ORIGIN, 'the default named: ' + await p.textContent('#git-proxy-default-url'));
      // tabbing through the empty field chooses custom only while it has
      // the focus: a Save then changes nothing
      await p.keyboard.press('Tab');
      assert(await p.evaluate(() => document.activeElement.id) === 'git-proxy' && await mode(p) === 'custom',
             'a focus of the field chooses custom: ' + await p.evaluate(() => document.activeElement.id) + ' ' + await mode(p));
      await p.keyboard.press('Tab');
      assert(await mode(p) === 'default' && (await proxyState(p))[0] === 'default', 'leaving it empty: ' + await mode(p));
      await p.focus('#git-proxy');
      await p.press('#git-proxy', 'Enter');
      assert(!(await p.$eval('#settings-dialog', d => d.open)) && await stored(p) === null &&
             JSON.stringify(await sent(p)) === '[["init",null]]', 'Enter in the empty field changes nothing: ' + await stored(p));
      await p.click('#settings');
      for (const [bad, why] of [['ftp://127.0.0.1/', /http:\/\/ or https:\/\//], ['http://me:pw@127.0.0.1:9/', /user name/],
                                [PROXY + '/#x', /fragment/], ['git proxy', /not a URL/]]) {
        await typeProxy(p, bad);
        const [kind, text] = await proxyState(p);
        assert(kind === 'bad' && why.test(text), `${bad}: ${kind} ${text}`);
        assert(await p.$eval('#settings-dialog', d => d.open), bad + ' is not saved');
      }
      await p.fill('#git-proxy', PROXY);
      assert(await mode(p) === 'custom', 'typing chooses custom: ' + await mode(p));
      assert(JSON.stringify(await proxyState(p)) === JSON.stringify(['proxy', 'Git requests go to ' + PROXY + '.']),
             'the origin shown: ' + await proxyState(p));
      if (t.shots) {
        await p.screenshot({ path: t.shot('page-settings.png') });
        await p.setViewportSize({ width: 360, height: 740 });
        await p.emulateMedia({ colorScheme: 'dark' });
        await p.waitForTimeout(300);      // (past the transitions of the buttons)
        await p.screenshot({ path: t.shot('page-settings-dark-360.png') });
        await p.setViewportSize({ width: 1280, height: 800 });
        await p.emulateMedia({ colorScheme: 'light' });
      }
      await p.press('#git-proxy', 'Enter');
      assert(!(await p.$eval('#settings-dialog', d => d.open)), 'closed by Save');
      assert(await stored(p) === PROXY + '/', 'stored with its /: ' + await stored(p));
      assert(await lastSent(p) === JSON.stringify([['gitProxy', PROXY + '/']]), 'given to the VM: ' + JSON.stringify(await sent(p)));
      await p.waitForFunction(o => document.getElementById('term').textContent.includes(
        '"Git requests now go through the proxy at ' + o + '."'), PROXY);
      await evalIn(p, '3 + 4', /\n7\nst> $/);

      // Cancel and Escape keep it
      for (const close of ['#settings-cancel', 'Escape']) {
        await p.click('#settings');
        assert(await mode(p) === 'custom' && await p.inputValue('#git-proxy') === PROXY + '/', 'the dialog shows it');
        await p.fill('#git-proxy', 'https://other.invalid/');
        if (close === 'Escape') await p.keyboard.press('Escape'); else await p.click(close);
        assert(!(await p.$eval('#settings-dialog', d => d.open)) && await stored(p) === PROXY + '/', close + ' keeps it');
      }
      assert((await sent(p)).length === 2, 'nothing more sent: ' + JSON.stringify(await sent(p)));
      // (no Stop went to the worker; the VM, which may be busy for a slice
      // of its own meanwhile, waits for input again)
      assert(await p.evaluate(() => window.interruptsSent) === 0, 'Escape in the dialog stops nothing');
      await p.waitForFunction(() => document.getElementById('status').dataset.state === 'waiting', null, { timeout: 10000 });

      // a reload, from a link that names another proxy
      await p.reload();
      await prompt(p);
      assert(JSON.stringify(await sent(p)) === JSON.stringify([['init', PROXY + '/']]), 'init: ' + JSON.stringify(await sent(p)));
      assert((await termOf(p)).includes('"Git requests go through the proxy at ' + PROXY + ' (Settings)."'), 'a note names it');

      // the world page reads it, and hears of its changes
      const w = await gitPage(context, 'world.html');
      await w.waitForFunction(() => window.gitProxySent.length > 0, null, { timeout: 30000 });
      assert(JSON.stringify(await sent(w)) === JSON.stringify([['init', PROXY + '/']]), 'world init: ' + JSON.stringify(await sent(w)));
      // None: kept as 'none', and '' for the VMs of both pages
      await choose(p, 'none');
      assert(await stored(p) === 'none', 'none stored: ' + await stored(p));
      assert(await lastSent(p) === '[["gitProxy",""]]', 'the VM goes without: ' + JSON.stringify(await sent(p)));
      await w.waitForFunction(() => window.gitProxySent.length > 1, null, { timeout: 10000 });
      assert(await lastSent(w) === '[["gitProxy",""]]', 'and the world: ' + JSON.stringify(await sent(w)));
      await p.waitForFunction(() => document.getElementById('term').textContent.includes(
        '"Git requests now go to the repositories themselves, without a proxy."'));
      // Default again: no key, and null (the site's default) for both
      await choose(p, 'default');
      assert(await stored(p) === null, 'removed: ' + await stored(p));
      assert(await lastSent(p) === '[["gitProxy",null]]', 'the VM gets the default: ' + JSON.stringify(await sent(p)));
      await w.waitForFunction(() => window.gitProxySent.length > 2, null, { timeout: 10000 });
      assert(await lastSent(w) === '[["gitProxy",null]]', 'and the world: ' + JSON.stringify(await sent(w)));
      await w.close();
      assert(![...hosts].some(h => /invalid|:9$/.test(h)), 'no request to a proxy: ' + [...hosts].join(' '));
      await p.close();
    } finally { await context.close(); }
  });

  await check('Settings: None survives a reload; the URL never sets the proxy', async () => {
    const context = await gitContext(false);
    try {
      const p = await gitPage(context, 'index.html');
      await prompt(p);
      await choose(p, 'none');
      await p.reload();
      await prompt(p);
      assert(JSON.stringify(await sent(p)) === '[["init",""]]', 'init without a proxy: ' + JSON.stringify(await sent(p)));
      assert(!/Git requests go through/.test(await termOf(p)), 'no note of a proxy');
      await p.click('#settings');
      assert(await mode(p) === 'none' && JSON.stringify(await proxyState(p)) ===
             JSON.stringify(['none', 'No proxy: git requests go to the repository itself.']), 'None shown: ' + await proxyState(p));
      await p.keyboard.press('Escape');
      await p.close();
    } finally { await context.close(); }
  });

  await check('git\'s requests: the first one through the site\'s default says so once; one that failed says why, with Settings, in the Notebook too', async () => {
    // as the worker says them (vm-worker.js "git"), from Module.onGitHttp
    const context = await gitContext(false);
    try {
      const p = await gitPage(context, 'index.html');
      await prompt(p);
      const git = m => p.evaluate(m => window.__worker.dispatchEvent(new MessageEvent('message', { data: Object.assign({ type: 'git' }, m) })), m);
      const notice = () => p.evaluate(() => document.getElementById('notice').hidden ? '' : document.getElementById('notice-text').textContent);
      const origin = 'http://127.0.0.1:9';
      await git({ event: 'request', method: 'GET', host: 'github.com', proxy: origin, status: 200, error: '' });
      assert(/^Git requests \(Iceberg clones, Metacello github:\/\/\) go through the public CORS proxy http:\/\/127\.0\.0\.1:9, which sees what you clone\.$/
             .test(await notice()), 'the note: ' + await notice());
      assert(await p.textContent('#notice-action') === 'Settings', 'Settings offered');
      assert(await p.evaluate(() => localStorage.getItem('pharo-wasm.gitProxyNoted')) === origin, 'noted');
      await p.click('#notice-action');
      assert(await p.$eval('#settings-dialog', d => d.open), 'the notice opens Settings');
      await p.keyboard.press('Escape');
      // once: not again, not after a reload
      await git({ event: 'request', method: 'GET', host: 'github.com', proxy: origin, status: 200, error: '' });
      assert(await notice() === '', 'noted again: ' + await notice());
      await p.reload();
      await prompt(p);
      await git({ event: 'request', method: 'GET', host: 'github.com', proxy: origin, status: 200, error: '' });
      assert(await notice() === '', 'noted after a reload: ' + await notice());
      // failures
      await git({ event: 'failed', method: 'GET', host: 'github.com', proxy: origin, status: -1, error: 'x' });
      assert(await notice() === 'The git proxy http://127.0.0.1:9 did not answer.', 'down: ' + await notice());
      await git({ event: 'failed', method: 'GET', host: 'github.com', proxy: origin, status: 403, error: 'x' });
      assert(await notice() === 'The git proxy http://127.0.0.1:9 refused the request to github.com.', 'refused: ' + await notice());
      await git({ event: 'failed', method: 'GET', host: 'github.com', proxy: '', status: -1, error: 'x' });
      assert(await notice() === "The browser blocked git's request to github.com (CORS): git over HTTPS needs a proxy here.",
             'CORS: ' + await notice());
      assert((await termOf(p)).includes('"The browser blocked git\'s request to github.com (CORS): git over HTTPS needs a proxy here. (Settings)"'),
             'a note too');
      // the Notebook's kernel, a VM of its own: its notice says it, with Settings
      const consoleWorker = await p.evaluateHandle(() => window.__worker);
      await p.click('#tab-notebook');
      await p.waitForFunction(w => window.__worker && window.__worker !== w, consoleWorker, { timeout: 30000 });
      await git({ event: 'failed', method: 'GET', host: 'github.com', proxy: origin, status: 403, error: 'x' });
      const nb = await p.evaluate(() => [document.getElementById('nb-notice').hidden,
                                         document.getElementById('nb-notice-text').textContent,
                                         document.getElementById('nb-notice-action').textContent]);
      assert(JSON.stringify(nb) === JSON.stringify([false, 'The git proxy http://127.0.0.1:9 refused the request to github.com.',
                                                    'Settings']), 'the Notebook says: ' + JSON.stringify(nb));
      await p.click('#nb-notice-action');
      assert(await p.$eval('#settings-dialog', d => d.open), 'the Notebook\'s notice opens Settings');
      await p.keyboard.press('Escape');
      await p.close();
    } finally { await context.close(); }
  });

  await check('Settings without localStorage: the git proxy holds for the session, and the page says so', async () => {
    const context = await gitContext(true);
    try {
      const p = await gitPage(context, 'index.html');
      await prompt(p);
      assert(JSON.stringify(await sent(p)) === '[["init",null]]', 'init: ' + JSON.stringify(await sent(p)));
      await p.click('#settings');
      await typeProxy(p, PROXY + '/git/');
      assert(await lastSent(p) === JSON.stringify([['gitProxy', PROXY + '/git/']]), 'given to the VM');
      await p.waitForFunction(() => !document.getElementById('notice').hidden &&
                              /cannot keep the setting: it holds for this session only/.test(document.getElementById('notice-text').textContent));
      await p.click('#restart');
      await p.waitForFunction(() => window.gitProxySent.filter(([type]) => type === 'init').length === 2, null, { timeout: 30000 });
      assert(await lastSent(p) === JSON.stringify([['init', PROXY + '/git/']]), 'Restart keeps it');
      await prompt(p);
      await p.close();
    } finally { await context.close(); }
  });

  await check('a database that cannot be opened (a private window): a note, Save offers Download', async () => {
    // a fresh context whose workers find an IndexedDB that refuses to open
    const context = await t.browser.newContext();
    try {
      await context.route('**/vm-storage.js*', async route => {
        const body = fs.readFileSync(path.join(t.webDir, 'vm-storage.js'), 'utf8');
        route.fulfill({ contentType: 'text/javascript', body: `Object.defineProperty(self, 'indexedDB', { configurable: true, value: {
          open() {
            const r = {};
            setTimeout(() => { r.error = new DOMException('The operation is insecure.', 'SecurityError'); r.onerror(); });
            return r;
          } } });\n` + body });
      });
      const p = await context.newPage();
      t.watch(p);
      listen(p);
      await p.goto(t.base + 'index.html');
      await p.waitForFunction(() => document.getElementById('status').dataset.state === 'waiting', null, { timeout: 90000 });
      const text = await p.$eval('#term', e => e.textContent);
      assert(/"Note: this browser does not keep images here \(The operation is insecure\.\); use Download to keep a copy\."/.test(text),
             'note ' + JSON.stringify(text));
      await p.click('#save');
      await p.waitForFunction(() => !document.getElementById('notice').hidden &&
                              /^Saved, but/.test(document.getElementById('notice-text').textContent), null, { timeout: 60000 });
      assert(/use Download to keep a copy/.test(await p.textContent('#notice-text')) &&
             await p.textContent('#notice-action') === 'Download', 'notice ' + await p.textContent('#notice-text'));
      assert(await p.isDisabled('#reset'), 'nothing to reset');
      await p.waitForFunction(() => document.getElementById('status').dataset.state === 'waiting', null, { timeout: 30000 });
      await evalIn(p, '3 + 4', /\n7\nst> $/);
    } finally { await context.close(); }
  });

  await check('from file:// the page explains that it needs HTTP', async () => {
    const f = await t.context.newPage();
    t.watch(f);
    await f.goto('file://' + path.join(t.webDir, 'index.html'));
    await f.waitForFunction(() => document.getElementById('status').dataset.state === 'error', null, { timeout: 10000 });
    assert(/served over HTTP/.test(await f.textContent('#notice-text')), 'notice: ' + await f.textContent('#notice-text'));
    assert(await f.isDisabled('#line'), 'input disabled');
    await f.close();
  });

  await check('no Content-Security-Policy violation, on any page', async () => {
    assert(!csp.length, csp.slice(0, 5).join(' | '));
  });

  await check('no worker warned of an engine error or of a callback that threw', async () => {
    assert(!diag.length, diag.slice(0, 5).join(' | '));
  });
});
