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
    if (t.manifest.world) {
      const worldCheck = await page.evaluate(async () => {
        const canvases = document.querySelectorAll('#world-stage canvas');
        const c = canvases[0];
        let distinctColors = 0;
        if (c && c.width > 0 && c.height > 0) {
          const data = c.getContext('2d').getImageData(0, 0, c.width, c.height).data;
          const colors = new Set();
          for (let i = 0; i < data.length; i += 400) {
            colors.add((data[i] << 16) | (data[i + 1] << 8) | data[i + 2]);
          }
          distinctColors = colors.size;
        }
        const labels = await PharoEmbedDemo.vm.call('eval',
          '((World submorphs select: [ :m | m isKindOf: SystemWindow ]) collect: [ :w | w label asString ]) asArray');
        const ph = document.getElementById('world-placeholder');
        return {
          mode: PharoEmbedDemo.vm.mode,
          frames: PharoEmbedDemo.vm.stats.frames,
          canvasCount: canvases.length,
          distinctColors,
          placeholderHidden: !!(ph && ph.hidden),
          playgroundBtnEnabled: !document.getElementById('btn-playground').disabled,
          labels,
        };
      });
      assert(worldCheck.mode === 'world' && worldCheck.frames >= 1 && worldCheck.canvasCount === 1 &&
        worldCheck.distinctColors >= 2 && worldCheck.placeholderHidden && worldCheck.playgroundBtnEnabled &&
        Array.isArray(worldCheck.labels) && worldCheck.labels.some(l => l.includes('Playground')),
        'embedded Pharo World + Playground: ' + JSON.stringify(worldCheck));
    } else {
      const headlessCheck = await page.evaluate(() => {
        const ph = document.getElementById('world-placeholder');
        return {
          mode: PharoEmbedDemo.vm.mode,
          placeholderHidden: !!(ph && ph.hidden),
          playgroundBtnDisabled: document.getElementById('btn-playground').disabled,
        };
      });
      assert(headlessCheck.mode === 'headless' && !headlessCheck.placeholderHidden && headlessCheck.playgroundBtnDisabled,
        'headless fallback without world image: ' + JSON.stringify(headlessCheck));
    }
    // Finding 16b: .metrics wraps cleanly between items, not word-by-word
    const metricsCss = await page.evaluate(() => {
      const m = document.querySelector('.metrics');
      const spans = [...m.querySelectorAll(':scope > span')];
      return {
        flexWrap: getComputedStyle(m).flexWrap,
        spansNowrap: spans.every(s => getComputedStyle(s).whiteSpace === 'nowrap'),
      };
    });
    assert(metricsCss.flexWrap === 'wrap' && metricsCss.spansNowrap, 'metrics CSS: ' + JSON.stringify(metricsCss));

    // Finding 2 & Round 2 Item 11: repeated "Run in Pharo" must not leak DOM listeners (stays at 2) and must not flake
    for (let i = 0; i < 3; i++) {
      await page.evaluate(() => { document.getElementById('result').textContent = ''; });
      await page.click('#btn-run');
      await page.waitForFunction(() => /Widget mounted/.test(document.getElementById('result').textContent) && !document.getElementById('btn-run').disabled, null, { timeout: 30000 });
    }
    const listenersAfterRuns = await page.evaluate(() => PharoEmbedDemo.vm.bridge.listenerCount);
    assert(listenersAfterRuns === 2, 'listeners after 3 Runs must stay 2, got ' + listenersAfterRuns);

    // Round 2 Item 2: 3 overlapping programmatic Runs must leave 1 widget and 2 listeners (no interleaving)
    const overlap = await page.evaluate(async () => {
      const code = document.getElementById('st-code').value;
      await Promise.all([PharoEmbedDemo.run(code), PharoEmbedDemo.run(code), PharoEmbedDemo.run(code)]);
      await new Promise(r => setTimeout(r, 200));
      return {
        widgets: document.querySelectorAll('#dom-stage #pharo-widget').length,
        listeners: PharoEmbedDemo.vm.bridge.listenerCount,
      };
    });
    assert(overlap.widgets === 1 && overlap.listeners === 2, 'overlapping Runs: ' + JSON.stringify(overlap));

    // Item 6d: embed.html's .row rule must be scoped to #controls > .row so Pharo-made DOM with class="row" is not restyled
    const rowCss = await page.evaluate(() => {
      const stage = document.getElementById('dom-stage');
      const r = document.createElement('div');
      r.className = 'row';
      stage.appendChild(r);
      const stageDisplay = getComputedStyle(r).display;
      r.remove();
      const ctlRow = document.querySelector('#controls > .row');
      return { stageDisplay, ctlDisplay: ctlRow ? getComputedStyle(ctlRow).display : null };
    });
    assert(rowCss.stageDisplay === 'block' && rowCss.ctlDisplay === 'flex', 'Item 6d scoped .row CSS: ' + JSON.stringify(rowCss));

    // Live DOM widget survives Spur GC button and stays clickable
    await page.evaluate(() => { document.getElementById('result').textContent = ''; });
    await page.click('#btn-gc');
    await page.waitForFunction(() => /"listeners":2/.test(document.getElementById('result').textContent) && !document.getElementById('btn-gc').disabled, null, { timeout: 30000 });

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

    // Finding 12: rapid double Reopen must leave exactly 1 running VM (zero orphan VMs)
    await page.evaluate(() => {
      window.__specVms = [];
      const origStart = PharoEmbed.start;
      window.__origStart = origStart;
      PharoEmbed.start = async o => { const h = await origStart(o); window.__specVms.push(h); return h; };
    });
    await page.click('#btn-reopen');
    await page.click('#btn-reopen');
    await page.waitForFunction(() => {
      const s = document.getElementById('status');
      const btn = document.getElementById('pharo-inc');
      return s && s.dataset.state === 'ready' && btn && PharoEmbedDemo.vm && PharoEmbedDemo.vm.isRunning;
    }, null, { timeout: 120000 });
    await page.waitForTimeout(300);
    const reopenState = await page.evaluate(() => {
      PharoEmbed.start = window.__origStart;
      return {
        runningCount: window.__specVms.filter(v => v.isRunning).length,
        currentRunning: !!(PharoEmbedDemo.vm && PharoEmbedDemo.vm.isRunning),
        canvasCount: document.querySelectorAll('#world-stage canvas').length,
      };
    });
    assert(reopenState.runningCount === 1 && reopenState.currentRunning &&
      reopenState.canvasCount === (t.manifest.world ? 1 : 0), 'double Reopen orphan check: ' + JSON.stringify(reopenState));
    await page.click('#pharo-inc');
    await page.waitForFunction(() => /Clicks from Pharo: 1/.test(document.getElementById('pharo-count').textContent), null, { timeout: 10000 });
    await page.evaluate(() => PharoEmbedDemo.dispose());
  });

  await check('bridge core: values, DOM creation/removal, new, calls, DNU, exceptions, handle release & GC finalization', async () => {
    await page.goto(base + 'embed.html?manual=1');
    const r = await page.evaluate(async () => {
      const vm = await PharoEmbed.start({ manifestUrl: 'manifest.json', sliceMs: 6, bridge: true });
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
      const diagLines = [];
      const vm = await PharoEmbed.start({
        manifestUrl: 'manifest.json',
        sliceMs: 6,
        bridge: true,
        onDiag(t) { diagLines.push(t); },
      });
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

        // Finding 7: page listener calling vm.interrupt() synchronously during a bridge click must not throw
        let intPageErr = null;
        const syncBtn = document.createElement('button');
        syncBtn.id = 'sync-int-btn';
        document.body.appendChild(syncBtn);
        syncBtn.addEventListener('click', () => { try { vm.interrupt(); } catch (e) { intPageErr = e.message; } });
        const syncClickOk = await vm.call('eval', "(JSObject document getElementById: 'sync-int-btn') call: 'click'. 'ok'");
        syncBtn.remove();

        const res = await vm.call('eval', `
          (Smalltalk at: #SpecL1) remove.
          (Smalltalk at: #SpecL2) remove.
          { (Smalltalk at: #SpecEvLog) asArray. (Smalltalk at: #SpecEvErrs) asArray. WebJS listenerCount }
        `);
        parent.remove();
        return { notPrevented1, bubbled, res, diagLines, intPageErr, syncClickOk };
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
    assert(r.diagLines.some(l => l.includes('st-callback-fail')), 'callback stderr visible via default onDiag: ' + JSON.stringify(r.diagLines));
    assert(r.intPageErr === null && r.syncClickOk === 'ok', 'sync interrupt() inside bridge call: ' + JSON.stringify(r));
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
    try {
      const init = await page.evaluate(async () => {
        const host = document.createElement('div');
        host.id = 'display-test-host';
        host.style.cssText = 'position:fixed;top:8px;left:8px;z-index:9999;background:#fff;padding:8px;display:flex;gap:12px;align-items:flex-start';

        const canvas = document.createElement('canvas');
        canvas.id = 'direct-canvas';
        canvas.width = 200;
        canvas.height = 120;
        canvas.style.width = '200px';
        canvas.style.height = '120px';
        canvas.tabIndex = 0;
        host.appendChild(canvas);

        const hostInput = document.createElement('input');
        hostInput.id = 'host-input';
        hostInput.type = 'text';
        host.appendChild(hostInput);

        document.body.appendChild(host);

        const vm = await PharoEmbed.start({
          manifestUrl: 'manifest.json',
          mode: 'headless',
          canvas,
          width: 200,
          height: 120,
          sliceMs: 6,
        });
        window.__specDisplay = { vm, host, canvas, hostInput };
        await vm.whenOpen(120000);

        await vm.call('eval', `
          | cls |
          cls := (Object << #CanvasProbe package: 'CanvasProbe') install.
          cls class compile: 'blit: bits w: w h: h d: d l: l t: t r: r b: b <primitive: #primitiveWebBlit module: #WebDisplayPlugin> ^ nil'.
          cls class compile: 'present <primitive: #primitiveWebPresent module: #WebDisplayPlugin> ^ nil'.
          cls class compile: 'nextEvent: buf <primitive: #primitiveWebNextEvent module: #WebDisplayPlugin> ^ false'.
          cls class compile: 'setClipboard: bytes <primitive: #primitiveWebSetClipboardText module: #WebDisplayPlugin> ^ nil'.
          cls class compile: 'clipboard <primitive: #primitiveWebClipboardText module: #WebDisplayPlugin> ^ nil'.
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
        const sink = canvas.nextSibling;
        const sinkInfo = sink && sink.tagName === 'TEXTAREA' ? {
          nextToCanvas: true,
          canvasTabIndex: canvas.tabIndex,
          height: getComputedStyle(sink).height,
          minHeight: getComputedStyle(sink).minHeight,
          pointerEvents: getComputedStyle(sink).pointerEvents,
        } : null;
        return { px, frames: vm.stats.frames, sinkInfo };
      });
      // 0xFF1188CC -> R=0x11(17), G=0x88(136), B=0xCC(204), A=255
      assert(JSON.stringify(init.px) === '[17,136,204,255]', 'canvas pixel: ' + JSON.stringify(init.px));
      assert(init.frames >= 1, 'frame counted: ' + init.frames);
      assert(init.sinkInfo && init.sinkInfo.nextToCanvas && init.sinkInfo.canvasTabIndex === -1 &&
        init.sinkInfo.height === '1px' && init.sinkInfo.minHeight === '0px' && init.sinkInfo.pointerEvents === 'none',
        'sink placement, tabIndex, and CSS isolation: ' + JSON.stringify(init.sinkInfo));

      const drainEvents = () => page.evaluate(() => window.__specDisplay.vm.call('eval', `
        | buf out |
        buf := IntegerArray new: 8.
        out := OrderedCollection new.
        [ CanvasProbe nextEvent: buf ] whileTrue: [ out add: buf asArray ].
        out asArray
      `));

      // 1. Real pointer click on canvas focuses the hidden keyboard sink and delivers FOCUS(1), PRESS(1), RELEASE(1)
      const box = await page.locator('#direct-canvas').boundingBox();
      assert(box && box.width >= 200 && box.height >= 120, 'canvas visible: ' + JSON.stringify(box));
      await page.mouse.click(box.x + 35, box.y + 45);
      const afterClick = await page.evaluate(() => ({
        tag: document.activeElement && document.activeElement.tagName,
        id: document.activeElement && document.activeElement.id,
      }));
      assert(afterClick.tag === 'TEXTAREA' && afterClick.id !== 'host-input', 'canvas click focused keyboard sink: ' + JSON.stringify(afterClick));

      const clickEvents = await drainEvents();
      // Types: PRESS=2, RELEASE=3, FOCUS=9
      assert(clickEvents.some(e => e[0] === 9 && e[4] === 1), 'FOCUS(1) delivered on click: ' + JSON.stringify(clickEvents));
      assert(clickEvents.some(e => e[0] === 2 && e[4] === 1 && Math.abs(e[2] - 35) <= 2 && Math.abs(e[3] - 45) <= 2),
        'PRESS(1) at (35,45) reached WebDisplayPlugin: ' + JSON.stringify(clickEvents));
      assert(clickEvents.some(e => e[0] === 3 && e[4] === 1), 'RELEASE(1) reached WebDisplayPlugin: ' + JSON.stringify(clickEvents));

      // 2. Typing while canvas sink is focused delivers KEY_DOWN, TEXT (once, no duplicate from input), KEY_UP
      await page.keyboard.press('KeyA');
      await page.keyboard.press('ArrowLeft');
      await page.keyboard.press('Enter');
      const keyEvents = await drainEvents();
      // Types: KEY_DOWN=5, KEY_UP=6, TEXT=7; 'a' sym=97 scan=4; ArrowLeft sym=0x40000050 scan=80; Enter sym=13 scan=40
      const aDown = keyEvents.filter(e => e[0] === 5 && e[4] === 97 && e[6] === 4);
      const aText = keyEvents.filter(e => e[0] === 7 && e[6] === 97);
      const aUp = keyEvents.filter(e => e[0] === 6 && e[4] === 97 && e[6] === 4);
      const leftDown = keyEvents.filter(e => e[0] === 5 && e[4] === (0x40000000 | 80) && e[6] === 80);
      const leftUp = keyEvents.filter(e => e[0] === 6 && e[4] === (0x40000000 | 80) && e[6] === 80);
      const enterDown = keyEvents.filter(e => e[0] === 5 && e[4] === 13 && e[6] === 40);
      const enterText = keyEvents.filter(e => e[0] === 7 && e[6] === 13);
      const enterUp = keyEvents.filter(e => e[0] === 6 && e[4] === 13 && e[6] === 40);
      assert(aDown.length === 1 && aText.length === 1 && aUp.length === 1, 'KeyA events: ' + JSON.stringify(keyEvents));
      assert(leftDown.length === 1 && leftUp.length === 1, 'ArrowLeft events: ' + JSON.stringify(keyEvents));
      assert(enterDown.length === 1 && enterText.length === 0 && enterUp.length === 1, 'Enter events: ' + JSON.stringify(keyEvents));

      // 3. Hold a key, move focus to #host-input: blur releases held key + FOCUS(0); typing stays scoped to #host-input
      await page.keyboard.down('KeyB');
      const bDownEvents = await drainEvents();
      assert(bDownEvents.some(e => e[0] === 5 && e[4] === 98 && e[6] === 5), 'KeyB down reached VM: ' + JSON.stringify(bDownEvents));

      await page.click('#host-input');
      const activeIsHost = await page.evaluate(() => document.activeElement && document.activeElement.id === 'host-input');
      assert(activeIsHost === true, '#host-input received focus');

      const blurEvents = await drainEvents();
      assert(blurEvents.some(e => e[0] === 6 && e[4] === 98 && e[6] === 5), 'blur released held KeyB: ' + JSON.stringify(blurEvents));
      assert(blurEvents.some(e => e[0] === 9 && e[4] === 0), 'blur sent FOCUS(0): ' + JSON.stringify(blurEvents));

      await page.keyboard.up('KeyB');
      await page.keyboard.type('host-text');
      await page.keyboard.press('ArrowLeft');
      await page.keyboard.press('Enter');
      const hostValue = await page.inputValue('#host-input');
      assert(hostValue === 'host-text', '#host-input received typed text: ' + JSON.stringify(hostValue));

      const leakedEvents = await drainEvents();
      const leakedKeys = leakedEvents.filter(e => e[0] === 5 || e[0] === 6 || e[0] === 7);
      assert(leakedKeys.length === 0, 'typing in #host-input must not leak key events to WebDisplayPlugin: ' + JSON.stringify(leakedEvents));

      // 4. Clicking back on the canvas regains focus and delivers modified keys (Shift+KeyA -> sym=97, mods=1, text=65 'A')
      await page.mouse.click(box.x + 20, box.y + 20);
      await drainEvents();
      await page.keyboard.press('Shift+KeyA');
      const refocusEvents = await drainEvents();
      const shiftADown = refocusEvents.filter(e => e[0] === 5 && e[4] === 97 && (e[5] & 1) === 1 && e[6] === 4);
      const shiftAText = refocusEvents.filter(e => e[0] === 7 && e[6] === 65);
      assert(shiftADown.length === 1 && shiftAText.length === 1, 'Shift+KeyA after refocus: ' + JSON.stringify(refocusEvents));

      // 5. IME composition, wheel notches, staleClipboard reset on host copy, and dispose() attribute restoration
      const extra = await page.evaluate(async () => {
        const { vm, canvas, hostInput } = window.__specDisplay;
        const sink = canvas.nextSibling;
        // IME composition: compositionend + input must emit one TEXT record for 'é' (233)
        sink.focus();
        sink.dispatchEvent(new CompositionEvent('compositionstart', { data: '' }));
        sink.value = 'é';
        sink.dispatchEvent(new CompositionEvent('compositionend', { data: 'é' }));
        sink.dispatchEvent(new InputEvent('input', { data: 'é', isComposing: false }));
        // Wheel: -80px -> +2 notches
        const r = canvas.getBoundingClientRect();
        canvas.dispatchEvent(new WheelEvent('wheel', {
          clientX: r.left + 15, clientY: r.top + 15, deltaY: -80, deltaMode: 0, bubbles: true, cancelable: true,
        }));
        await new Promise(res => setTimeout(res, 40));
        const evs = await vm.call('eval', `
          | buf out |
          buf := IntegerArray new: 8.
          out := OrderedCollection new.
          [ CanvasProbe nextEvent: buf ] whileTrue: [ out add: buf asArray ].
          out asArray
        `);
        // Denied clipboard write sets staleClipboard=true; host-page copy clears it so subsequent paste reaches Pharo
        const origClip = Object.getOwnPropertyDescriptor(navigator, 'clipboard');
        Object.defineProperty(navigator, 'clipboard', {
          configurable: true,
          value: { writeText: () => Promise.reject(new Error('denied')) },
        });
        let clipAfterPaste = null;
        try {
          await vm.call('eval', `CanvasProbe setClipboard: 'from-pharo' utf8Encoded. true`);
          await new Promise(res => setTimeout(res, 30));
          hostInput.dispatchEvent(new Event('copy', { bubbles: true }));
          const dt = new DataTransfer();
          dt.setData('text/plain', 'copied-from-host');
          const pasteEv = new ClipboardEvent('paste', { bubbles: true, cancelable: true });
          Object.defineProperty(pasteEv, 'clipboardData', { value: dt });
          sink.dispatchEvent(pasteEv);
          await new Promise(res => setTimeout(res, 30));
          clipAfterPaste = await vm.call('eval', `CanvasProbe clipboard utf8Decoded`);
        } finally {
          if (origClip) Object.defineProperty(navigator, 'clipboard', origClip);
          else delete navigator.clipboard;
        }
        // Finding 16a: wheel after stop() (before dispose()) must NOT call preventDefault()
        vm.stop();
        const stoppedWheel = new WheelEvent('wheel', {
          clientX: r.left + 15, clientY: r.top + 15, deltaY: 40, deltaMode: 0, bubbles: true, cancelable: true,
        });
        canvas.dispatchEvent(stoppedWheel);
        const wheelPreventedAfterStop = stoppedWheel.defaultPrevented;

        // dispose() must restore caller's tabindex="0"
        vm.dispose();
        const restoredTabIndex = canvas.getAttribute('tabindex');

        // Finding 13: failed PharoEmbed.start cleans up created canvas, sink, and listeners
        const failBox = document.createElement('div');
        document.body.appendChild(failBox);
        let failErr = null;
        try {
          await PharoEmbed.start({
            manifestUrl: 'manifest.json',
            container: failBox,
            mode: 'headless',
            createPharoVM: () => Promise.reject(new Error('boom-start')),
          });
        } catch (e) { failErr = e.message; }
        const failClean = failBox.children.length === 0;
        failBox.remove();

        return { evs, clipAfterPaste, wheelPreventedAfterStop, restoredTabIndex, failErr, failClean };
      });
      const imeText = extra.evs.filter(e => e[0] === 7 && e[6] === 233);
      const wheelEvs = extra.evs.filter(e => e[0] === 4 && e[7] === 2);
      assert(imeText.length === 1, 'IME single TEXT record: ' + JSON.stringify(extra.evs));
      assert(wheelEvs.length === 1, 'Wheel +2 notches: ' + JSON.stringify(extra.evs));
      assert(extra.clipAfterPaste === 'copied-from-host', 'host copy cleared staleClipboard: ' + JSON.stringify(extra.clipAfterPaste));
      assert(extra.wheelPreventedAfterStop === false, 'wheel after stop() must not preventDefault');
      assert(extra.restoredTabIndex === '0', 'dispose restored canvas tabindex: ' + JSON.stringify(extra.restoredTabIndex));
      assert(extra.failErr === 'boom-start' && extra.failClean === true, 'failed start cleaned up DOM: ' + JSON.stringify(extra));
    } finally {
      await page.evaluate(() => {
        const d = window.__specDisplay;
        if (!d) return;
        delete window.__specDisplay;
        try { d.vm.dispose(); } catch (e) {}
        try { d.host.remove(); } catch (e) {}
      });
    }
  });

  await check('main-thread display HiDPI (deviceScaleFactor=2): bare intrinsic canvas avoids ResizeObserver growth loop', async () => {
    const hiCtx = await t.browser.newContext({ deviceScaleFactor: 2 });
    const hiPage = await hiCtx.newPage();
    t.watch(hiPage);
    try {
      await hiPage.goto(base + 'embed.html?manual=1');
      const r = await hiPage.evaluate(async () => {
        const canvas = document.createElement('canvas');
        canvas.id = 'hidpi-bare-canvas';
        canvas.width = 200;
        canvas.height = 120;
        // Intentionally omit CSS width/height so the canvas starts with intrinsic sizing
        document.body.appendChild(canvas);
        const vm = await PharoEmbed.start({
          manifestUrl: 'manifest.json',
          mode: 'headless',
          canvas,
          sliceMs: 6,
        });
        try {
          await vm.whenOpen(120000);
          await new Promise(res => setTimeout(res, 200));
          const beforeBlit = await vm.call('eval', `
            | cls |
            cls := (Object << #HiDPIProbe package: 'HiDPIProbe') install.
            cls class compile: 'canvasExtent <primitive: #primitiveWebCanvasExtent module: #WebDisplayPlugin> ^ nil'.
            cls class compile: 'pixelExtent <primitive: #primitiveWebCanvasPixelExtent module: #WebDisplayPlugin> ^ nil'.
            cls class compile: 'blit: bits w: w h: h d: d l: l t: t r: r b: b <primitive: #primitiveWebBlit module: #WebDisplayPlugin> ^ nil'.
            cls class compile: 'present <primitive: #primitiveWebPresent module: #WebDisplayPlugin> ^ nil'.
            { cls canvasExtent x. cls canvasExtent y. cls pixelExtent x. cls pixelExtent y }
          `);
          await vm.call('eval', `
            | pw ph bits |
            pw := HiDPIProbe pixelExtent x.
            ph := HiDPIProbe pixelExtent y.
            bits := Bitmap new: pw * ph withAll: 16rFF224466.
            HiDPIProbe blit: bits w: pw h: ph d: 32 l: 0 t: 0 r: pw b: ph.
            HiDPIProbe present.
            true
          `);
          await new Promise(res => setTimeout(res, 250));
          const afterBlit = await vm.call('eval', `{ HiDPIProbe canvasExtent x. HiDPIProbe canvasExtent y. HiDPIProbe pixelExtent x. HiDPIProbe pixelExtent y }`);
          const layout = { cw: canvas.clientWidth, ch: canvas.clientHeight, w: canvas.width, h: canvas.height };
          vm.dispose();
          const restoredStyle = { w: canvas.style.width, h: canvas.style.height };
          return { dpr: window.devicePixelRatio, beforeBlit, afterBlit, layout, restoredStyle };
        } finally {
          vm.dispose();
          canvas.remove();
        }
      });
      assert(r.dpr === 2, 'DPR=2: ' + r.dpr);
      assert(JSON.stringify(r.beforeBlit) === '[200,120,400,240]', 'extent before blit: ' + JSON.stringify(r.beforeBlit));
      assert(JSON.stringify(r.afterBlit) === '[200,120,400,240]', 'extent after blit (no growth loop): ' + JSON.stringify(r.afterBlit));
      assert(r.layout.cw === 200 && r.layout.ch === 120 && r.layout.w === 400 && r.layout.h === 240,
        'CSS vs backing-store layout: ' + JSON.stringify(r.layout));
      assert(r.restoredStyle.w === '' && r.restoredStyle.h === '', 'dispose restored inline styles: ' + JSON.stringify(r.restoredStyle));
    } finally {
      await hiCtx.close();
    }
  });

  await check('trust boundary: bridge: false and #vm-origin calls on main thread, plus Console & Notebook workers cannot reach WebJSPlugin', async () => {
    // 1. Main-thread default (bridge omitted -> false) + #vm-origin refusal + manifest.st omits web-js.st
    assert(!(t.manifest.st || []).includes('st/web-js.st'), 'manifest.st omits st/web-js.st');
    assert((t.manifest.embedSt || []).includes('st/web-js.st'), 'manifest.embedSt includes st/web-js.st');
    await page.goto(base + 'embed.html?manual=1');
    const mt = await page.evaluate(async () => {
      const webJsSource = await (await fetch('st/web-js.st')).text();
      // Omitting bridge option must default to disabled (Finding 4)
      const vmOff = await PharoEmbed.start({
        manifestUrl: 'manifest.json',
        sliceMs: 6,
        files: [{ path: '/pharo/st/web-js.st', data: webJsSource }],
      });
      await vmOff.whenOpen(120000);
      await vmOff.call('eval', "(CodeImporter fileNamed: '/pharo/st/web-js.st') logSource: false; parseChunks; evaluate. true");
      const offRes = await vmOff.call('eval', `{ WebJS isAvailable. [ JSObject document ] on: WebJSUnavailableError do: [ :e | e class name asString ] }`);
      const bridgeNull = vmOff.bridge === null;
      vmOff.dispose();

      const vmOn = await PharoEmbed.start({ manifestUrl: 'manifest.json', sliceMs: 6, bridge: true });
      await vmOn.whenOpen(120000);
      await vmOn.call('eval', `
        WebChannel at: 'dom-peek' mode: #fork origins: #(#page #vm) put: [ :a | JSObject document title ].
        WebChannel at: 'dom-close' mode: #fork origins: #(#page #vm) put: [ :a | WebJS close ].
        true
      `);
      const pageOk = await vmOn.call('dom-peek', null, { origin: 'page' });
      const vmBlocked = await vmOn.call('dom-peek', null, { origin: 'vm' }).then(() => 'ok', e => e.name);
      const vmCloseBlocked = await vmOn.call('dom-close', null, { origin: 'vm' }).then(() => 'ok', e => e.name);
      const vmEvalBlocked = await vmOn.call('eval', 'JSObject document title', { origin: 'vm' }).then(() => 'ok', e => e.name);
      vmOn.dispose();
      return { bridgeNull, offRes, pageOk, vmBlocked, vmCloseBlocked, vmEvalBlocked };
    });
    assert(mt.bridgeNull && JSON.stringify(mt.offRes) === '[false,"WebJSUnavailableError"]', JSON.stringify(mt));
    assert(typeof mt.pageOk === 'string' && mt.pageOk.length > 0, 'page origin ok');
    assert(mt.vmBlocked === 'WebJSSecurityError' && mt.vmCloseBlocked === 'WebJSSecurityError' && mt.vmEvalBlocked === 'NoHandler', JSON.stringify(mt));

    // 2. Console worker & Notebook worker (index.html) cannot reach WebJSPlugin and do not fetch web-js.js or st/web-js.st
    const reqBefore = t.requests.length;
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

    // A1: when world images pre-compile web-js.st, verify WebJS/JSObject exist in Notebook & world.html workers
    // while still refusing invoke with WebJSUnavailableError / PrimErrUnsupported and zero extra processes
    if (t.manifest.world) {
      const preCompiledProbe = `
        | docErr rawErr |
        docErr := [ JSObject document. 'ok' ] on: WebJSUnavailableError do: [ :e | e class name asString ].
        rawErr := [ WebJS primitiveInvoke: #[18 1 0 0 0 0 0 0 0] meta: (Array new: 2). 'ok' ]
          on: WebJSUnavailableError do: [ :e | e class name asString ].
        { Smalltalk hasClassNamed: #WebJS. WebJS isAvailable. docErr. rawErr.
          (WebJS classPool at: #Dispatcher) isNil. (WebJS classPool at: #FinalizerRegistrar) isNil }
      `;
      const nbPre = await page.evaluate(code => PharoNotebook.call('eval', code, { timeoutMs: 30000 }), preCompiledProbe);
      assert(JSON.stringify(nbPre) === '[true,false,"WebJSUnavailableError","WebJSUnavailableError",true,true]',
        'A1 Notebook worker pre-compiled trust boundary: ' + JSON.stringify(nbPre));

      await page.goto(base + 'world.html?fresh=' + encodeURIComponent(t.manifest.worldImageId || t.manifest.imageId || 'p12'));
      await page.waitForFunction(() => window.PharoWorld && window.PharoWorld.channel && window.PharoWorld.channel.isOpen, null, { timeout: 120000 });
      const worldPre = await page.evaluate(code => PharoWorld.call('eval', code, { timeoutMs: 30000 }), preCompiledProbe);
      assert(JSON.stringify(worldPre) === '[true,false,"WebJSUnavailableError","WebJSUnavailableError",true,true]',
        'A1 World worker pre-compiled trust boundary: ' + JSON.stringify(worldPre));
    }

    const workerWebJsReqs = t.requests.slice(reqBefore).filter(u => u.includes('web-js.js') || u.includes('web-js.st'));
    assert(workerWebJsReqs.length === 0, 'worker page must not fetch web-js.js or web-js.st: ' + JSON.stringify(workerWebJsReqs));
  });

  await check('Round 6: A3 experimental embed.html links on index.html (Console/Notebook) & world.html, and A2 browser unary DNU', async () => {
    // A3: Console & Notebook header link opens embed.html with CSP intact
    await page.goto(base + 'index.html?fresh=' + encodeURIComponent(t.manifest.imageId || 'p12'));
    await page.waitForFunction(() => window.PharoConsole && window.PharoConsole.channel && window.PharoConsole.channel.isOpen, null, { timeout: 120000 });
    const idxLink = await page.evaluate(() => {
      const a = document.getElementById('embed');
      const csp = document.querySelector('meta[http-equiv="Content-Security-Policy"]');
      return {
        exists: !!a,
        href: a && a.getAttribute('href'),
        text: a && a.textContent.trim(),
        csp: csp && csp.getAttribute('content'),
      };
    });
    assert(idxLink.exists && idxLink.href === 'embed.html', 'index.html #embed link: ' + JSON.stringify(idxLink));
    assert(/experimental/i.test(idxLink.text), 'index.html #embed marked experimental: ' + idxLink.text);
    assert(idxLink.csp && !/'unsafe-eval'/.test(idxLink.csp) && idxLink.csp.includes("'wasm-unsafe-eval'"), 'index.html CSP intact: ' + idxLink.csp);
    // Still visible when switching to Notebook tab
    await page.click('#tab-notebook');
    await page.waitForFunction(() => window.PharoNotebook && window.PharoNotebook.channel && window.PharoNotebook.channel.isOpen, null, { timeout: 180000 });
    assert(await page.isVisible('#embed'), '#embed link visible on Notebook tab');
    await Promise.all([page.waitForURL(/embed\.html$/), page.click('#embed')]);
    await page.waitForSelector('#status[data-state="ready"]', { timeout: 120000 });
    assert(await page.isVisible('#st-code'), 'clicking #embed on index.html opened embed.html');
    await page.evaluate(() => window.PharoEmbedDemo && window.PharoEmbedDemo.dispose());

    if (t.manifest.world) {
      await page.goto(base + 'world.html?fresh=' + encodeURIComponent(t.manifest.worldImageId || t.manifest.imageId || 'p12'));
      await page.waitForFunction(() => window.PharoWorld && window.PharoWorld.channel && window.PharoWorld.channel.isOpen, null, { timeout: 120000 });
      const wLink = await page.evaluate(() => {
        const a = document.getElementById('embed');
        const csp = document.querySelector('meta[http-equiv="Content-Security-Policy"]');
        return {
          exists: !!a,
          href: a && a.getAttribute('href'),
          text: a && a.textContent.trim(),
          csp: csp && csp.getAttribute('content'),
        };
      });
      assert(wLink.exists && wLink.href === 'embed.html', 'world.html #embed link: ' + JSON.stringify(wLink));
      assert(/experimental/i.test(wLink.text), 'world.html #embed marked experimental: ' + wLink.text);
      if (wLink.csp) assert(!/'unsafe-eval'/.test(wLink.csp) && wLink.csp.includes("'wasm-unsafe-eval'"), 'world.html CSP intact: ' + wLink.csp);
      assert(await page.isVisible('#embed'), '#embed link visible on world.html');
      await Promise.all([page.waitForURL(/embed\.html$/), page.click('#embed')]);
      await page.waitForSelector('#status[data-state="ready"]', { timeout: 120000 });
      assert(await page.isVisible('#st-code'), 'clicking #embed on world.html opened embed.html');
      await page.evaluate(() => window.PharoEmbedDemo && window.PharoEmbedDemo.dispose());
    }

    // A2: browser unary DNU (DOM remove/click/focus/hasChildNodes + built-in Date/Array + at: for constructor)
    await page.goto(base + 'embed.html?manual=1');
    const a2 = await page.evaluate(async () => {
      const vm = await PharoEmbed.start({ manifestUrl: 'manifest.json', sliceMs: 6, bridge: true });
      await vm.whenOpen(120000);
      try {
        const res = await vm.call('eval', `
          | doc inp dt u arr popped hasKids pr |
          doc := JSObject document.
          inp := doc createElement: 'input'.
          inp id: 'a2-inp'.
          inp at: 'className' put: 'a2-cls'.
          doc body appendChild: inp.
          Smalltalk at: #A2Clicks put: 0.
          inp on: 'click' do: [ :e | Smalltalk at: #A2Clicks put: (Smalltalk at: #A2Clicks) + 1 ].
          inp focus.
          inp click.
          hasKids := inp hasChildNodes.
          dt := (JSObject global at: 'Date') newWithArguments: #(1700000000000).
          u := (JSObject global at: 'URL') newWithArguments: #('https://pharo.org/wasm').
          arr := (JSObject global at: 'Array') newWithArguments: #(10 20 30).
          popped := arr pop.
          pr := ((JSObject global at: 'Promise') resolve: 99) then.
          { doc title. hasKids. dt getTime. u hostname. popped. (pr isInstanceOf: (JSObject global at: 'Promise')). inp at: 'className' }
        `);
        const wasFocused = document.activeElement === document.getElementById('a2-inp');
        await new Promise(r => setTimeout(r, 150));
        const clicks = await vm.call('eval', 'Smalltalk at: #A2Clicks');
        await vm.call('eval', "(JSObject document getElementById: 'a2-inp') remove. true");
        const removed = document.getElementById('a2-inp') === null;
        return { res, wasFocused, clicks, removed };
      } finally {
        vm.dispose();
        const leftover = document.getElementById('a2-inp');
        if (leftover) leftover.remove();
      }
    });
    assert(a2.res[1] === false && a2.res[2] === 1700000000000 && a2.res[3] === 'pharo.org' && a2.res[4] === 30 && a2.res[5] === true && a2.res[6] === 'a2-cls',
      'A2 browser unary DNU: ' + JSON.stringify(a2));
    assert(a2.wasFocused && a2.clicks === 1 && a2.removed, 'A2 DOM focus/click/remove: ' + JSON.stringify(a2));
  });

  await check('listener lifetime (browser): detached-but-reachable offscreen and tab-panel listeners survive handle release + GC', async () => {
    await page.goto(base + 'embed.html?manual=1');
    const r = await page.evaluate(async () => {
      const vm = await PharoEmbed.start({ manifestUrl: 'manifest.json', sliceMs: 6, bridge: true });
      await vm.whenOpen(120000);
      try {
        await vm.call('eval', `| doc box btn |
          Smalltalk at: #SpecOffHits put: 0.
          doc := JSObject document.
          box := doc createElement: 'div'. box id: 'spec-offscreen'.
          btn := doc createElement: 'button'. btn id: 'spec-offbtn'.
          box appendChild: btn.
          btn on: 'click' do: [ :e | Smalltalk at: #SpecOffHits put: (Smalltalk at: #SpecOffHits) + 1 ].
          JSObject window at: '__specOffBox' put: box.
          btn release. box release. doc release.
          3 timesRepeat: [ Smalltalk garbageCollect. (Delay forMilliseconds: 30) wait ]. true`);
        document.body.appendChild(window.__specOffBox);
        document.getElementById('spec-offbtn').click();
        await new Promise(res => setTimeout(res, 200));
        const hitsA = await vm.call('eval', 'Smalltalk at: #SpecOffHits');

        await vm.call('eval', `| doc panel btn |
          Smalltalk at: #SpecPanelHits put: 0.
          doc := JSObject document.
          panel := doc createElement: 'div'. panel id: 'spec-panel'. doc body appendChild: panel.
          btn := doc createElement: 'button'. btn id: 'spec-pbtn'. panel appendChild: btn.
          btn on: 'click' do: [ :e | Smalltalk at: #SpecPanelHits put: (Smalltalk at: #SpecPanelHits) + 1 ].
          Smalltalk at: #SpecOldBtn put: btn. true`);
        const panel = document.getElementById('spec-panel');
        panel.remove();
        await vm.call('eval', `Smalltalk globals removeKey: #SpecOldBtn. 3 timesRepeat: [ Smalltalk garbageCollect. (Delay forMilliseconds: 30) wait ]. true`);
        document.body.appendChild(panel);
        panel.querySelector('#spec-pbtn').click();
        await new Promise(res => setTimeout(res, 200));
        const hitsB = await vm.call('eval', 'Smalltalk at: #SpecPanelHits');
        return { hitsA, hitsB };
      } finally {
        vm.dispose();
        delete window.__specOffBox;
        for (const id of ['spec-offscreen', 'spec-panel']) {
          const el = document.getElementById(id);
          if (el) el.remove();
        }
      }
    });
    assert(r.hitsA === 1 && r.hitsB === 1, 'detached-but-reachable listeners survived release/GC: ' + JSON.stringify(r));
  });

  await check('Round 3 (browser): snapshotted currentTarget/eventPhase, 2nd target arg, 1000-row table GC to baseline & build-keyed PharoWebJS', async () => {
    await page.goto(base + 'embed.html?manual=1');
    const cdp = t.name === 'chromium' ? await t.context.newCDPSession(page) : null;
    const jsGC = async () => {
      if (!cdp) return;
      for (let i = 0; i < 3; i++) {
        await cdp.send('HeapProfiler.collectGarbage');
        await page.waitForTimeout(80);
      }
    };
    const setup = await page.evaluate(async buildId => {
      // Item 8: plant a foreign global PharoWebJS (wrong build) to verify PharoEmbed loads this build's own web-js.js
      let foreignUsed = false;
      window.PharoWebJS = {
        buildId: 'foreign-build-0000',
        attach() { foreignUsed = true; throw new Error('foreign PharoWebJS must not be used'); },
      };
      const vm = await PharoEmbed.start({ manifestUrl: 'manifest.json', sliceMs: 6, bridge: true });
      window.__r3vm = vm;
      await vm.whenOpen(120000);
      // Item 2: check both 2nd target arg and e at: 'currentTarget' / 'eventPhase' on child click
      await vm.call('eval', `| doc tr td |
        doc := JSObject document.
        tr := doc createElement: 'div'. tr id: 'r3-row'.
        td := doc createElement: 'span'. td id: 'r3-cell'. td textContent: 'x'.
        tr appendChild: td. doc body appendChild: tr.
        Smalltalk at: #R3Seen put: nil.
        tr on: 'click' do: [ :e :el |
          Smalltalk at: #R3Seen put: {
            (el at: 'id').
            ((e at: 'currentTarget') at: 'id').
            ((e at: 'target') at: 'id').
            (e at: 'eventPhase').
            (e at: 'type').
            (el = (e at: 'currentTarget')) } ].
        true`);
      document.getElementById('r3-cell').click();
      await new Promise(res => setTimeout(res, 250));
      const seen = await vm.call('eval', 'Smalltalk at: #R3Seen');
      await vm.call('eval', `WebJS removeListenersIn: (JSObject document getElementById: 'r3-row'). (JSObject document getElementById: 'r3-row') call: 'remove'. Smalltalk globals removeKey: #R3Seen ifAbsent: [ nil ]. true`);
      return { foreignUsed, seen, ownBuildKeyed: !!(window.__PharoWebJSByBuild && window.__PharoWebJSByBuild[buildId]) };
    }, t.manifest.build);
    assert(setup.foreignUsed === false && setup.ownBuildKeyed === true, 'Item 8 build-keyed PharoWebJS: ' + JSON.stringify(setup));
    assert(JSON.stringify(setup.seen) === '["r3-row","r3-row","r3-cell",3,"click",true]', 'Item 2 snapshotted currentTarget & target arg: ' + JSON.stringify(setup.seen));

    try {
      const snap = async () => {
        await page.evaluate(() => window.__r3vm.call('eval', `3 timesRepeat: [ Smalltalk garbageCollect. (Delay forMilliseconds: 60) wait ]. true`));
        await jsGC();
        return page.evaluate(async () => {
          await new Promise(res => setTimeout(res, 200));
          return window.__r3vm.call('eval', `Smalltalk garbageCollect. (Delay forMilliseconds: 60) wait. { WebJS handleCount. WebJS listenerCount. (WebJS classPool at: #Listeners) size }`);
        });
      };
      const b0 = await snap();
      for (const variant of ['targetArg', 'currentTarget']) {
        const handler = variant === 'targetArg'
          ? `tr on: 'click' do: [ :e :row | (row at: 'classList') toggle: 'sel'. Smalltalk at: #R3Hits put: (Smalltalk at: #R3Hits) + 1 ]`
          : `tr on: 'click' do: [ :e | ((e at: 'currentTarget') at: 'classList') toggle: 'sel'. Smalltalk at: #R3Hits put: (Smalltalk at: #R3Hits) + 1 ]`;
        const built = await page.evaluate(h => window.__r3vm.call('eval', `| doc table body |
          doc := JSObject document.
          table := doc createElement: 'table'. table id: 'r3-tbl'.
          body := doc createElement: 'tbody'. table appendChild: body.
          doc body appendChild: table.
          Smalltalk at: #R3Hits put: 0.
          1 to: 1000 do: [ :i | | tr td |
            tr := doc createElement: 'tr'. tr setAttribute: 'data-row' with: i printString.
            td := doc createElement: 'td'. td textContent: 'row ' , i printString. tr appendChild: td.
            ${h}.
            body appendChild: tr ].
          (table call: 'querySelectorAll' with: 'tr') length`, { timeoutMs: 120000 }), handler);
        for (let i = 1; i <= 20; i++) await page.click(`#r3-tbl tr[data-row="${i * 45}"]`, { timeout: 15000 });
        await page.waitForTimeout(400);
        const hits = await page.evaluate(() => window.__r3vm.call('eval', 'Smalltalk at: #R3Hits'));
        const sel = await page.evaluate(() => document.querySelectorAll('#r3-tbl tr.sel').length);
        assert(built === 1000 && hits === 20 && sel === 20, `1000-row table (${variant}): built=${built} hits=${hits} sel=${sel}`);
        await page.evaluate(() => window.__r3vm.call('eval', `(JSObject document getElementById: 'r3-tbl') call: 'remove'. true`));
        const after = await snap();
        assert(after[0] <= b0[0] + 2, `1000-row table (${variant}) handles back to baseline: ${JSON.stringify(b0)} -> ${JSON.stringify(after)}`);
        if (cdp) {
          assert(after[1] === b0[1] && after[2] === b0[2], `1000-row table (${variant}) listeners back to baseline: ${JSON.stringify(b0)} -> ${JSON.stringify(after)}`);
        }
      }
    } finally {
      await page.evaluate(() => { if (window.__r3vm) { window.__r3vm.dispose(); delete window.__r3vm; } const el = document.getElementById('r3-tbl'); if (el) el.remove(); });
    }

    // Item 8: two distinct staged builds loaded concurrently via root-relative baseUrl use distinct build-keyed PharoWebJS instances
    const origBuild = t.manifest.build;
    const routePattern = /\/(build-a|build-b)\/(.*)$/;
    await page.route(routePattern, async route => {
      const reqUrl = new URL(route.request().url());
      const m = reqUrl.pathname.match(routePattern);
      const id = m[1] === 'build-a' ? 'r3-multi-A' : 'r3-multi-B';
      const rest = m[2];
      const fetched = await route.fetch({ url: base + rest + reqUrl.search });
      if (rest === 'manifest.json') {
        const json = await fetched.json();
        json.build = id;
        await route.fulfill({ response: fetched, body: JSON.stringify(json), contentType: 'application/json' });
      } else if (rest === 'web-js.js') {
        const text = (await fetched.text()).replaceAll(origBuild, id);
        await route.fulfill({ response: fetched, body: text, contentType: 'application/javascript' });
      } else {
        await route.fulfill({ response: fetched });
      }
    });
    try {
      const multi = await page.evaluate(async () => {
        const [vmA, vmB] = await Promise.all([
          PharoEmbed.start({ baseUrl: '/build-a/', manifestUrl: 'manifest.json', mode: 'headless', bridge: true, sliceMs: 6 }),
          PharoEmbed.start({ baseUrl: '/build-b/', manifestUrl: 'manifest.json', mode: 'headless', bridge: true, sliceMs: 6 }),
        ]);
        try {
          await Promise.all([vmA.whenOpen(120000), vmB.whenOpen(120000)]);
          const [tA, tB] = await Promise.all([
            vmA.call('eval', 'JSObject document title'),
            vmB.call('eval', 'JSObject document title'),
          ]);
          const byBuild = window.__PharoWebJSByBuild || {};
          return {
            aId: byBuild['r3-multi-A'] && byBuild['r3-multi-A'].buildId,
            bId: byBuild['r3-multi-B'] && byBuild['r3-multi-B'].buildId,
            distinct: byBuild['r3-multi-A'] !== byBuild['r3-multi-B'],
            okTitles: typeof tA === 'string' && tA.length > 0 && tA === tB,
          };
        } finally {
          vmA.dispose();
          vmB.dispose();
        }
      });
      assert(multi.aId === 'r3-multi-A' && multi.bId === 'r3-multi-B' && multi.distinct && multi.okTitles,
        'Item 8 concurrent two-build isolation (root-relative baseUrl): ' + JSON.stringify(multi));
    } finally {
      await page.unroute(routePattern);
    }

    // Round 4 Item 6a: build C with a failing (404) web-js.js must reject cleanly instead of using build A's global PharoWebJS
    // Use an isolated page so the intentional 404 network response does not pollute t.errors.
    const p404 = await t.context.newPage();
    const missingPattern = /\/(build-ok|build-404)\/(.*)$/;
    await p404.route(missingPattern, async route => {
      const reqUrl = new URL(route.request().url());
      const m = reqUrl.pathname.match(missingPattern);
      const id = m[1] === 'build-ok' ? 'r4-ok-A' : 'r4-missing-B';
      const rest = m[2];
      if (m[1] === 'build-404' && rest === 'web-js.js') {
        await route.fulfill({ status: 404, body: 'not found' });
        return;
      }
      const fetched = await route.fetch({ url: base + rest + reqUrl.search });
      if (rest === 'manifest.json') {
        const json = await fetched.json();
        json.build = id;
        await route.fulfill({ response: fetched, body: JSON.stringify(json), contentType: 'application/json' });
      } else if (rest === 'web-js.js') {
        const text = (await fetched.text()).replaceAll(origBuild, id);
        await route.fulfill({ response: fetched, body: text, contentType: 'application/javascript' });
      } else {
        await route.fulfill({ response: fetched });
      }
    });
    try {
      await p404.goto(base + 'embed.html?manual=1');
      const missRes = await p404.evaluate(async () => {
        const vmOk = await PharoEmbed.start({ baseUrl: '/build-ok/', manifestUrl: 'manifest.json', mode: 'headless', bridge: true, sliceMs: 6 });
        await vmOk.whenOpen(120000);
        try {
          try {
            const vmBad = await PharoEmbed.start({ baseUrl: '/build-404/', manifestUrl: 'manifest.json', mode: 'headless', bridge: true, sliceMs: 6 });
            vmBad.dispose();
            return { rejected: false };
          } catch (e) {
            return { rejected: true, msg: String(e && e.message || e) };
          }
        } finally {
          vmOk.dispose();
        }
      });
      assert(missRes.rejected && missRes.msg.includes('r4-missing-B'),
        'Item 6a missing web-js.js with manifest.build rejected instead of using another build: ' + JSON.stringify(missRes));
    } finally {
      await p404.unroute(missingPattern);
      await p404.close();
    }
  });

  if (t.manifest.world) {
    await check('main-thread Morphic world: renders frames on page canvas, opens bridge before whenOpen() resolves, resizes, and refuses #ui #vm origin', async () => {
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
          bridge: true,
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
      assert(r.uiVm === 'NoHandler', '#ui vm origin refused with NoHandler: ' + r.uiVm);
      assert(r.hostKeptFocus === true, 'host input kept focus');
      assert(r.resizedExtent === '(700@440)', 'Morphic World resized: ' + r.resizedExtent);
    });
  }

  const battEntry = Array.isArray(t.manifest.images) && t.manifest.images.find(im => im.id === 'batteries' && im.world);
  if (battEntry) {
    await check('main-thread batteries (Pharo 15) world: DOM bridge, events, handle cleanup & interrupt() during #ui bridge loop', async () => {
      await page.goto(base + 'embed.html?manual=1');
      const r = await page.evaluate(async () => {
        const box = document.createElement('div');
        box.style.width = '800px';
        box.style.height = '500px';
        document.body.appendChild(box);
        let frames = 0;
        const vm = await PharoEmbed.start({
          manifestUrl: 'manifest.json',
          image: 'batteries',
          container: box,
          mode: 'world',
          bridge: true,
          sliceMs: 6,
          onFrame() { frames++; },
        });
        try {
          await vm.whenOpen(180000);
          const t0 = performance.now();
          while (frames === 0 && performance.now() - t0 < 60000) await new Promise(res => setTimeout(res, 50));
          await vm.call('eval', `WebChannel at: 'ui-eval' mode: #ui origins: #(#page) put: [ :code | Smalltalk compiler evaluate: code ]. true`);
          const info = await vm.call('eval', `{ SystemVersion current printString. WebJS isAvailable. (Smalltalk hasClassNamed: #RSCanvas) }`);
          const b0 = { handles: vm.bridge.handleCount, listeners: vm.bridge.listenerCount };
          const dom = await vm.call('eval', `| doc host btn |
            doc := JSObject document.
            host := doc createElement: 'div'. host id: 'batt-spec-host'. doc body appendChild: host.
            1 to: 50 do: [ :i | | p | p := doc createElement: 'p'. p textContent: 'row ' , i printString. host appendChild: p ].
            btn := doc createElement: 'button'. btn id: 'batt-spec-btn'. host appendChild: btn.
            Smalltalk at: #BattSpecHits put: 0.
            Smalltalk at: #BattSpecL put: (btn on: 'click' do: [ :e | Smalltalk at: #BattSpecHits put: (Smalltalk at: #BattSpecHits) + 1 ]).
            (host call: 'querySelectorAll' with: 'p') length`);
          for (let i = 0; i < 10; i++) document.getElementById('batt-spec-btn').click();
          await new Promise(res => setTimeout(res, 400));
          const hits = await vm.call('eval', 'Smalltalk at: #BattSpecHits');
          await vm.call('ui-eval', `
            (Smalltalk at: #BattSpecL) remove.
            Smalltalk globals removeKey: #BattSpecL ifAbsent: [ nil ].
            (JSObject document getElementById: 'batt-spec-host') call: 'remove'.
            true`);
          await vm.call('eval', `3 timesRepeat: [ Smalltalk garbageCollect. (Delay forMilliseconds: 80) wait ]. true`);
          const b1 = { handles: vm.bridge.handleCount, listeners: vm.bridge.listenerCount };

          // User interrupt during #ui bridge loop must leave the bridge alive (no lock held!)
          const loopP = vm.call('ui-eval', `| w | w := JSObject window. 1 to: 200000 do: [ :i | w at: 'innerWidth' ]. 'done'`, { timeoutMs: 60000 }).catch(() => 'interrupted');
          await new Promise(res => setTimeout(res, 400));
          const intOk = vm.interrupt();
          await new Promise(res => setTimeout(res, 800));
          const probe = await vm.call('eval', `JSObject window at: 'innerHeight'`, { timeoutMs: 15000 });
          loopP.catch(() => {});
          return { frames, info, b0, dom, hits, b1, intOk, probe };
        } finally {
          vm.dispose();
          box.remove();
          const h = document.getElementById('batt-spec-host');
          if (h) h.remove();
        }
      });
      assert(r.frames >= 1 && r.info[1] === true && r.info[2] === true, 'batteries world booted: ' + JSON.stringify(r.info));
      assert(r.dom === 50 && r.hits === 10, 'batteries DOM + events: ' + JSON.stringify(r));
      assert(r.b1.handles <= r.b0.handles + 2 && r.b1.listeners === r.b0.listeners, 'batteries handles cleaned: ' + JSON.stringify({ b0: r.b0, b1: r.b1 }));
      assert(r.intOk === true && typeof r.probe === 'number' && r.probe > 0, 'batteries bridge alive after #ui interrupt: ' + JSON.stringify({ intOk: r.intOk, probe: r.probe }));
    });
  }

  // ---------------------------------------------------------------------------
  // Worker-thread library embedding with detached drawing (embed-worker.html)
  // ---------------------------------------------------------------------------
  await check('worker embed (embed-worker.html): detached main/worker/offscreen modes, 0 long tasks during worker busy loop, multi-rect paint, pointer input, stop/reopen & headless fallback', async () => {
    const worldSupported = !!(t.manifest && t.manifest.world);
    const ctx = await t.browser.newContext({ viewport: { width: 1280, height: 900 }, deviceScaleFactor: 2 });
    const wpage = await ctx.newPage();
    t.watch(wpage);
    try {
      await wpage.goto(t.base + 'embed-worker.html', { waitUntil: 'domcontentloaded' });
      await wpage.waitForFunction(
        () => document.getElementById('status')?.dataset?.state === 'ready'
          && document.getElementById('result')?.textContent?.startsWith('=>'),
        null,
        { timeout: 120000 }
      );

      // Worker busy loop + GC must produce 0 main-thread long tasks while rAF keeps ticking
      const busy = await wpage.evaluate(async () => {
        const beforeLT = window.PharoWorkerEmbedDemo.longTasks.length;
        let rafs = 0, alive = true;
        const step = () => { if (!alive) return; rafs++; requestAnimationFrame(step); };
        requestAnimationFrame(step);
        const val = await window.PharoWorkerEmbedDemo.run(
          '| t0 n | t0 := Time millisecondClockValue. n := 0. [ Time millisecondClockValue - t0 < 1500 ] whileTrue: [ n := n + 1 ]. Smalltalk garbageCollect. n'
        );
        alive = false;
        return {
          val,
          rafs,
          longTasksAdded: window.PharoWorkerEmbedDemo.longTasks.length - beforeLT,
          mode: window.PharoWorkerEmbedDemo.vm.mode,
          displayMode: window.PharoWorkerEmbedDemo.vm.displayMode,
        };
      });
      assert(typeof busy.val === 'number' && busy.val > 0, 'worker busy loop returned count: ' + JSON.stringify(busy));
      assert(busy.longTasksAdded === 0, 'expected 0 main-thread long tasks during worker busy loop + GC: ' + JSON.stringify(busy));
      assert(busy.rafs >= 20, 'expected smooth main-thread rAF during worker busy loop: ' + JSON.stringify(busy));

      if (worldSupported) {
        // 1. Detached main-thread 2D canvas: real HiDPI pixels, disjoint multi-rect paint, pointer input, resize
        const mainCheck = await wpage.evaluate(async () => {
          const vm = window.PharoWorkerEmbedDemo.vm;
          await vm.call('eval', `
            UIManager default defer: [
              (Morph new color: Color red; bounds: (20@20 extent: 40@40)) openInWorld.
              (Morph new color: Color blue; bounds: (200@120 extent: 40@40)) openInWorld.
              World doOneCycle.
            ].
            true
          `);
          await new Promise(r => setTimeout(r, 400));
          const c = document.querySelector('#world-stage canvas');
          const c2d = c.getContext('2d');
          const dpr = window.devicePixelRatio || 1;
          const redPx = [...c2d.getImageData(Math.round(40 * dpr), Math.round(40 * dpr), 1, 1).data];
          const bluePx = [...c2d.getImageData(Math.round(220 * dpr), Math.round(140 * dpr), 1, 1).data];
          return { w: c.width, h: c.height, cssW: c.clientWidth, cssH: c.clientHeight, dpr, redPx, bluePx, frames: vm.stats.frames };
        });
        assert(mainCheck.w === mainCheck.cssW * 2 && mainCheck.h === mainCheck.cssH * 2,
          'HiDPI 2x canvas sizing: ' + JSON.stringify(mainCheck));
        assert(mainCheck.redPx[0] === 255 && mainCheck.redPx[1] === 0 && mainCheck.redPx[2] === 0,
          'disjoint red morph pixel painted on detached main canvas: ' + JSON.stringify(mainCheck));
        assert(mainCheck.bluePx[0] === 0 && mainCheck.bluePx[1] === 0 && mainCheck.bluePx[2] === 255,
          'disjoint blue morph pixel painted on detached main canvas: ' + JSON.stringify(mainCheck));

        // Pointer input on detached main canvas reaches World activeHand
        const box = await wpage.locator('#world-stage canvas').boundingBox();
        await wpage.mouse.move(box.x + 115, box.y + 85);
        await wpage.mouse.down();
        await wpage.mouse.up();
        await wpage.waitForTimeout(300);
        const handPos = await wpage.evaluate(() => window.PharoWorkerEmbedDemo.vm.call('eval', 'World activeHand position asString'));
        assert(handPos === '(115@85)', 'pointer input reached detached World: ' + handPos);

        // Resize in main mode
        await wpage.setViewportSize({ width: 1000, height: 800 });
        await wpage.waitForTimeout(700);
        const resizedMain = await wpage.evaluate(async () => {
          const c = document.querySelector('#world-stage canvas');
          const ext = await window.PharoWorkerEmbedDemo.vm.call('eval', 'World extent asString');
          return { cssW: c.clientWidth, cssH: c.clientHeight, w: c.width, h: c.height, ext };
        });
        assert(resizedMain.ext === '(' + resizedMain.cssW + '@' + resizedMain.cssH + ')',
          'main mode resize updated World extent: ' + JSON.stringify(resizedMain));

        // 2. Switch to 3-thread displayMode: 'worker' (OffscreenCanvas + MessagePort via display-renderer-worker.js)
        await wpage.selectOption('#display-mode', 'worker');
        await wpage.waitForFunction(
          () => document.getElementById('status')?.dataset?.state === 'ready'
            && document.getElementById('active-mode')?.textContent === 'worker'
            && document.getElementById('world-placeholder')?.hidden === true
            && document.getElementById('result')?.textContent?.startsWith('=>'),
          null,
          { timeout: 120000 }
        );
        await wpage.setViewportSize({ width: 1200, height: 850 });
        await wpage.waitForTimeout(700);
        const workerResize = await wpage.evaluate(async () => {
          const c = document.querySelector('#world-stage canvas');
          const ext = await window.PharoWorkerEmbedDemo.vm.call('eval', 'World extent asString');
          return {
            cssW: c.clientWidth, cssH: c.clientHeight, ext,
            frames: window.PharoWorkerEmbedDemo.vm.stats.frames,
            hasRenderWorker: !!window.PharoWorkerEmbedDemo.vm.renderWorker,
          };
        });
        assert(workerResize.hasRenderWorker && workerResize.frames >= 2, '3-thread worker rendered frames: ' + JSON.stringify(workerResize));
        assert(workerResize.ext === '(' + workerResize.cssW + '@' + workerResize.cssH + ')',
          '3-thread worker resize updated World extent: ' + JSON.stringify(workerResize));

        // 3. Switch to displayMode: 'offscreen', then test Stop during busy loop + rapid mode switching
        await wpage.selectOption('#display-mode', 'offscreen');
        await wpage.waitForFunction(
          () => document.getElementById('status')?.dataset?.state === 'ready'
            && document.getElementById('active-mode')?.textContent === 'offscreen'
            && document.getElementById('result')?.textContent?.startsWith('=>'),
          null,
          { timeout: 120000 }
        );
      }

      // Stop during busy loop must terminate worker and preserve termination status text
      await wpage.click('#btn-busy');
      await wpage.waitForTimeout(150);
      await wpage.click('#btn-stop');
      await wpage.waitForTimeout(250);
      const afterStop = await wpage.evaluate(() => ({
        state: document.getElementById('status').dataset.state,
        result: document.getElementById('result').textContent,
        stopped: window.PharoWorkerEmbedDemo.vm.stopped,
        vmState: window.PharoWorkerEmbedDemo.vm.state(),
        exitedConst: window.PharoVMDriver.EXITED,
      }));
      assert(afterStop.state === 'stopped' && afterStop.stopped === true && afterStop.vmState === 3 && afterStop.vmState === afterStop.exitedConst,
        'stop during busy loop terminated cleanly: ' + JSON.stringify(afterStop));
      assert(!afterStop.result.includes('VMExitedError'),
        'stop message was not overwritten by VMExitedError: ' + JSON.stringify(afterStop));

      // Rapid mode switching mid-boot leaves exactly 1 canvas/sink and converges cleanly
      if (worldSupported) {
        await wpage.selectOption('#display-mode', 'worker');
        await wpage.waitForTimeout(50);
        await wpage.selectOption('#display-mode', 'main');
        await wpage.waitForFunction(
          () => document.getElementById('status')?.dataset?.state === 'ready'
            && document.getElementById('active-mode')?.textContent === 'main'
            && document.getElementById('result')?.textContent?.startsWith('=>'),
          null,
          { timeout: 120000 }
        );
        const domCounts = await wpage.evaluate(() => ({
          canvases: document.querySelectorAll('#world-stage canvas').length,
          sinks: document.querySelectorAll('textarea[aria-label="Pharo keyboard input"]').length,
        }));
        assert(domCounts.canvases === 1 && domCounts.sinks === 1,
          'rapid mode switching left no leaked canvas/sink: ' + JSON.stringify(domCounts));
      }

      // Multi-image manifest: end-to-end real worker boots verifying manifest.worldImageId,
      // ?image=<id>, unknown ?image=<id> fallback, and { image: undefined } non-clobbering
      const prevMultiOverride = Object.assign({}, t.manifestOverride);
      try {
        const baseEntry = (Array.isArray(t.manifest.images) && (t.manifest.images.find(e => e.default) || t.manifest.images[0]))
          || { id: t.manifest.imageId || 'p12', files: t.manifest.files, world: !!t.manifest.world, webPackage: t.manifest.webPackage || 0 };
        const multiImages = [
          Object.assign({}, baseEntry, { id: 'headless-default', default: true, world: false }),
          Object.assign({}, baseEntry, { id: 'world-alt', default: false, world: worldSupported }),
        ];
        t.manifestOverride = Object.assign({}, prevMultiOverride, {
          world: worldSupported,
          worldImageId: 'world-alt',
          images: multiImages,
        });

        // 1. Default embed-worker.html (no ?image=) must boot worldImageId ('world-alt') in real worker
        await wpage.goto(t.base + 'embed-worker.html?manual=1', { waitUntil: 'domcontentloaded' });
        const worldBoot = await wpage.evaluate(async () => {
          const vm = await window.PharoWorkerEmbedDemo.start({ image: undefined, autoRun: false });
          const val = await vm.call('eval', '20 + 22');
          return {
            imageId: vm.readyInfo && vm.readyInfo.imageId,
            freshMissing: vm.readyInfo && vm.readyInfo.freshMissing,
            mode: vm.mode,
            val,
          };
        });
        assert(worldBoot.imageId === 'world-alt' && !worldBoot.freshMissing
          && worldBoot.mode === (worldSupported ? 'world' : 'headless') && worldBoot.val === 42,
          'embed-worker.js boots manifest.worldImageId end-to-end: ' + JSON.stringify(worldBoot));

        // 2. ?image=headless-default must boot headless-default in headless mode
        await wpage.goto(t.base + 'embed-worker.html?manual=1&image=headless-default', { waitUntil: 'domcontentloaded' });
        const urlBoot = await wpage.evaluate(async () => {
          const vm = await window.PharoWorkerEmbedDemo.start({ autoRun: false });
          const val = await vm.call('eval', '10 + 5');
          return {
            imageId: vm.readyInfo && vm.readyInfo.imageId,
            freshMissing: vm.readyInfo && vm.readyInfo.freshMissing,
            mode: vm.mode,
            val,
          };
        });
        assert(urlBoot.imageId === 'headless-default' && !urlBoot.freshMissing
          && urlBoot.mode === 'headless' && urlBoot.val === 15,
          'embed-worker.js honors ?image=<id> end-to-end: ' + JSON.stringify(urlBoot));

        // 3. Unknown ?image=unknown-id must fall back cleanly to worldImageId ('world-alt')
        await wpage.goto(t.base + 'embed-worker.html?manual=1&image=unknown-id', { waitUntil: 'domcontentloaded' });
        const fallbackBoot = await wpage.evaluate(async () => {
          const vm = await window.PharoWorkerEmbedDemo.start({ autoRun: false });
          return {
            imageId: vm.readyInfo && vm.readyInfo.imageId,
            freshMissing: vm.readyInfo && vm.readyInfo.freshMissing,
            mode: vm.mode,
          };
        });
        assert(fallbackBoot.imageId === 'world-alt' && !fallbackBoot.freshMissing
          && fallbackBoot.mode === (worldSupported ? 'world' : 'headless'),
          'embed-worker.js falls back to worldEntry on unknown ?image=<id> end-to-end: ' + JSON.stringify(fallbackBoot));
      } finally {
        t.manifestOverride = prevMultiOverride;
      }

      // Headless-only manifest fallback (WASM_WORLD=OFF)
      const prevOverride = Object.assign({}, t.manifestOverride);
      try {
        const headlessImages = Array.isArray(t.manifest.images)
          ? t.manifest.images.map(e => Object.assign({}, e, { world: false }))
          : undefined;
        t.manifestOverride = Object.assign({}, prevOverride, { world: false }, headlessImages ? { images: headlessImages } : {});
        await wpage.goto(t.base + 'embed-worker.html', { waitUntil: 'domcontentloaded' });
        await wpage.waitForFunction(
          () => document.getElementById('status')?.dataset?.state === 'ready'
            && document.getElementById('result')?.textContent?.startsWith('=>'),
          null,
          { timeout: 120000 }
        );
        const hl = await wpage.evaluate(() => ({
          mode: window.PharoWorkerEmbedDemo.vm.mode,
          activeMode: document.getElementById('active-mode').textContent,
          statusText: document.getElementById('status').textContent,
          placeholder: document.getElementById('world-placeholder').textContent,
          placeholderHidden: document.getElementById('world-placeholder').hidden,
        }));
        assert(hl.mode === 'headless' && hl.activeMode === 'headless' && !hl.placeholderHidden && hl.placeholder.includes('headless'),
          'headless-only manifest fell back cleanly to headless worker: ' + JSON.stringify(hl));
      } finally {
        t.manifestOverride = prevOverride;
      }
    } finally {
      await ctx.close();
    }
  });
});
