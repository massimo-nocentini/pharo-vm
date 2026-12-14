// embed.test.mjs - unit and integration tests for PharoEmbed (main-thread embedding)
//
// usage: node tests/wasm/embed.test.mjs [WEB_DIR]
//
// Runs scheduler unit tests, validation tests, and real pharo-web VM tests
// (channel calls, short slices, cooperative interrupt, cooperative stop,
// dispose and reopen) in node.

import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import { createRequire } from 'node:module';
import zlib from 'node:zlib';

const require = createRequire(import.meta.url);
const srcdir = path.resolve(path.dirname(new URL(import.meta.url).pathname), '../..');
const webDir = path.resolve(process.argv[2] || path.join(srcdir, 'build-wasm/web'));

const PharoVMDriver = require(path.join(srcdir, 'packaging/emscripten/web/vm-driver.js'));
const PharoChannel = require(path.join(srcdir, 'packaging/emscripten/web/channel-client.js'));
const PharoCatalog = require(path.join(srcdir, 'packaging/emscripten/web/catalog.js'));
const PharoEmbed = require(path.join(srcdir, 'packaging/emscripten/web/pharo-embed.js'));

let passed = 0, failed = 0;
async function check(name, fn) {
  try {
    await fn();
    passed++;
    console.log('ok - ' + name);
  } catch (e) {
    failed++;
    console.error('not ok - ' + name);
    console.error('  ' + ((e && e.stack) || e));
  }
}

await check('scheduler: schedule, later, cancel, and close stop pending work', async () => {
  const ran = [];
  const s = PharoEmbed.createMainThreadScheduler({ sliceMs: 6, yieldToFrame: false });
  await new Promise(resolve => {
    s.schedule(() => { ran.push('a'); resolve(); });
  });
  const h = s.later(() => { ran.push('cancelled'); }, 20);
  s.cancel(h);
  await new Promise(resolve => {
    s.later(() => { ran.push('b'); resolve(); }, 10);
  });
  s.close();
  s.schedule(() => { ran.push('after-close'); });
  await new Promise(r => setTimeout(r, 40));
  assert.deepEqual(ran, ['a', 'b']);

  // Pending rAF yield must be cancelled when resetBurst()+schedule() or later() supersedes it
  const origRaf = globalThis.requestAnimationFrame;
  const origCancelRaf = globalThis.cancelAnimationFrame;
  let rafCalls = 0, rafCancelled = 0, rafCb = null;
  globalThis.requestAnimationFrame = cb => { rafCb = cb; return ++rafCalls; };
  globalThis.cancelAnimationFrame = () => { rafCancelled++; rafCb = null; };
  try {
    const order = [];
    const s2 = PharoEmbed.createMainThreadScheduler({ sliceMs: 1, frameBudgetMs: 0.001, yieldToFrame: true });
    // First schedule runs via MessageChannel and accumulates burstMs >= frameBudgetMs
    await new Promise(resolve => {
      s2.schedule(() => {
        const t0 = performance.now();
        while (performance.now() - t0 < 2) {}
        order.push('slice1');
        resolve();
      });
    });
    // Second schedule yields to rAF
    s2.schedule(() => { order.push('stale-raf'); });
    assert.equal(rafCalls, 1, 'entered rAF yield branch');
    // Reset burst and supersede with later(): must cancel the pending rAF yield
    await new Promise(resolve => {
      s2.later(() => { order.push('later'); resolve(); }, 5);
    });
    assert.equal(rafCancelled, 1, 'later() cancelled pending rAF yield');
    assert.equal(rafCb, null);
    s2.close();
    assert.deepEqual(order, ['slice1', 'later']);
  } finally {
    if (origRaf === undefined) delete globalThis.requestAnimationFrame;
    else globalThis.requestAnimationFrame = origRaf;
    if (origCancelRaf === undefined) delete globalThis.cancelAnimationFrame;
    else globalThis.cancelAnimationFrame = origCancelRaf;
  }

  // Without rAF (yieldToFrame: false / Node), continuous busy slices must NOT starve setTimeout
  const s3 = PharoEmbed.createMainThreadScheduler({ sliceMs: 4, frameBudgetMs: 8, yieldToFrame: false });
  let slices3 = 0, timerFiredAtSlice = -1;
  await new Promise((resolve, reject) => {
    const t0 = performance.now();
    const timer = setTimeout(() => {
      timerFiredAtSlice = slices3;
      s3.close();
      resolve();
    }, 25);
    const step = () => {
      slices3++;
      const st = performance.now();
      while (performance.now() - st < 4) {}
      if (performance.now() - t0 > 500) {
        clearTimeout(timer);
        s3.close();
        reject(new Error('setTimeout was starved by MessageChannel slices (' + slices3 + ' slices)'));
        return;
      }
      s3.schedule(step);
    };
    s3.schedule(step);
  });
  assert(timerFiredAtSlice > 0 && timerFiredAtSlice < 50, 'setTimeout ran promptly during busy slices: ' + timerFiredAtSlice);
});

await check('validation: invalid sliceMs and missing image reject cleanly', async () => {
  await assert.rejects(() => PharoEmbed.start({ sliceMs: 0, PharoVMDriver, PharoChannel }), /sliceMs/);
  await assert.rejects(() => PharoEmbed.start({ sliceMs: -5, PharoVMDriver, PharoChannel }), /sliceMs/);
  await assert.rejects(() => PharoEmbed.start({ sliceMs: NaN, PharoVMDriver, PharoChannel }), /sliceMs/);
  await assert.rejects(() => PharoEmbed.start({ image: {}, PharoVMDriver, PharoChannel }), /image\.image/);
});

await check('boot order: headless PharoEmbed runs web-repl.st before web-js-boot.st and web-channel-boot.st and defers startUp', async () => {
  const captured = [];
  const fakeCreateVM = async opts => {
    const written = new Map();
    const env = {};
    const streams = { 0: { stream_ops: {} }, 1: { stream_ops: {} }, 2: { stream_ops: {} } };
    const mod = {
      ENV: env,
      FS: {
        mkdirTree() {},
        chdir() {},
        writeFile(p, d) { written.set(p, d); },
        unlink() {},
        symlink() {},
        chmod() {},
        utime() {},
        init() {},
        getStream(fd) { return streams[fd]; },
      },
      _vm_started() { return 1; },
      _vm_resume() { return 1; },
      _vm_wakeup_ms() { return 1000; },
      _vm_set_slice_ms() {},
      _vm_request_stop() {},
      _vm_interrupt() {},
    };
    for (const fn of opts.preRun || []) fn(mod);
    captured.push({ args: opts.arguments.slice(), env: Object.assign({}, env), written });
    return mod;
  };
  const dummyFiles = [
    { path: '/pharo/st/web-repl.st', data: new Uint8Array([33]) },
    { path: '/pharo/st/web-channel.st', data: new Uint8Array([33]) },
    { path: '/pharo/st/web-js.st', data: new Uint8Array([33]) },
  ];
  const vmOn = await PharoEmbed.start({
    image: { image: new Uint8Array([1]), changes: new Uint8Array([1]) },
    files: dummyFiles,
    createPharoVM: fakeCreateVM,
    wasmModule: {},
    bridge: { global: {} },
    PharoVMDriver,
    PharoChannel,
  });
  vmOn.dispose();
  assert.deepEqual(captured[0].args.slice(captured[0].args.indexOf('st')), [
    'st', '--no-source', '/pharo/st/web-repl.st', '/pharo/st/web-js-boot.st', '/pharo/st/web-channel-boot.st',
  ]);
  assert.equal(captured[0].env.PHARO_WEB_CHANNEL_BOOT, '/pharo/st/web-channel.st');
  assert.equal(captured[0].env.PHARO_WEB_CHANNEL_BOOT_WAIT, '1');
  assert.equal(captured[0].env.PHARO_WEB_JS_BOOT, '/pharo/st/web-js.st');
  assert.equal(captured[0].env.PHARO_WEB_JS_BOOT_WAIT, '1');
  assert.ok(captured[0].written.has('/pharo/st/web-channel-boot.st'));
  assert.ok(captured[0].written.has('/pharo/st/web-js-boot.st'));

  const vmOff = await PharoEmbed.start({
    image: { image: new Uint8Array([1]), changes: new Uint8Array([1]) },
    files: dummyFiles,
    createPharoVM: fakeCreateVM,
    wasmModule: {},
    bridge: false,
    PharoVMDriver,
    PharoChannel,
  });
  vmOff.dispose();
  assert.deepEqual(captured[1].args.slice(captured[1].args.indexOf('st')), [
    'st', '--no-source', '/pharo/st/web-repl.st', '/pharo/st/web-channel-boot.st',
  ]);
  assert.equal(captured[1].env.PHARO_WEB_CHANNEL_BOOT, '/pharo/st/web-channel.st');
  assert.equal(captured[1].env.PHARO_WEB_CHANNEL_BOOT_WAIT, '1');
  assert.equal(captured[1].env.PHARO_WEB_JS_BOOT, undefined);
  assert.equal(captured[1].env.PHARO_WEB_JS_BOOT_WAIT, undefined);
});

// Load stock/default image bytes from webDir for real pharo-web tests
const manifestPath = path.join(webDir, 'manifest.json');
if (fs.existsSync(manifestPath) && fs.existsSync(path.join(webDir, 'pharo-web.js'))) {
  const manifest = JSON.parse(fs.readFileSync(manifestPath, 'utf8'));
  const createPharoVM = require(path.join(webDir, 'pharo-web.js'));
  const wasmBytes = fs.readFileSync(path.join(webDir, 'pharo-web.wasm'));
  const wasmModule = await WebAssembly.compile(wasmBytes);

  const readGz = rel => {
    const raw = fs.readFileSync(path.join(webDir, rel));
    return raw[0] === 0x1f && raw[1] === 0x8b ? new Uint8Array(zlib.gunzipSync(raw)) : new Uint8Array(raw);
  };
  const imgMeta = manifest.files.find(f => f.path === 'Pharo.image');
  const chgMeta = manifest.files.find(f => f.path === 'Pharo.changes');
  const srcMeta = manifest.files.find(f => f.path.endsWith('.sources'));
  const imageBytes = readGz(imgMeta.url);
  const changesBytes = readGz(chgMeta.url);
  const sourcesBytes = srcMeta ? readGz(srcMeta.url) : null;
  // Finding 16c: worker pages must not fetch st/web-js.st via manifest.st
  assert.ok(!(manifest.st || []).includes('st/web-js.st'), 'manifest.st omits st/web-js.st');
  assert.ok((manifest.embedSt || []).includes('st/web-js.st'), 'manifest.embedSt lists st/web-js.st');

  const stFiles = [...(manifest.st || []), ...(manifest.embedSt || [])].map(rel => ({
    path: '/pharo/' + rel,
    data: new Uint8Array(fs.readFileSync(path.join(webDir, rel))),
  }));
  const libFiles = (manifest.libraries || []).map(name => ({
    path: '/pharo/' + name,
    data: new Uint8Array(0),
  }));

  function startEmbedded(extra = {}) {
    return PharoEmbed.start(Object.assign({
      image: {
        image: imageBytes,
        changes: changesBytes,
        sources: srcMeta ? { name: srcMeta.path, data: sourcesBytes } : undefined,
      },
      files: [...libFiles, ...stFiles],
      createPharoVM,
      wasmModule,
      sliceMs: 6,
      yieldToFrame: false,
      PharoVMDriver,
      PharoChannel,
      PharoCatalog,
    }, extra));
  }

  await check('PharoEmbed.start: boots pharo-web with short slices and answers channel calls', async () => {
    let out = '';
    const vm = await startEmbedded({
      onOutput(fd, text) { if (fd === 1) out += text; },
    });
    try {
      assert.equal(vm.isRunning, true);
      assert.equal(vm.bridge, null, 'bridge is disabled by default (opt-in)');
      assert.equal(vm.sliceMs, 6);
      await vm.whenOpen(60000);
      assert.equal(vm.isOpen, true);
      // Verify WebJSPlugin is disabled at the host boundary when bridge is omitted
      const defaultBridgeProbe = await vm.call('eval', `
        | cls |
        cls := (Object << #DefaultBridgeOffProbe package: 'DefaultBridgeOffProbe') install.
        cls class compile: 'avail <primitive: #primitiveJSIsAvailable module: #WebJSPlugin> ^ #fail'.
        cls class compile: 'inv: b <primitive: #primitiveJSInvoke module: #WebJSPlugin error: ec> ^ ec asString'.
        { cls avail. cls inv: #[1 1 0 0 0 0 0 0 0] }
      `);
      assert.deepEqual(defaultBridgeProbe, [false, 'unsupported operation']);
      assert.equal(await vm.call('ping', { a: 1, b: [true, null, 'hi'] }).then(v => JSON.stringify(v)),
                   '{"a":1,"b":[true,null,"hi"]}');
      assert.equal(await vm.call('eval', '6 * 7'), 42);
      const errName = await vm.call('eval', '1 / 0').then(() => 'resolved', e => e.name);
      assert.equal(errName, 'ZeroDivide');
      assert.ok(vm.stats.slices > 0, 'slices ran: ' + vm.stats.slices);
      // Dynamic setSliceMs
      vm.setSliceMs(4);
      assert.equal(vm.sliceMs, 4);
      assert.equal(await vm.call('ping', 99), 99);
    } finally {
      vm.dispose();
    }
    assert.equal(vm.isRunning, false);
    assert.equal(vm.disposed, true);
    const afterName = await vm.call('ping', 1).then(() => 'resolved', e => e.name);
    assert.equal(afterName, 'VMExitedError');
  });

  await check('PharoEmbed: cooperative interrupt() stops a busy REPL loop while VM stays alive', async () => {
    let out = '', err = '';
    const vm = await startEmbedded({
      onOutput(fd, text) { if (fd === 1) out += text; else if (fd === 2) err += text; },
    });
    try {
      await vm.whenOpen(60000);
      // Wait for REPL prompt
      const t0 = Date.now();
      while (!/st> $/.test(out) && Date.now() - t0 < 15000) await new Promise(r => setTimeout(r, 20));
      assert.ok(/st> $/.test(out), 'prompt appeared');
      const before = out.length;
      vm.feed('| t | t := Time millisecondClockValue. [ Time millisecondClockValue - t < 30000 ] whileTrue. #finished\n');
      await new Promise(r => setTimeout(r, 150));
      const reg = vm.interrupt();
      assert.equal(reg, true, 'interrupt semaphore was registered');
      const t1 = Date.now();
      while (!/st> $/.test(out.slice(before)) && Date.now() - t1 < 10000) await new Promise(r => setTimeout(r, 20));
      assert.ok(/Interrupted\./.test(err), 'stderr had Interrupted., got: ' + err);
      assert.ok(!/#finished/.test(out.slice(before)), 'loop was interrupted before finishing');
      assert.equal(await vm.call('ping', 'still-alive'), 'still-alive');
    } finally {
      vm.dispose();
    }
  });

  await check('PharoEmbed: cooperative stop() halts a busy loop, rejects pending calls, and allows reopen', async () => {
    let stopped = false;
    const vm1 = await startEmbedded({
      onStop() { stopped = true; },
    });
    await vm1.whenOpen(60000);
    // Launch a long sleeping call and a busy background loop
    const pending = vm1.call('sleep', 60000).then(() => 'resolved', e => e.name);
    await vm1.call('eval', '[ [ true ] whileTrue ] forkAt: 40. 1');
    await new Promise(r => setTimeout(r, 50));
    const slicesAtStop = vm1.stats.slices;
    vm1.stop();
    vm1.stop(); // idempotent
    assert.equal(vm1.isRunning, false);
    assert.equal(stopped, true);
    assert.equal(await pending, 'VMExitedError');
    await new Promise(r => setTimeout(r, 80));
    assert.equal(vm1.stats.slices, slicesAtStop, 'no more slices after stop()');
    vm1.dispose();

    // Reopen a fresh VM right after
    const vm2 = await startEmbedded();
    try {
      await vm2.whenOpen(60000);
      assert.equal(await vm2.call('eval', '100 + 23'), 123);
    } finally {
      vm2.dispose();
    }
  });

  await check('PharoEmbed (M2): display framebuffer, resize, blit/present, and input events', async () => {
    const frames = [];
    const titles = [];
    const vm = await startEmbedded({
      mode: 'headless',
      display: true,
      width: 320,
      height: 200,
      onFrame(m) { frames.push(m); },
      onTitle(t) { titles.push(t); },
    });
    try {
      await vm.whenOpen(60000);
      assert.ok(vm.display, 'display controller created');
      // Exercise WebDisplayPlugin primitives from Smalltalk through PharoEmbed's main-thread display
      const avail = await vm.call('eval', `
        | cls |
        cls := (Object << #EmbedDisplayProbe package: 'EmbedDisplayProbe') install.
        cls class compile: 'isAvailable <primitive: #primitiveWebDisplayIsAvailable module: #WebDisplayPlugin> ^ false'.
        cls class compile: 'canvasExtent <primitive: #primitiveWebCanvasExtent module: #WebDisplayPlugin> ^ nil'.
        cls class compile: 'setTitle: bytes <primitive: #primitiveWebSetTitle module: #WebDisplayPlugin> ^ nil'.
        cls class compile: 'blit: bits w: w h: h d: d l: l t: t r: r b: b <primitive: #primitiveWebBlit module: #WebDisplayPlugin> ^ nil'.
        cls class compile: 'present <primitive: #primitiveWebPresent module: #WebDisplayPlugin> ^ nil'.
        cls class compile: 'nextEvent: buf <primitive: #primitiveWebNextEvent module: #WebDisplayPlugin> ^ false'.
        { cls isAvailable. cls canvasExtent x. cls canvasExtent y }
      `);
      assert.deepEqual(avail, [true, 320, 200]);

      // Blit a solid red pixel block (0xFFFF0000 -> RGBA FF 00 00 FF) and present
      await vm.call('eval', `
        | bits |
        EmbedDisplayProbe setTitle: 'Embedded Pharo' utf8Encoded.
        bits := Bitmap new: 16 * 16 withAll: 16rFFFF0000.
        EmbedDisplayProbe blit: bits w: 16 h: 16 d: 32 l: 0 t: 0 r: 16 b: 16.
        EmbedDisplayProbe present.
        true
      `);
      assert.equal(titles[0], 'Embedded Pharo');
      assert.ok(frames.length >= 1, 'onFrame called: ' + frames.length);
      assert.equal(vm.stats.frames >= 1, true);
      assert.equal(vm.display.frame.width, 16);
      assert.equal(vm.display.frame.height, 16);
      // Pixel 0 should be RGBA (255, 0, 0, 255)
      assert.deepEqual([...vm.display.frame.data.slice(0, 4)], [255, 0, 0, 255]);

      // Push a synthetic mouse press event and read it from Smalltalk
      vm.sendEvent([2, 1000, 42, 84, 1, 0, 0, 0]);
      const ev = await vm.call('eval', `
        | buf out |
        buf := IntegerArray new: 8.
        out := OrderedCollection new.
        [ EmbedDisplayProbe nextEvent: buf ] whileTrue: [ out add: buf asArray ].
        out asArray
      `);
      assert.ok(ev.some(r => r[0] === 2 && r[2] === 42 && r[3] === 84 && r[4] === 1),
                'expected press event in ' + JSON.stringify(ev));

      // Resize display and verify new extent
      vm.resize(640, 480, 2);
      const ext = await vm.call('eval', '{ EmbedDisplayProbe canvasExtent x. EmbedDisplayProbe canvasExtent y }');
      assert.deepEqual(ext, [640, 480]);
    } finally {
      vm.dispose();
    }
  });

  await check('PharoEmbed: stderr defaults to onDiag when onOutput is omitted, AbortSignal aborts start, and failed start cleans up', async () => {
    // 1. Default fd 2 -> onDiag when onOutput is omitted (Finding 10)
    const diagLines = [];
    const vmDiag = await startEmbedded({
      onDiag(t) { diagLines.push(t); },
    });
    try {
      await vmDiag.whenOpen(60000);
      await vmDiag.call('eval', "Stdio stderr nextPutAll: 'embed-stderr-visible'; lf; flush. true");
      await new Promise(r => setTimeout(r, 40));
      assert.ok(diagLines.some(l => l.includes('embed-stderr-visible')),
        'stderr routed to onDiag by default: ' + JSON.stringify(diagLines));
    } finally {
      vmDiag.dispose();
    }

    // 2. AbortSignal cancels start cleanly with AbortError (Finding 12), including mid-Driver.start without firing onStop
    const ac = new AbortController();
    ac.abort();
    await assert.rejects(
      () => startEmbedded({ signal: ac.signal }),
      err => err && err.name === 'AbortError'
    );
    const ac2 = new AbortController();
    let abortedStopFired = false;
    await assert.rejects(
      () => startEmbedded({
        signal: ac2.signal,
        onStop() { abortedStopFired = true; },
        createPharoVM: async opts => {
          const m = await createPharoVM(opts);
          ac2.abort();
          return m;
        },
      }),
      err => err && err.name === 'AbortError'
    );
    assert.equal(abortedStopFired, false, 'aborted start must not invoke onStop callback');

    // 3. Failed Driver.start cleans up scheduler and display without leaking (Finding 13)
    const failingCreate = () => Promise.reject(new Error('synthetic wasm failure'));
    await assert.rejects(
      () => startEmbedded({ createPharoVM: failingCreate, display: true, width: 100, height: 80 }),
      /synthetic wasm failure/
    );

    // 4. Round 2 Item 13: bridge: false must strip config.enableWebJS
    const vmStrip = await startEmbedded({ bridge: false, config: { enableWebJS: true } });
    try {
      assert.equal(vmStrip.bridge, null, 'bridge: false must not attach host bridge even with config.enableWebJS: true');
      await vmStrip.whenOpen(60000);
      assert.equal(await vmStrip.call('eval', '3 + 4'), 7);
    } finally {
      vmStrip.dispose();
    }

    // 5. Round 2 Nit 14a: deferred interrupt() inside a slice answers false when no interrupt semaphore is registered
    let intRet = null;
    const g = { trigger: () => { intRet = vmNoInt.interrupt(); return 'triggered'; } };
    const vmNoInt = await startEmbedded({
      bridge: { global: g },
      files: [...libFiles, ...stFiles, { path: '/pharo/st/web-js.st', data: fs.readFileSync(path.join(srcdir, 'packaging/emscripten/st/web-js.st')) }],
    });
    try {
      await vmNoInt.whenOpen(60000);
      await vmNoInt.call('eval', `
        | cls |
        cls := (Object << #NoIntProbe package: 'NoIntProbe') install.
        cls class compile: 'clearInt: i <primitive: #primitiveSetInterruptSemaphore module: #WebHostPlugin> ^ nil'.
        cls clearInt: 0.
        true
      `);
      assert.equal(await vmNoInt.call('eval', "JSObject global call: 'trigger'"), 'triggered');
      assert.equal(intRet, false, 'deferred interrupt without registered interrupt semaphore must answer false');
    } finally {
      vmNoInt.dispose();
    }
  });

  await check('PharoEmbed Round 3: setImmediate timer fairness in Node, hidden-tab scheduler stays on MessageChannel, and build-keyed PharoWebJS isolation', async () => {
    // 1. Node timer fairness during a busy Smalltalk loop (setImmediate burst yield, Item 6a)
    const vmFair = await startEmbedded({ yieldToFrame: false });
    try {
      await vmFair.whenOpen(60000);
      let ticks = 0;
      const iv = setInterval(() => { ticks++; }, 10);
      await vmFair.call('eval', '| t | t := Time millisecondClockValue. [ Time millisecondClockValue - t < 300 ] whileTrue: [ 50 factorial ]. 1', { timeoutMs: 30000 });
      clearInterval(iv);
      assert.ok(ticks >= 10, '10 ms setInterval fired fairly during 300 ms busy loop: ticks=' + ticks);
    } finally {
      vmFair.dispose();
    }

    // 2. Hidden-tab scheduler (Item 6b): with no setImmediate and document.visibilityState === "hidden",
    // stays on MessageChannel for bursts < 1000 ms and yields to setTimeout(0) once per ~1 s of continuous busy work.
    const origDoc = globalThis.document;
    const origSetImm = globalThis.setImmediate;
    const origSetTO = globalThis.setTimeout;
    const origPerfNow = performance.now.bind(performance);
    let toZeroCalls = 0;
    try {
      globalThis.document = { visibilityState: 'hidden' };
      globalThis.setImmediate = undefined;
      globalThis.setTimeout = (fn, ms, ...rest) => {
        if (!ms) toZeroCalls++;
        return origSetTO(fn, ms, ...rest);
      };
      const sched = PharoEmbed.createMainThreadScheduler({ sliceMs: 6, frameBudgetMs: 10, yieldToFrame: true });
      let ran = 0;
      await new Promise(resolve => {
        const step = () => {
          const t0 = origPerfNow();
          while (origPerfNow() - t0 < 12) {} // > frameBudgetMs (10 ms) per slice
          if (++ran < 6) sched.schedule(step);
          else { sched.close(); resolve(); }
        };
        sched.schedule(step);
      });
      assert.equal(ran, 6);
      assert.equal(toZeroCalls, 0, 'hidden tab stayed on MessageChannel across 6 bursts (~72 ms) with 0 setTimeout(0) calls');

      // Now simulate > 1000 ms of continuous hidden busy work via virtual clock: must insert periodic setTimeout(0) yield
      let fakeNow = 0;
      performance.now = () => fakeNow;
      toZeroCalls = 0;
      const sched2 = PharoEmbed.createMainThreadScheduler({ sliceMs: 6, frameBudgetMs: 10, yieldToFrame: true });
      let ran2 = 0;
      await new Promise(resolve => {
        const step = () => {
          fakeNow += 250; // burstMs updates after step() returns, so 7 slices cross the 1000 ms cap once
          if (++ran2 < 7) sched2.schedule(step);
          else { sched2.close(); resolve(); }
        };
        sched2.schedule(step);
      });
      assert.equal(ran2, 7);
      assert.equal(toZeroCalls, 1, 'hidden tab inserted exactly 1 setTimeout(0) yield after crossing 1000 ms busy budget');
    } finally {
      performance.now = origPerfNow;
      globalThis.document = origDoc;
      globalThis.setImmediate = origSetImm;
      globalThis.setTimeout = origSetTO;
    }
  });
} else {
  console.log('# skipping real pharo-web checks (no ' + webDir + '/pharo-web.js)');
}

console.log(`# ${passed} passed, ${failed} failed`);
process.exit(failed ? 1 : 0);
