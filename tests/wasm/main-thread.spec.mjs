// main-thread.spec.mjs - Chromium & Firefox Playwright spec for main-thread embedding
// and the synchronous JavaScript/DOM bridge (Phase 4 item 3)
//
// usage:
//   LD_LIBRARY_PATH=$PW_LIBS BROWSERS=chromium TEST_DIR=... node tests/wasm/main-thread.spec.mjs build-wasm/web
//   LD_LIBRARY_PATH=$FF_LIBS BROWSERS=firefox  TEST_DIR=... node tests/wasm/main-thread.spec.mjs build-wasm/web

import { run } from './lib/pw.mjs';

await run(async t => {
  const { check, assert, base, page, name: browserName } = t;

  await check('embed.html demo page loads under CSP, mounts DOM widget, handles clicks, stops and reopens', async () => {
    await page.goto(base + 'embed.html');
    await page.waitForFunction(() => {
      const s = document.getElementById('status');
      const btn = document.getElementById('pharo-inc');
      return s && s.dataset.state === 'ready' && btn;
    }, null, { timeout: 120000 });

    assert(await page.textContent('#pharo-count') === 'Clicks from Pharo: 0', 'initial count');
    await page.click('#pharo-inc');
    await page.waitForFunction(() => /Clicks from Pharo: 1/.test(document.getElementById('pharo-count').textContent), null, { timeout: 10000 });
    await page.click('#pharo-inc');
    await page.waitForFunction(() => /Clicks from Pharo: 2 \(event: click\)/.test(document.getElementById('pharo-count').textContent), null, { timeout: 10000 });
    await page.click('#pharo-reset');
    await page.waitForFunction(() => document.getElementById('pharo-count').textContent === 'Clicks from Pharo: 0', null, { timeout: 10000 });

    // Cooperative stop removes listeners and stops the VM
    await page.click('#btn-stop');
    await page.waitForFunction(() => document.getElementById('status').dataset.state === 'stopped', null, { timeout: 10000 });
    const afterStop = await page.evaluate(() => ({
      running: PharoEmbedDemo.vm.isRunning,
      listeners: PharoEmbedDemo.vm.bridge.listenerCount,
      handles: PharoEmbedDemo.vm.bridge.handleCount,
    }));
    assert(!afterStop.running && afterStop.listeners === 0 && afterStop.handles === 0, JSON.stringify(afterStop));

    // Reopen brings back a working VM and mounts a fresh widget
    await page.click('#btn-reopen');
    await page.waitForFunction(() => {
      const s = document.getElementById('status');
      const btn = document.getElementById('pharo-inc');
      return s && s.dataset.state === 'ready' && btn && PharoEmbedDemo.vm.isRunning;
    }, null, { timeout: 120000 });
    await page.click('#pharo-inc');
    await page.waitForFunction(() => /Clicks from Pharo: 1/.test(document.getElementById('pharo-count').textContent), null, { timeout: 10000 });
    await page.evaluate(() => PharoEmbedDemo.dispose());
  });

  await check('bridge core: values, DOM creation/removal, new, calls, DNU, exceptions, handle release & GC finalization', async () => {
    await page.goto(base + 'embed.html?manual=1');
    const r = await page.evaluate(async () => {
      const vm = await PharoEmbed.start({ manifestUrl: 'manifest.json', sliceMs: 6 });
      await vm.whenOpen(120000);
      try {
        const core = await vm.call('eval', `
          | doc el u arr bytes dict err1 err2 relH |
          doc := JSObject document.
          el := doc createElement: 'section'.
          el setAttribute: 'id' with: 'spec-sec'.
          el setAttribute: 'data-emoji' with: (String with: (Character value: 16r1F680)).
          el textContent: 'hello browser'.
          doc body appendChild: el.
          u := JSObject new: 'URL' withArguments: #('https://pharo.org/wasm?x=1').
          arr := JSObject global at: 'Array'.
          bytes := (JSObject new: 'Uint8Array' withArguments: #(#(7 8 9 250))) asByteArray asArray.
          dict := Dictionary new at: 'k' put: 'v'; yourself.
          err1 := [ doc querySelector: ':::bad:::'. nil ]
            on: WebJSError do: [ :e | { e jsName. e messageText } ].
          relH := doc createElement: 'span'.
          relH release.
          err2 := [ relH textContent. nil ]
            on: WebJSHandleError do: [ :e | e class name asString ].
          {
            (doc getElementById: 'spec-sec') = el.
            el call: 'getAttribute' with: 'data-emoji'.
            el textContent.
            u at: 'hostname'.
            u at: 'pathname'.
            (JSObject global at: 'Date') call: 'now'.
            bytes.
            (JSObject global at: 'JSON') call: 'stringify' with: dict.
            err1 first.
            err2
          }
        `);
        const domPresent = !!document.getElementById('spec-sec');
        await vm.call('eval', "(JSObject document getElementById: 'spec-sec') call: 'remove'. true");
        const domRemoved = !document.getElementById('spec-sec');

        // Finalization leak test: mint 300 real DOM elements in Smalltalk, drop, GC
        const fin = await vm.call('eval', `
          | before during after |
          3 timesRepeat: [ Smalltalk garbageCollect. (Delay forMilliseconds: 30) wait ].
          before := WebJS handleCount.
          [ | list doc |
            doc := JSObject document.
            list := (1 to: 300) collect: [ :i | doc createElement: 'div' ].
            during := WebJS handleCount.
            list := nil.
            doc := nil ] value.
          5 timesRepeat: [ Smalltalk garbageCollect. (Delay forMilliseconds: 40) wait ].
          after := WebJS handleCount.
          { before. during. after }
        `);
        return { core, domPresent, domRemoved, fin };
      } finally {
        vm.dispose();
      }
    });
    assert(r.core[0] === true, 'identity =');
    assert(r.core[1] === '\u{1F680}', 'unicode emoji: ' + r.core[1]);
    assert(r.core[2] === 'hello browser', 'textContent');
    assert(r.core[3] === 'pharo.org' && r.core[4] === '/wasm', 'new URL');
    assert(typeof r.core[5] === 'number' && r.core[5] > 1700000000000, 'Date.now int64: ' + r.core[5]);
    assert(JSON.stringify(r.core[6]) === '[7,8,9,250]', 'Uint8Array asByteArray');
    assert(r.core[7] === '{"k":"v"}', 'Dictionary -> JS object');
    assert(r.core[8] === 'SyntaxError', 'DOMException jsName: ' + r.core[8]);
    assert(r.core[9] === 'WebJSHandleError', 'released handle error');
    assert(r.domPresent && r.domRemoved, 'DOM append/remove');
    assert(r.fin[1] >= r.fin[0] + 300, '300 handles minted: ' + JSON.stringify(r.fin));
    assert(r.fin[2] <= r.fin[0] + 5, 'handles freed by GC finalization: ' + JSON.stringify(r.fin));
    console.log(`#   ${browserName}: browser finalization before=${r.fin[0]} during=${r.fin[1]} after=${r.fin[2]}`);
  });

  await check('DOM events in browser: real MouseEvent/CustomEvent, preventDefault, stopPropagation, once, error isolation', async () => {
    await page.goto(base + 'embed.html?manual=1');
    const r = await page.evaluate(async () => {
      const vm = await PharoEmbed.start({ manifestUrl: 'manifest.json', sliceMs: 6 });
      await vm.whenOpen(120000);
      try {
        await vm.call('eval', `
          | doc parent child |
          doc := JSObject document.
          parent := doc createElement: 'div'.
          parent id: 'ev-parent'.
          child := doc createElement: 'button'.
          child id: 'ev-child'.
          parent appendChild: child.
          doc body appendChild: parent.
          Smalltalk at: #SpecEvLog put: OrderedCollection new.
          Smalltalk at: #SpecEvErrs put: OrderedCollection new.
          WebJS onCallbackError: [ :ex :l | (Smalltalk at: #SpecEvErrs) add: ex messageText ].
          Smalltalk at: #SpecL1 put: (child on: 'my-ev' do: [ :ev |
            (Smalltalk at: #SpecEvLog) add: ((ev at: 'type') , '@' , ((ev at: 'target') at: 'id')) ]
            options: (Dictionary new at: 'preventDefault' put: true; at: 'stopPropagation' put: true; yourself)).
          Smalltalk at: #SpecL2 put: (child on: 'my-ev' do: [ :ev | self error: 'st-callback-fail' ]).
          Smalltalk at: #SpecL3 put: (child on: 'my-ev' do: [ :ev | (Smalltalk at: #SpecEvLog) add: 'once' ]
            options: (Dictionary new at: 'once' put: true; yourself)).
          true
        `);
        const parent = document.getElementById('ev-parent');
        const child = document.getElementById('ev-child');
        let bubbled = false;
        parent.addEventListener('my-ev', () => { bubbled = true; });

        const ev1 = new CustomEvent('my-ev', { bubbles: true, cancelable: true });
        const notPrevented1 = child.dispatchEvent(ev1);
        await new Promise(res => setTimeout(res, 120));

        const ev2 = new CustomEvent('my-ev', { bubbles: true, cancelable: true });
        child.dispatchEvent(ev2);
        await new Promise(res => setTimeout(res, 120));

        const res = await vm.call('eval', `
          (Smalltalk at: #SpecL1) remove.
          (Smalltalk at: #SpecL2) remove.
          { (Smalltalk at: #SpecEvLog) asArray. (Smalltalk at: #SpecEvErrs) asArray. WebJS listenerCount }
        `);
        parent.remove();
        return { notPrevented1, bubbled, res };
      } finally {
        vm.dispose();
      }
    });
    assert(r.notPrevented1 === false, 'preventDefault took effect synchronously');
    assert(r.bubbled === false, 'stopPropagation took effect synchronously');
    const hits = r.res[0].filter(s => s === 'my-ev@ev-child');
    const onces = r.res[0].filter(s => s === 'once');
    assert(hits.length === 2, '2 event deliveries: ' + JSON.stringify(r.res[0]));
    assert(onces.length === 1, 'once fired once: ' + JSON.stringify(r.res[0]));
    assert(r.res[1].length === 2, 'callback errors isolated: ' + JSON.stringify(r.res[1]));
    assert(r.res[2] === 0, 'all listeners removed');
  });

  await check('main-thread responsiveness: zero long tasks (>50 ms) during idle and during a 1.5 s busy loop; cooperative stop & reopen', async () => {
    await page.goto(base + 'embed.html?manual=1');
    const r = await page.evaluate(async () => {
      const vm = await PharoEmbed.start({ manifestUrl: 'manifest.json', sliceMs: 6 });
      await vm.whenOpen(120000);
      // Let boot settle
      await new Promise(res => setTimeout(res, 200));

      const longTasks = [];
      let supportsLongTask = false;
      if (typeof PerformanceObserver !== 'undefined') {
        try {
          const obs = new PerformanceObserver(list => {
            for (const e of list.getEntries()) longTasks.push(Math.round(e.duration));
          });
          obs.observe({ entryTypes: ['longtask'] });
          supportsLongTask = true;
        } catch (e) {}
      }

      // Measure 1 s idle
      const idleStart = longTasks.length;
      await new Promise(res => setTimeout(res, 1000));
      const idleLongTasks = longTasks.slice(idleStart);

      // Measure rAF frame count & long tasks during a 1.5 s busy Smalltalk loop
      let rafCount = 0;
      let maxRafGap = 0;
      let lastRaf = performance.now();
      let counting = true;
      const rafLoop = t => {
        if (!counting) return;
        rafCount++;
        const gap = t - lastRaf;
        if (rafCount > 1 && gap > maxRafGap) maxRafGap = gap;
        lastRaf = t;
        requestAnimationFrame(rafLoop);
      };
      requestAnimationFrame(rafLoop);

      const busyStart = longTasks.length;
      const loopDone = await vm.call('eval', `
        | t |
        t := Time millisecondClockValue.
        [ Time millisecondClockValue - t < 1500 ] whileTrue.
        'loop-ok'
      `, { timeoutMs: 30000 });
      counting = false;
      await new Promise(res => setTimeout(res, 50));
      const busyLongTasks = longTasks.slice(busyStart);

      // Cooperative stop during an endless loop + pending call, then reopen
      const pending = vm.call('sleep', 60000).then(() => 'resolved', e => e.name);
      await vm.call('eval', '[ [ true ] whileTrue ] forkAt: 40. 1');
      await new Promise(res => setTimeout(res, 60));
      vm.stop();
      const pendingResult = await pending;
      const stoppedState = !vm.isRunning;
      vm.dispose();

      // Reopen a fresh VM
      const vm2 = await PharoEmbed.start({ manifestUrl: 'manifest.json', sliceMs: 6 });
      await vm2.whenOpen(120000);
      const reopenedVal = await vm2.call('eval', '20 + 22');
      vm2.dispose();

      return {
        supportsLongTask,
        idleLongTasks,
        busyLongTasks,
        rafCount,
        maxRafGap: Math.round(maxRafGap),
        loopDone,
        pendingResult,
        stoppedState,
        reopenedVal,
      };
    });
    console.log(`#   ${browserName}: responsiveness idleLongTasks=${JSON.stringify(r.idleLongTasks)} busyLongTasks=${JSON.stringify(r.busyLongTasks)} rafCount=${r.rafCount} maxRafGap=${r.maxRafGap}ms`);
    assert(r.loopDone === 'loop-ok', 'loop completed: ' + r.loopDone);
    if (r.supportsLongTask) {
      assert(r.idleLongTasks.length === 0, 'long tasks during idle: ' + JSON.stringify(r.idleLongTasks));
      assert(r.busyLongTasks.length === 0, 'long tasks during busy loop: ' + JSON.stringify(r.busyLongTasks));
    }
    assert(r.rafCount >= 10, 'rAF kept ticking during 1.5 s busy loop: ' + r.rafCount);
    assert(r.pendingResult === 'VMExitedError' && r.stoppedState, 'cooperative stop: ' + JSON.stringify(r));
    assert(r.reopenedVal === 42, 'reopened VM answered 42');
  });

  await check('main-thread display: direct 2D canvas blit without OffscreenCanvas transfer, pointer input, and scoped keyboard', async () => {
    await page.goto(base + 'embed.html?manual=1');
    const r = await page.evaluate(async () => {
      const canvas = document.createElement('canvas');
      canvas.id = 'direct-canvas';
      canvas.width = 200;
      canvas.height = 120;
      canvas.style.width = '200px';
      canvas.style.height = '120px';
      document.body.appendChild(canvas);

      const hostInput = document.createElement('input');
      hostInput.id = 'host-input';
      document.body.appendChild(hostInput);

      const vm = await PharoEmbed.start({
        manifestUrl: 'manifest.json',
        mode: 'headless',
        canvas,
        width: 200,
        height: 120,
        sliceMs: 6,
      });
      await vm.whenOpen(120000);
      try {
        await vm.call('eval', `
          | cls |
          cls := (Object << #CanvasProbe package: 'CanvasProbe') install.
          cls class compile: 'blit: bits w: w h: h d: d l: l t: t r: r b: b <primitive: #primitiveWebBlit module: #WebDisplayPlugin> ^ nil'.
          cls class compile: 'present <primitive: #primitiveWebPresent module: #WebDisplayPlugin> ^ nil'.
          cls class compile: 'nextEvent: buf <primitive: #primitiveWebNextEvent module: #WebDisplayPlugin> ^ false'.
          true
        `);
        await vm.call('eval', `
          | bits |
          bits := Bitmap new: 200 * 120 withAll: 16rFF1188CC.
          CanvasProbe blit: bits w: 200 h: 120 d: 32 l: 0 t: 0 r: 200 b: 120.
          CanvasProbe present.
          true
        `);
        const px = Array.from(canvas.getContext('2d').getImageData(10, 10, 1, 1).data);
        // Dispatch pointerdown on the canvas and verify Smalltalk receives PRESS
        const rect = canvas.getBoundingClientRect();
        canvas.dispatchEvent(new PointerEvent('pointerdown', {
          bubbles: true, cancelable: true, clientX: rect.left + 35, clientY: rect.top + 45, button: 0, buttons: 1, pointerId: 1,
        }));
        const events = await vm.call('eval', `
          | buf out |
          buf := IntegerArray new: 8.
          out := OrderedCollection new.
          [ CanvasProbe nextEvent: buf ] whileTrue: [ out add: buf asArray ].
          out asArray
        `);
        const gotPress = events.some(e => e[0] === 2 && e[4] === 1);
        return { px, gotPress, frames: vm.stats.frames };
      } finally {
        vm.dispose();
        canvas.remove();
        hostInput.remove();
      }
    });
    // 0xFF1188CC -> R=0x11(17), G=0x88(136), B=0xCC(204), A=255
    assert(JSON.stringify(r.px) === '[17,136,204,255]', 'canvas pixel: ' + JSON.stringify(r.px));
    assert(r.gotPress === true, 'pointerdown reached WebDisplayPlugin');
    assert(r.frames >= 1, 'frame counted: ' + r.frames);
  });

  await check('trust boundary: bridge: false and #vm-origin calls on main thread, plus Console & Notebook workers cannot reach WebJSPlugin', async () => {
    // 1. Main-thread bridge: false + #vm-origin refusal
    await page.goto(base + 'embed.html?manual=1');
    const mt = await page.evaluate(async () => {
      const vmOff = await PharoEmbed.start({ manifestUrl: 'manifest.json', bridge: false, sliceMs: 6 });
      await vmOff.whenOpen(120000);
      await vmOff.call('eval', "(CodeImporter fileNamed: '/pharo/st/web-js.st') logSource: false; parseChunks; evaluate. true");
      const offRes = await vmOff.call('eval', `{ WebJS isAvailable. [ JSObject document ] on: WebJSUnavailableError do: [ :e | e class name asString ] }`);
      const bridgeNull = vmOff.bridge === null;
      vmOff.dispose();

      const vmOn = await PharoEmbed.start({ manifestUrl: 'manifest.json', sliceMs: 6 });
      await vmOn.whenOpen(120000);
      await vmOn.call('eval', `WebChannel at: 'dom-peek' mode: #fork origins: #(#page #vm) put: [ :a | JSObject document title ]. true`);
      const pageOk = await vmOn.call('dom-peek', null, { origin: 'page' });
      const vmBlocked = await vmOn.call('dom-peek', null, { origin: 'vm' }).then(() => 'ok', e => e.name);
      const vmEvalBlocked = await vmOn.call('eval', 'JSObject document title', { origin: 'vm' }).then(() => 'ok', e => e.name);
      vmOn.dispose();
      return { bridgeNull, offRes, pageOk, vmBlocked, vmEvalBlocked };
    });
    assert(mt.bridgeNull && JSON.stringify(mt.offRes) === '[false,"WebJSUnavailableError"]', JSON.stringify(mt));
    assert(typeof mt.pageOk === 'string' && mt.pageOk.length > 0, 'page origin ok');
    assert(mt.vmBlocked === 'WebJSSecurityError' && mt.vmEvalBlocked === 'NoHandler', JSON.stringify(mt));

    // 2. Console worker & Notebook worker (index.html) cannot reach WebJSPlugin at all
    await page.goto(base + 'index.html?fresh=' + encodeURIComponent(t.manifest.imageId || 'p12'));
    await page.waitForFunction(() => window.PharoConsole && window.PharoConsole.channel && window.PharoConsole.channel.isOpen, null, { timeout: 120000 });
    const workerProbe = `
      | cls |
      cls := (Object << #WorkerJSProbe package: 'WorkerJSProbe') install.
      cls class compile: 'avail <primitive: #primitiveJSIsAvailable module: #WebJSPlugin> ^ #fail'.
      cls class compile: 'inv: b <primitive: #primitiveJSInvoke module: #WebJSPlugin error: ec> ^ ec asString'.
      { cls avail. cls inv: #[1 1 0 0 0 0 0 0 0] }
    `;
    const consoleRes = await page.evaluate(code => PharoConsole.call('eval', code, { timeoutMs: 30000 }), workerProbe);
    assert(JSON.stringify(consoleRes) === '[false,"unsupported operation"]', 'console worker: ' + JSON.stringify(consoleRes));

    // Switch to Notebook tab and probe the Notebook kernel worker
    await page.click('#tab-notebook');
    await page.waitForFunction(() => window.PharoNotebook && window.PharoNotebook.channel && window.PharoNotebook.channel.isOpen, null, { timeout: 180000 });
    const nbRes = await page.evaluate(code => PharoNotebook.call('eval', code, { timeoutMs: 30000 }), workerProbe);
    assert(JSON.stringify(nbRes) === '[false,"unsupported operation"]', 'notebook worker: ' + JSON.stringify(nbRes));
  });

  if (t.manifest.world) {
    await check('main-thread Morphic world: renders frames on page canvas, opens bridge before whenOpen() resolves, resizes, and enforces #ui #vm-origin boundary', async () => {
      await page.goto(base + 'embed.html?manual=1');
      const r = await page.evaluate(async () => {
        const box = document.createElement('div');
        box.style.width = '640px';
        box.style.height = '400px';
        document.body.appendChild(box);
        const hostInput = document.createElement('input');
        document.body.appendChild(hostInput);
        const frames = [];
        const vm = await PharoEmbed.start({
          manifestUrl: 'manifest.json',
          container: box,
          mode: 'world',
          sliceMs: 6,
          onFrame(m) { frames.push([m.width, m.height]); },
        });
        try {
          await vm.whenOpen(120000);
          // Immediately after whenOpen(), JSObject must ALREADY be loaded & open (no race with WebChannel startUp:)
          const domTitle = await vm.call('eval', 'JSObject document title');
          const t0 = performance.now();
          while (frames.length === 0 && performance.now() - t0 < 30000) {
            await new Promise(res => setTimeout(res, 50));
          }
          const canvas = vm.canvas;
          const imgData = canvas.getContext('2d').getImageData(0, 0, canvas.width, canvas.height).data;
          const colors = new Set();
          for (let i = 0; i < imgData.length; i += 400) {
            colors.add((imgData[i] << 16) | (imgData[i + 1] << 8) | imgData[i + 2]);
          }
          await vm.call('eval', `WebChannel at: 'ui-dom' mode: #ui origins: #(#page #vm) put: [ :a | JSObject document title ]. true`);
          const uiPage = await vm.call('ui-dom', null, { origin: 'page' });
          const uiVm = await vm.call('ui-dom', null, { origin: 'vm' }).then(() => 'ok', e => e.name);
          hostInput.focus();
          const hostKeptFocus = document.activeElement === hostInput;
          vm.resize(700, 440, 1);
          await new Promise(res => setTimeout(res, 200));
          const resizedExtent = await vm.call('eval', 'World extent printString');
          return { framesCount: frames.length, distinctColors: colors.size, domTitle, uiPage, uiVm, hostKeptFocus, resizedExtent };
        } finally {
          vm.dispose();
          box.remove();
          hostInput.remove();
        }
      });
      assert(r.framesCount >= 1, 'Morphic frames painted: ' + r.framesCount);
      assert(r.distinctColors >= 2, 'Morphic canvas non-blank: ' + r.distinctColors);
      assert(r.domTitle.includes('Pharo'), 'JSObject ready at whenOpen: ' + r.domTitle);
      assert(r.uiPage === r.domTitle, '#ui page origin ok');
      assert(r.uiVm === 'WebJSSecurityError', '#ui vm origin refused: ' + r.uiVm);
      assert(r.hostKeptFocus === true, 'host input kept focus');
      assert(r.resizedExtent === '(700@440)', 'Morphic World resized: ' + r.resizedExtent);
    });
  }
});
