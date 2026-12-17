// pwa.spec.mjs - browser test of the Progressive Web App support
//
// usage: node pwa.spec.mjs WEB_DIR
//
// A plain node script, run by `make wasm-check-browser' on every build and
// never a build dependency; tests/wasm/lib/pw.mjs serves WEB_DIR over HTTP
// and drives each browser named by BROWSERS (default "chromium").  Checks:
//
//   - app.webmanifest?v=<build>: Content-Type application/manifest+json,
//     valid JSON without @BUILD@, scope/start_url/display/name/short_name/
//     theme_color (id omitted so it defaults to resolved start_url under
//     subpaths), shortcuts (world, Console, Notebook via ?tab=), and every
//     icon served 200 as a PNG whose decoded width and height match its sizes;
//   - HTML <head>, CSP and theme-color meta sync on world.html and
//     index.html: manifest link, apple-touch-icon, dual light/dark
//     theme-color metas, pwa.js first in script[src], hidden #install button,
//     zero CSP violations on index.html, and theme-color syncing across
//     #theme clicks;
//   - install prompt flow on world.html and index.html: synthetic cancelable
//     beforeinstallprompt accept, dismissal, prompt() rejection (with zero
//     unhandled errors), appinstalled hiding #install, and responsive header
//     layout with #install visible at 1280x800, 700x800, and 360x740;
//   - shortcut queries (?tab=notebook and ?tab=console) on index.html persist
//     to localStorage, strip ?tab= from the URL so reloads do not snap back,
//     and override a previously saved tab;
//   - Service Worker registration (scope ./, cache pharo-vm-<build>), strict
//     precache allowlist (shell + runtime + .sources.gz, never *.image.gz or
//     *.changes.gz), end-to-end offline VM boot from IndexedDB + Cache Storage
//     with HTTP cache disabled via CDP on Chromium, offline world.html launch,
//     and rejection of uncached arbitrary paths instead of serving world.html.

import { run, decodePNG } from './lib/pw.mjs';

const CSP_INIT = () => document.addEventListener('securitypolicyviolation', e => {
  if (window.__cspViolation)
    window.__cspViolation(e.violatedDirective + ' ' + (e.blockedURI || '') + ' at ' + location.href);
});

const ABORT_RE = /ERR_ABORTED|NS_BINDING_ABORTED|NS_ERROR_ABORT|Cancelled/i;

await run(async t => {
  const { check, assert, manifest, base } = t;
  const build = manifest.build;
  assert(typeof build === 'string' && build.length > 0 && !build.includes('@'),
         'manifest.build: ' + JSON.stringify(build));
  const q = '?v=' + encodeURIComponent(build);

  const defaultFiles = Array.isArray(manifest.files)
    ? manifest.files
    : ((manifest.images && (manifest.images.find(i => i.default) || manifest.images[0])) || {}).files || [];
  const siteSources = defaultFiles.find(f => f.path && f.path.endsWith('.sources')) ||
                      defaultFiles.find(f => f.url && f.url.endsWith('.sources.gz'));
  const sourcesUrl = siteSources && siteSources.url;

  // Fresh context for fast shell checks (records console/page/worker errors
  // and CSP violations into t.errors while ignoring benign navigation aborts
  // of background VM downloads).
  async function openShellContext(opts = {}) {
    const csp = [];
    const ctx = await t.browser.newContext(Object.assign({ viewport: { width: 1280, height: 800 } }, opts));
    await ctx.exposeFunction('__cspViolation', s => {
      csp.push(s);
      t.errors.push('CSP violation: ' + s);
    });
    await ctx.addInitScript(CSP_INIT);
    const watchShell = p => {
      p.on('console', m => { if (m.type() === 'error') t.errors.push('console: ' + m.text()); });
      p.on('pageerror', e => t.errors.push('pageerror: ' + e.message));
      p.on('worker', w => w.on('console', m => {
        if (m.type() === 'error') t.errors.push('worker console: ' + m.text());
      }));
      p.on('requestfailed', r => {
        const err = (r.failure() || {}).errorText || '';
        if (!ABORT_RE.test(err)) t.errors.push('request failed: ' + r.url() + ' (' + err + ')');
      });
    };
    return { ctx, csp, watchShell };
  }

  await check('app.webmanifest and PNG icons match the contract and dimensions', async () => {
    const res = await t.page.request.get(base + 'app.webmanifest' + q);
    assert(res.status() === 200, 'app.webmanifest status ' + res.status());
    const ct = (res.headers()['content-type'] || '').toLowerCase();
    assert(ct.includes('application/manifest+json'), 'content-type ' + JSON.stringify(ct));
    const raw = await res.text();
    assert(!raw.includes('@BUILD@'), 'literal @BUILD@ remained in app.webmanifest');
    const wm = JSON.parse(raw);

    // Omit id so it defaults to the resolved start_url (scoped cleanly under
    // subpaths like /pharo-vm/ instead of resolving relative to the origin).
    assert(wm.id === undefined, 'id should be omitted, got ' + JSON.stringify(wm.id));
    assert(wm.scope === './', 'scope ' + JSON.stringify(wm.scope));
    assert(wm.start_url === './world.html', 'start_url ' + JSON.stringify(wm.start_url));
    assert(wm.display === 'standalone', 'display ' + JSON.stringify(wm.display));
    assert(wm.name === 'Pharo World', 'name ' + JSON.stringify(wm.name));
    assert(wm.short_name === 'Pharo', 'short_name ' + JSON.stringify(wm.short_name));
    assert(wm.theme_color === '#f4f6f8', 'theme_color ' + JSON.stringify(wm.theme_color));

    assert(Array.isArray(wm.shortcuts), 'shortcuts is an array');
    const shortcutUrls = wm.shortcuts.map(s => s && s.url);
    for (const want of ['./world.html', './index.html?tab=console', './index.html?tab=notebook'])
      assert(shortcutUrls.includes(want), 'missing shortcut ' + want + ' in ' + JSON.stringify(shortcutUrls));
    for (const s of wm.shortcuts)
      assert(typeof s.name === 'string' && s.name.length > 0, 'shortcut name ' + JSON.stringify(s));

    assert(Array.isArray(wm.icons) && wm.icons.length >= 3, 'icons ' + JSON.stringify(wm.icons));
    const seen = new Set();
    for (const icon of wm.icons) {
      assert(typeof icon.src === 'string' && !icon.src.includes('@BUILD@'), 'icon src ' + JSON.stringify(icon));
      const m = /^(\d+)x(\d+)$/.exec(icon.sizes || '');
      assert(m, 'icon sizes ' + JSON.stringify(icon));
      const wantW = Number(m[1]), wantH = Number(m[2]);
      const url = new URL(icon.src, base + 'app.webmanifest').href;
      const ir = await t.page.request.get(url);
      assert(ir.status() === 200, icon.src + ' status ' + ir.status());
      const ict = (ir.headers()['content-type'] || '').toLowerCase();
      assert(ict.includes('image/png'), icon.src + ' content-type ' + JSON.stringify(ict));
      const png = decodePNG(await ir.body());
      assert(png.width === wantW && png.height === wantH,
             `${icon.src}: decoded ${png.width}x${png.height}, expected ${wantW}x${wantH}`);
      seen.add(`${icon.sizes}:${icon.purpose || 'any'}`);
    }
    for (const want of ['192x192:any', '512x512:any', '512x512:maskable'])
      assert(seen.has(want), 'missing icon ' + want + ' in ' + JSON.stringify([...seen]));
  });

  await check('world.html and index.html head tags, CSP, and theme-color sync', async () => {
    const { ctx, csp, watchShell } = await openShellContext({ colorScheme: 'light' });
    try {
      for (const [file, title] of [['world.html', 'Pharo World'], ['index.html', 'Pharo Console']]) {
        const p = await ctx.newPage();
        watchShell(p);
        try {
          await p.goto(base + file, { waitUntil: 'domcontentloaded' });
          assert(await p.title() === title, `${file} title: ${await p.title()}`);

          const head = await p.evaluate(() => {
            const manifestLink = document.querySelector('link[rel="manifest"]');
            const touchIcon = document.querySelector('link[rel="apple-touch-icon"]');
            const themeMetas = [...document.querySelectorAll('meta[name="theme-color"]')].map(m => ({
              media: m.getAttribute('media') || '',
              content: m.getAttribute('content') || '',
            }));
            const scripts = [...document.querySelectorAll('script[src]')].map(s => s.getAttribute('src') || '');
            const install = document.getElementById('install');
            const cspMeta = document.querySelector('meta[http-equiv="Content-Security-Policy"]');
            return {
              manifestHref: manifestLink ? manifestLink.getAttribute('href') : null,
              touchHref: touchIcon ? touchIcon.getAttribute('href') : null,
              themeMetas,
              scripts,
              installPresent: !!install,
              installHidden: !!install && install.hidden,
              hasCspMeta: !!cspMeta,
            };
          });

          assert(head.manifestHref === 'app.webmanifest' + q,
                 `${file} manifest link: ${JSON.stringify(head.manifestHref)}`);
          assert(head.touchHref && head.touchHref.includes('icon-192.png' + q) && !head.touchHref.includes('@BUILD@'),
                 `${file} apple-touch-icon: ${JSON.stringify(head.touchHref)}`);
          assert(head.scripts[0] === 'pwa.js' + q,
                 `${file} first script is pwa.js${q}: ${JSON.stringify(head.scripts)}`);

          const lightMeta = head.themeMetas.find(m => /prefers-color-scheme:\s*light/.test(m.media));
          const darkMeta = head.themeMetas.find(m => /prefers-color-scheme:\s*dark/.test(m.media));
          assert(lightMeta && lightMeta.content.length > 0 && darkMeta && darkMeta.content.length > 0 &&
                 lightMeta.content !== darkMeta.content,
                 `${file} dual light/dark theme-color metas: ${JSON.stringify(head.themeMetas)}`);
          assert(head.installPresent && head.installHidden,
                 `${file} #install present and initially hidden: ${JSON.stringify(head)}`);

          if (file === 'index.html') {
            assert(head.hasCspMeta, 'index.html has CSP meta');
            const lightColor = lightMeta.content, darkColor = darkMeta.content;
            const themeState = () => p.evaluate(() => {
              const metas = [...document.querySelectorAll('meta[name="theme-color"]')];
              const matching = metas.filter(m => !m.media || window.matchMedia(m.media).matches);
              return {
                theme: document.documentElement.dataset.theme || 'auto',
                matching: matching.map(m => m.getAttribute('content') || ''),
                all: metas.map(m => ({ media: m.getAttribute('media') || '', content: m.getAttribute('content') || '' })),
              };
            });

            // auto -> light -> dark -> auto
            await p.click('#theme');
            const sLight = await themeState();
            assert(sLight.theme === 'light' && sLight.matching.length >= 1 && sLight.matching[0] === lightColor,
                   'light theme-color sync: ' + JSON.stringify(sLight) + ' expected ' + lightColor);

            await p.click('#theme');
            const sDark = await themeState();
            assert(sDark.theme === 'dark' && sDark.matching.length >= 1 && sDark.matching[0] === darkColor,
                   'dark theme-color sync: ' + JSON.stringify(sDark) + ' expected ' + darkColor);

            await p.click('#theme');
            const sAuto = await themeState();
            const rLight = sAuto.all.find(m => /prefers-color-scheme:\s*light/.test(m.media));
            const rDark = sAuto.all.find(m => /prefers-color-scheme:\s*dark/.test(m.media));
            assert(sAuto.theme === 'auto' && rLight && rLight.content === lightColor && rDark && rDark.content === darkColor,
                   'auto theme-color restored: ' + JSON.stringify(sAuto));

            assert(csp.length === 0, 'CSP violations on index.html: ' + csp.join('; '));
          }
        } finally { await p.close(); }
      }
    } finally { await ctx.close(); }
  });

  await check('install prompt flow (accept, dismiss, reject, appinstalled, responsive header)', async () => {
    const { ctx, watchShell } = await openShellContext();
    try {
      for (const file of ['world.html', 'index.html']) {
        const p = await ctx.newPage();
        watchShell(p);
        try {
          await p.goto(base + file, { waitUntil: 'domcontentloaded' });
          assert(await p.$eval('#install', e => e.hidden) === true, `${file} #install starts hidden`);

          // Accept flow
          const accepted = await p.evaluate(() => {
            window.__pwaPromptCalls = 0;
            const ev = new Event('beforeinstallprompt', { cancelable: true });
            ev.prompt = () => { window.__pwaPromptCalls++; return Promise.resolve({ outcome: 'accepted', platform: 'web' }); };
            ev.userChoice = Promise.resolve({ outcome: 'accepted', platform: 'web' });
            window.dispatchEvent(ev);
            return {
              defaultPrevented: ev.defaultPrevented,
              hidden: document.getElementById('install').hidden,
            };
          });
          assert(accepted.defaultPrevented === true, `${file} beforeinstallprompt preventDefault()`);
          assert(accepted.hidden === false && await p.isVisible('#install'), `${file} #install visible after beforeinstallprompt`);

          await p.click('#install');
          await p.waitForFunction(() => document.getElementById('install').hidden === true, null, { timeout: 5000 });
          const acceptCalls = await p.evaluate(() => window.__pwaPromptCalls);
          assert(acceptCalls === 1, `${file} accept prompt() called once, got ${acceptCalls}`);

          // Dismissal flow
          const dismissed = await p.evaluate(() => {
            window.__pwaDismissCalls = 0;
            const ev = new Event('beforeinstallprompt', { cancelable: true });
            ev.prompt = () => { window.__pwaDismissCalls++; return Promise.resolve({ outcome: 'dismissed', platform: 'web' }); };
            ev.userChoice = Promise.resolve({ outcome: 'dismissed', platform: 'web' });
            window.dispatchEvent(ev);
            return {
              defaultPrevented: ev.defaultPrevented,
              hidden: document.getElementById('install').hidden,
            };
          });
          assert(dismissed.defaultPrevented === true && dismissed.hidden === false && await p.isVisible('#install'),
                 `${file} beforeinstallprompt (dismissed) shows #install: ${JSON.stringify(dismissed)}`);

          await p.click('#install');
          await p.waitForFunction(() => document.getElementById('install').hidden === true, null, { timeout: 5000 });
          const dismissCalls = await p.evaluate(() => window.__pwaDismissCalls);
          assert(dismissCalls === 1, `${file} dismiss prompt() called once, got ${dismissCalls}`);

          // prompt() rejection flow (no unhandled rejection)
          const errBeforeReject = t.errors.length;
          const rejected = await p.evaluate(() => {
            window.__pwaRejectCalls = 0;
            const ev = new Event('beforeinstallprompt', { cancelable: true });
            ev.prompt = () => { window.__pwaRejectCalls++; return Promise.reject(new Error('dismissed')); };
            window.dispatchEvent(ev);
            return {
              defaultPrevented: ev.defaultPrevented,
              hidden: document.getElementById('install').hidden,
            };
          });
          assert(rejected.defaultPrevented === true && rejected.hidden === false && await p.isVisible('#install'),
                 `${file} beforeinstallprompt (reject) shows #install: ${JSON.stringify(rejected)}`);

          await p.click('#install');
          await p.waitForFunction(() => document.getElementById('install').hidden === true, null, { timeout: 5000 });
          await p.evaluate(() => new Promise(r => setTimeout(r, 50)));
          const rejectCalls = await p.evaluate(() => window.__pwaRejectCalls);
          assert(rejectCalls === 1, `${file} rejecting prompt() called once, got ${rejectCalls}`);
          assert(t.errors.length === errBeforeReject,
                 `${file} rejecting prompt() caused errors: ${t.errors.slice(errBeforeReject).join('; ')}`);

          // Standalone / appinstalled hides #install
          const installed = await p.evaluate(() => {
            const ev = new Event('beforeinstallprompt', { cancelable: true });
            ev.prompt = () => Promise.resolve({ outcome: 'accepted', platform: 'web' });
            ev.userChoice = Promise.resolve({ outcome: 'accepted', platform: 'web' });
            window.dispatchEvent(ev);
            const shown = !document.getElementById('install').hidden;
            window.dispatchEvent(new Event('appinstalled'));
            const hiddenAfter = document.getElementById('install').hidden;
            return { defaultPrevented: ev.defaultPrevented, shown, hiddenAfter };
          });
          assert(installed.defaultPrevented && installed.shown && installed.hiddenAfter,
                 `${file} appinstalled hides #install: ${JSON.stringify(installed)}`);

          // Responsive header layout with #install visible on world.html
          if (file === 'world.html') {
            await p.evaluate(() => {
              const ev = new Event('beforeinstallprompt', { cancelable: true });
              ev.prompt = () => Promise.resolve({ outcome: 'accepted', platform: 'web' });
              ev.userChoice = Promise.resolve({ outcome: 'accepted', platform: 'web' });
              window.dispatchEvent(ev);
            });
            for (const [vw, vh] of [[1280, 800], [700, 800], [360, 740]]) {
              await p.setViewportSize({ width: vw, height: vh });
              await p.evaluate(() => new Promise(r => requestAnimationFrame(() => requestAnimationFrame(r))));
              assert(await p.isVisible('#install'), `world.html #install visible at ${vw}x${vh}`);
              const layout = await p.evaluate(() => {
                const r = document.getElementById('install').getBoundingClientRect();
                return {
                  left: r.left,
                  right: r.right,
                  width: r.width,
                  height: r.height,
                  innerWidth: window.innerWidth,
                  scrollWidth: document.documentElement.scrollWidth,
                };
              });
              assert(layout.width > 0 && layout.height > 0 && layout.left >= 0 && layout.right <= layout.innerWidth + 0.5,
                     `world.html #install bounding box at ${vw}x${vh}: ${JSON.stringify(layout)}`);
              assert(layout.scrollWidth <= layout.innerWidth,
                     `world.html horizontal overflow at ${vw}x${vh}: ${JSON.stringify(layout)}`);
            }
          }
        } finally { await p.close(); }
      }
    } finally { await ctx.close(); }
  });

  await check('shortcut queries ?tab=notebook and ?tab=console persist, strip tab, and override localStorage', async () => {
    const { ctx, watchShell } = await openShellContext();
    try {
      const p1 = await ctx.newPage();
      watchShell(p1);
      try {
        await p1.goto(base + 'index.html?tab=notebook', { waitUntil: 'domcontentloaded' });
        assert(await p1.getAttribute('#tab-notebook', 'aria-selected') === 'true', '#tab-notebook selected');
        assert(await p1.getAttribute('#tab-console', 'aria-selected') === 'false', '#tab-console unselected');
        assert(await p1.isVisible('#panel-notebook') && await p1.isHidden('#panel-console'), '#panel-notebook visible');
        assert(await p1.evaluate(() => localStorage.getItem('pharo-wasm.tab')) === 'notebook',
               'localStorage recorded notebook tab');
        assert(new URL(p1.url()).searchParams.has('tab') === false,
               'tab query param stripped from URL: ' + p1.url());

        // Switching to Console and reloading must stay on Console (no snap-back)
        await p1.click('#tab-console');
        assert(await p1.getAttribute('#tab-console', 'aria-selected') === 'true', '#tab-console selected after click');
        assert(await p1.evaluate(() => localStorage.getItem('pharo-wasm.tab')) === 'console',
               'localStorage updated to console');
        await p1.reload({ waitUntil: 'domcontentloaded' });
        assert(await p1.getAttribute('#tab-console', 'aria-selected') === 'true', '#tab-console stays selected after reload');
        assert(await p1.getAttribute('#tab-notebook', 'aria-selected') === 'false', '#tab-notebook unselected after reload');
        assert(await p1.isVisible('#panel-console') && await p1.isHidden('#panel-notebook'), '#panel-console visible after reload');
      } finally { await p1.close(); }

      // Persist notebook again, then verify ?tab=console overrides localStorage and strips tab
      const p2 = await ctx.newPage();
      watchShell(p2);
      try {
        await p2.goto(base + 'index.html?tab=notebook', { waitUntil: 'domcontentloaded' });
        assert(await p2.getAttribute('#tab-notebook', 'aria-selected') === 'true', '#tab-notebook persisted');
        assert(await p2.evaluate(() => localStorage.getItem('pharo-wasm.tab')) === 'notebook',
               'localStorage recorded notebook again');
      } finally { await p2.close(); }

      const p3 = await ctx.newPage();
      watchShell(p3);
      try {
        await p3.goto(base + 'index.html?tab=console', { waitUntil: 'domcontentloaded' });
        assert(await p3.getAttribute('#tab-console', 'aria-selected') === 'true', '#tab-console selected over localStorage');
        assert(await p3.getAttribute('#tab-notebook', 'aria-selected') === 'false', '#tab-notebook unselected');
        assert(await p3.isVisible('#panel-console') && await p3.isHidden('#panel-notebook'), '#panel-console visible');
        assert(await p3.evaluate(() => localStorage.getItem('pharo-wasm.tab')) === 'console',
               'localStorage updated to console');
        assert(new URL(p3.url()).searchParams.has('tab') === false,
               'tab query param stripped on ?tab=console: ' + p3.url());
      } finally { await p3.close(); }
    } finally { await ctx.close(); }
  });

  await check('Service Worker precaches offline shell and boots saved Pharo VM completely offline', async () => {
    const offlineErrors = [];
    const offlineCtx = await t.browser.newContext({
      viewport: { width: 1280, height: 800 },
      serviceWorkers: 'allow',
    });
    try {
      await offlineCtx.exposeFunction('__cspViolation', s => offlineErrors.push('CSP violation: ' + s));
      await offlineCtx.addInitScript(CSP_INIT);
      const p = await offlineCtx.newPage();
      const onConsole = m => { if (m.type() === 'error') offlineErrors.push('console: ' + m.text()); };
      p.on('console', onConsole);
      p.on('pageerror', e => offlineErrors.push('pageerror: ' + e.message));
      p.on('worker', w => w.on('console', m => {
        if (m.type() === 'error') offlineErrors.push('worker console: ' + m.text());
      }));

      const waitReady = (timeout = 90000) => p.waitForFunction(
        () => document.getElementById('status').dataset.state === 'waiting' &&
              /(^|\n)st> $/.test(document.getElementById('term').textContent),
        null,
        { timeout }
      );
      const evalConsole = async (expr, wantRe, timeout = 30000) => {
        const at = (await p.$eval('#term', e => e.textContent)).length;
        await p.fill('#line', expr);
        await p.press('#line', 'Enter');
        await p.waitForFunction(
          ([src, at]) => new RegExp(src).test(document.getElementById('term').textContent.slice(at)) &&
                         document.getElementById('status').dataset.state === 'waiting',
          [wantRe.source, at],
          { timeout }
        );
      };

      await p.goto(base + 'index.html', { waitUntil: 'domcontentloaded' });

      const swSupported = await p.evaluate(async () => {
        if (!('serviceWorker' in navigator)) return false;
        try {
          await navigator.serviceWorker.getRegistrations();
          return true;
        } catch (e) {
          return false;
        }
      });
      if (t.name === 'chromium') assert(swSupported, 'Chromium must support Service Workers');
      if (!swSupported) {
        console.log(`  # ${t.name}: serviceWorker unavailable in ephemeral context; skipping offline SW check`);
        return;
      }

      // Wait for SW activation and Console VM prompt
      const reg = await p.evaluate(() => Promise.race([
        navigator.serviceWorker.ready.then(async r => {
          const sw = r.active;
          if (sw && sw.state !== 'activated') {
            await new Promise(resolve => {
              const onChange = () => {
                if (sw.state === 'activated' || sw.state === 'redundant') {
                  sw.removeEventListener('statechange', onChange);
                  resolve();
                }
              };
              sw.addEventListener('statechange', onChange);
            });
          }
          return {
            scope: r.scope,
            state: sw && sw.state,
            controlled: !!navigator.serviceWorker.controller,
          };
        }),
        new Promise((_, rej) => setTimeout(() => rej(new Error('timed out waiting for navigator.serviceWorker.ready')), 60000)),
      ]));
      assert(reg.scope === base && reg.state === 'activated',
             'active SW with scope ' + base + ': ' + JSON.stringify(reg));

      await waitReady();
      await evalConsole('Smalltalk at: #OfflineMarker put: 42', /\n42\nst> $/);

      // Save the image into IndexedDB and wait for the saved notice and ?slot=
      await p.evaluate(() => { document.getElementById('notice-text').textContent = ''; });
      await p.click('#save');
      await p.waitForFunction(
        () => /saved in this browser/.test(document.getElementById('notice-text').textContent) &&
              !document.getElementById('notice').hidden &&
              !!new URLSearchParams(location.search).get('slot') &&
              document.getElementById('status').dataset.state === 'waiting',
        null,
        { timeout: 60000 }
      );
      const savedSlot = new URL(p.url()).searchParams.get('slot');
      assert(savedSlot && savedSlot.length > 0, 'saved slot in URL: ' + p.url());

      // Verify Cache Storage contents (C1 precache allowlist + M1 no image/changes/sw.js)
      const cacheName = 'pharo-vm-' + build;
      const cacheKeys = await p.evaluate(() => caches.keys());
      assert(cacheKeys.includes(cacheName), `cache ${cacheName} in ${JSON.stringify(cacheKeys)}`);

      const requiredCached = [
        'world.html',
        'index.html',
        'app.webmanifest',
        'manifest.json',
        'world.js',
        'page.js',
        'vm-worker.js',
        'pharo-web.js',
        'pharo-web.wasm',
        'st/web-repl.st',
      ];
      if (sourcesUrl) requiredCached.push(sourcesUrl);

      const cacheCheck = await p.evaluate(async ([name, urls]) => {
        const cache = await caches.open(name);
        const matches = {};
        for (const u of urls) matches[u] = !!(await cache.match(u, { ignoreSearch: true }));
        const paths = (await cache.keys()).map(req => new URL(req.url).pathname);
        return { matches, paths };
      }, [cacheName, requiredCached]);
      for (const u of requiredCached)
        assert(cacheCheck.matches[u], `expected ${u} in cache ${cacheName}: ${JSON.stringify(cacheCheck.matches)}`);

      const forbidden = cacheCheck.paths.filter(u => /\.(image|changes)\.gz$/i.test(u) || /\/sw\.js$/i.test(u));
      assert(forbidden.length === 0,
             `cache ${cacheName} must not contain *.image.gz, *.changes.gz, or sw.js: ${JSON.stringify(forbidden)}`);

      // Disable HTTP cache via CDP on Chromium BEFORE going offline so nothing
      // can sneak through from HTTP immutable cache
      if (t.name === 'chromium') {
        const cdp = await offlineCtx.newCDPSession(p);
        await cdp.send('Network.setCacheDisabled', { cacheDisabled: true });
      }

      // Go completely offline and reload the saved Console slot
      await offlineCtx.setOffline(true);

      await p.reload({ waitUntil: 'domcontentloaded' });
      assert(await p.title() === 'Pharo Console', 'offline reload index.html title: ' + await p.title());
      assert(new URL(p.url()).searchParams.get('slot') === savedSlot,
             'offline reload kept slot ' + savedSlot + ': ' + p.url());
      await waitReady();
      await evalConsole('Smalltalk at: #OfflineMarker', /\n42\nst> $/);

      // Navigate offline to world.html?slot=<savedSlot> when the build has a
      // world image (WASM_WORLD=OFF builds have no world image, as GNUmakefile notes)
      if (manifest.world) {
        await p.goto(base + 'world.html?slot=' + encodeURIComponent(savedSlot), { waitUntil: 'domcontentloaded' });
        assert(await p.title() === 'Pharo World', 'offline world.html title: ' + await p.title());
        assert(await p.$eval('#world', e => e.tagName) === 'CANVAS', 'offline world.html has #world canvas');
        await p.waitForFunction(() => {
          const pw = window.PharoWorld;
          if (!pw || !pw.images || !pw.stats) return false;
          const st = document.getElementById('status');
          return pw.stats.starts >= 1 && pw.stats.frames >= 1 && st && st.dataset.state === 'running';
        }, null, { timeout: 60000 });
      } else {
        console.log(`  # ${t.name}: skip offline world boot (manifest.world is false)`);
      }

      const mf = await p.evaluate(async url => {
        const r = await fetch(url);
        const json = r.ok ? await r.json() : null;
        return { status: r.status, build: json && json.build };
      }, 'manifest.json' + q);
      assert(mf.status === 200 && mf.build === build,
             'offline manifest.json: ' + JSON.stringify(mf));

      // Zero console, page, worker, or CSP errors across full offline VM boot
      assert(offlineErrors.length === 0, 'offline VM errors: ' + offlineErrors.join('\n'));

      // Minor 3: uncached arbitrary paths must fail offline rather than falling back to world.html.
      // Detach only console listener for the intentional negative fetch (browser logs a network
      // error on rejected fetch) while keeping pageerror, worker, and CSP listeners active.
      p.off('console', onConsole);
      const missing = await p.evaluate(async () => {
        try {
          const r = await fetch('nonexistent-offline-check.txt');
          const text = await r.text();
          return { ok: r.ok, status: r.status, looksLikeHtml: /<!doctype html|<html/i.test(text) };
        } catch (e) {
          return { rejected: true, message: String((e && e.message) || e) };
        }
      });
      assert(missing.rejected === true || (!missing.ok && !missing.looksLikeHtml),
             'nonexistent-offline-check.txt must fail offline, not serve world.html: ' + JSON.stringify(missing));

      const navProbe = await offlineCtx.newPage();
      try {
        let navFailed = false;
        let navText = '';
        try {
          const resp = await navProbe.goto(base + 'THIRD-PARTY-NOTICES.txt', { waitUntil: 'domcontentloaded' });
          navText = resp ? await resp.text() : '';
          if (!resp || !resp.ok()) navFailed = true;
        } catch (e) {
          navFailed = true;
        }
        assert(navFailed || !/<title>\s*Pharo World\s*<\/title>/i.test(navText),
               'offline navigation to THIRD-PARTY-NOTICES.txt must not fall back to world.html');
      } finally { await navProbe.close(); }

      assert(offlineErrors.length === 0, 'offline probe errors: ' + offlineErrors.join('\n'));
    } finally { await offlineCtx.close(); }
  });
});
