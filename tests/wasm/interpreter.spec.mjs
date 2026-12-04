// interpreter.spec.mjs - browser test of the choice of the interpreter (interpreter-setting.js)
//
// usage: node interpreter.spec.mjs WEB_DIR
//
// A plain node script, run by `make wasm-check-browser' (when the manifest
// has a stockModule, that is a build with WASM_FAST_INTERP and
// WASM_STOCK_INTERP), never a build dependency; tests/wasm/lib/pw.mjs serves
// WEB_DIR and runs it in each browser of BROWSERS.  Each check uses a
// context of its own, so that localStorage starts empty.
//
// The Console loads pharo-web.wasm and pharo-web.js by default, and never
// the module of the upstream interpreter; with ?vm=stock it loads
// pharo-web-stock.wasm, its worker's URL says vm=stock and imports
// pharo-web-stock.js, the VM evaluates, and the Console's note says that it
// runs the upstream interpreter.  Settings shows the choice, keeps Upstream
// in localStorage (pharo-wasm.interpreter) and its Restart starts the VM
// with it; ?vm=fast then overrides the kept choice for its page.  The
// Notebook's VM takes the Console's choice.  The world page runs the
// upstream interpreter with ?vm=stock (when the build has a world image).
// The speed of a loop on both is printed, never checked.
import { run } from './lib/pw.mjs';

const STOCK_WASM = /\/pharo-web-stock\.wasm(\?|$)/, FAST_WASM = /\/pharo-web\.wasm(\?|$)/;
const STOCK_JS = /\/pharo-web-stock\.js(\?|$)/, FAST_JS = /\/pharo-web\.js(\?|$)/;
const LOOP = '[ | s | s := 0. 1 to: 3000000 do: [ :i | s := s + (i \\\\ 7) ]. s ] timeToRun asMilliSeconds';

await run(async t => {
  const { check, assert, manifest, base } = t;
  if (!manifest.stockModule) {
    console.log('ok - ' + t.name + ': skipped, the build has no stockModule (WASM_FAST_INTERP=OFF or WASM_STOCK_INTERP=OFF)');
    return;
  }

  // A page of a context of its own, watched for errors
  async function freshPage() {
    const context = await t.browser.newContext();
    await context.route('**/*', route => {
      t.requests.push(new URL(route.request().url()).pathname + new URL(route.request().url()).search);
      route.continue();
    });
    const page = await context.newPage();
    t.watch(page);
    return { context, page };
  }
  const term = p => p.$eval('#term', e => e.textContent);
  const started = (p, timeout = 120000) => p.waitForFunction(() =>
    document.getElementById('status').dataset.state === 'waiting' && /(^|\n)st> $/.test(document.getElementById('term').textContent),
    null, { timeout });
  async function evalTo(p, text, re, timeout = 60000) {
    const at = (await term(p)).length;
    await p.fill('#line', text);
    await p.press('#line', 'Enter');
    await p.waitForFunction(([src, at]) => new RegExp(src).test(document.getElementById('term').textContent.slice(at)) &&
                                           document.getElementById('status').dataset.state === 'waiting',
                            [re.source, at], { timeout });
    return (await term(p)).slice(at);
  }
  const since = n => t.requests.slice(n);
  const saw = (reqs, re) => reqs.some(r => re.test(r));
  const loopMs = async p => Number((await evalTo(p, LOOP, /\n\d+\n/)).match(/\n(\d+)\n/)[1]);
  const speeds = {};

  await check('the Console loads the fast interpreter by default, and never the upstream one', async () => {
    const n = t.requests.length;
    const { context, page } = await freshPage();
    try {
      await page.goto(base + 'index.html');
      await started(page);
      const r = since(n);
      assert(saw(r, FAST_WASM) && saw(r, FAST_JS), 'pharo-web.wasm and pharo-web.js loaded: ' + r.filter(x => /pharo-web/.test(x)));
      assert(!saw(r, STOCK_WASM) && !saw(r, STOCK_JS), 'no module of the upstream interpreter: ' + r.filter(x => /stock/.test(x)));
      assert(/\n7\n/.test(await evalTo(page, '3 + 4', /\n7\n/)), '3 + 4');
      assert(!/upstream interpreter/.test(await term(page)), 'no note of the upstream interpreter');
      speeds.fast = await loopMs(page);
    } finally { await context.close(); }
  });

  await check('?vm=stock loads pharo-web-stock.wasm and .js, evaluates and says so', async () => {
    const n = t.requests.length;
    const { context, page } = await freshPage();
    try {
      await page.goto(base + 'index.html?vm=stock');
      await started(page);
      const r = since(n);
      assert(saw(r, STOCK_WASM) && saw(r, STOCK_JS), 'the stock module loaded: ' + r.filter(x => /pharo-web/.test(x)));
      assert(!saw(r, FAST_WASM) && !saw(r, FAST_JS), 'not the fast one: ' + r.filter(x => /pharo-web/.test(x)));
      assert(saw(r, /\/vm-worker\.js\?.*vm=stock/), 'the worker URL says vm=stock: ' + r.filter(x => /vm-worker/.test(x)));
      assert(/runs the upstream interpreter/.test(await term(page)), 'the note says so');
      assert(/\n7\n/.test(await evalTo(page, '3 + 4', /\n7\n/)), '3 + 4');
      assert(/\n120\n/.test(await evalTo(page, '5 factorial', /\n120\n/)), '5 factorial');
      speeds.stock = await loopMs(page);
      console.log(`  # ${t.name}: the loop took ${speeds.fast} ms on the fast interpreter, ${speeds.stock} ms on the upstream one` +
                  (speeds.fast ? ` (${(speeds.stock / speeds.fast).toFixed(2)}x)` : ''));

      // the Notebook's VM takes the same choice
      const m = t.requests.length;
      await page.click('#tab-notebook');
      await page.waitForFunction(() => document.getElementById('nb-status').dataset.state === 'ready', null, { timeout: 120000 });
      const nr = since(m);
      assert(saw(nr, /\/vm-worker\.js\?.*vm=stock/), 'the notebook worker says vm=stock: ' + nr.filter(x => /vm-worker/.test(x)));
      assert(!saw(nr, FAST_WASM) && !saw(nr, FAST_JS), 'the notebook loaded no fast module: ' + nr.filter(x => /pharo-web/.test(x)));
    } finally { await context.close(); }
  });

  await check('Settings keeps Upstream, Restart runs it, ?vm=fast overrides it', async () => {
    const { context, page } = await freshPage();
    try {
      await page.goto(base + 'index.html');
      await started(page);
      await page.click('#settings');
      await page.waitForSelector('#settings-dialog[open]');
      assert(!(await page.$eval('#interpreter-settings', e => e.hidden)), 'the Interpreter group shows');
      assert(await page.$eval('#interpreter-fast', e => e.checked), 'Fast is checked at first');
      await page.check('#interpreter-stock');
      await page.click('#settings-save');
      await page.waitForFunction(() => /upstream interpreter runs from the next start/.test(document.getElementById('notice-text').textContent));
      assert(await page.evaluate(() => localStorage.getItem('pharo-wasm.interpreter')) === 'stock', 'kept in localStorage');
      const n = t.requests.length;
      await page.click('#notice-action');                        // Restart
      await started(page);
      const r = since(n);
      assert(saw(r, STOCK_WASM) && saw(r, /\/vm-worker\.js\?.*vm=stock/), 'Restart runs the upstream interpreter: ' +
             r.filter(x => /pharo-web|vm-worker/.test(x)));
      assert(/\n7\n/.test(await evalTo(page, '3 + 4', /\n7\n/)), '3 + 4 after Restart');

      const m = t.requests.length;
      await page.goto(base + 'index.html?vm=fast');
      await started(page);
      const f = since(m);
      assert(saw(f, FAST_WASM) && !saw(f, STOCK_WASM), '?vm=fast loads the fast one: ' + f.filter(x => /pharo-web/.test(x)));
      assert(await page.evaluate(() => localStorage.getItem('pharo-wasm.interpreter')) === 'stock', 'the kept choice is unchanged');
    } finally { await context.close(); }
  });

  if (manifest.world)
    await check('the world page runs the upstream interpreter with ?vm=stock', async () => {
      const n = t.requests.length;
      const { context, page } = await freshPage();
      try {
        await page.goto(base + 'world.html?vm=stock' + (manifest.worldImageId ? '&fresh=' + encodeURIComponent(manifest.worldImageId) : ''));
        await page.waitForFunction(() => window.PharoWorld && window.PharoWorld.stats.frames > 0, null, { timeout: 180000 });
        const r = since(n);
        assert(saw(r, STOCK_WASM) && saw(r, /\/vm-worker\.js\?.*vm=stock/), 'the world loaded the stock module: ' +
               r.filter(x => /pharo-web|vm-worker/.test(x)));
        assert(!saw(r, FAST_WASM), 'and not the fast one');
      } finally { await context.close(); }
    });
});
