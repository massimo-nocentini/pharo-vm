// worker-embed.test.mjs - unit and integration tests for PharoEmbed worker mode
// and detached display rendering (VM in worker thread, drawing on main thread or
// dedicated drawing thread via MessagePort).
//
// usage: node tests/wasm/worker-embed.test.mjs [WEB_DIR]

import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import zlib from 'node:zlib';
import { createRequire } from 'node:module';
import { Worker as NodeWorker } from 'node:worker_threads';

const require = createRequire(import.meta.url);
const srcdir = path.resolve(path.dirname(new URL(import.meta.url).pathname), '../..');
const webDir = path.resolve(process.argv[2] || path.join(srcdir, 'build-wasm/web'));

const PharoDisplay = require(path.join(srcdir, 'packaging/emscripten/web/display-worker.js'));
const PharoVMDriver = require(path.join(srcdir, 'packaging/emscripten/web/vm-driver.js'));
const PharoChannel = require(path.join(srcdir, 'packaging/emscripten/web/channel-client.js'));
const PharoEmbed = require(path.join(srcdir, 'packaging/emscripten/web/pharo-embed.js'));
const PharoStorage = require(path.join(srcdir, 'packaging/emscripten/web/vm-storage.js'));
const WorkerShim = require(path.join(srcdir, 'tests/wasm/lib/worker-shim.js'));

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

function withTimeout(promise, ms, message) {
  let timer = 0;
  return Promise.race([
    promise,
    new Promise((_, rej) => { timer = setTimeout(() => rej(new Error(message)), ms); }),
  ]).finally(() => clearTimeout(timer));
}

// Helper to build a fake WASM module heap for PharoDisplay unit tests
function makeFakeModule(width, height) {
  const frameBytes = width * height * 4;
  const rectsOffset = 4096;
  const pixelsOffset = 8192;
  const mem = new ArrayBuffer(pixelsOffset + frameBytes + 4096);
  const HEAPU8 = new Uint8Array(mem);
  const HEAP32 = new Int32Array(mem);
  const events = [];
  let extW = 0, extH = 0, pixW = 0, pixH = 0;
  const mod = {
    HEAPU8,
    HEAP32,
    _webdisplay_push_event(...args) { events.push(args); return 1; },
    _webdisplay_set_extent(w, h) { extW = w; extH = h; },
    _webdisplay_set_pixel_extent(w, h) { pixW = w; pixH = h; },
    _webdisplay_clipboard_buffer() { return 0; },
    _webdisplay_clipboard_commit() {},
  };
  return {
    mod,
    pixelsOffset,
    rectsOffset,
    events,
    getExtent: () => ({ extW, extH, pixW, pixH }),
    setPixel(x, y, r, g, b, a = 255) {
      const at = pixelsOffset + (y * width + x) * 4;
      HEAPU8[at] = r; HEAPU8[at + 1] = g; HEAPU8[at + 2] = b; HEAPU8[at + 3] = a;
    },
    setRects(list) {
      for (let i = 0; i < list.length; i++) {
        const base = (rectsOffset >>> 2) + i * 4;
        HEAP32[base] = list[i][0];
        HEAP32[base + 1] = list[i][1];
        HEAP32[base + 2] = list[i][2];
        HEAP32[base + 3] = list[i][3];
      }
    },
  };
}

// ---------------------------------------------------------------------------
// 1. Unit tests for PharoDisplay detached packing & PharoDisplay.createRenderer
// ---------------------------------------------------------------------------

await check('PharoDisplay detached mode: full frame, partial dirty rects, clamping, resize, and renderer parity', async () => {
  const W = 8, H = 6;
  const fake = makeFakeModule(W, H);
  // Fill initial pattern
  for (let y = 0; y < H; y++) {
    for (let x = 0; x < W; x++) fake.setPixel(x, y, x * 10, y * 20, 50, 255);
  }
  const posted = [];
  const disp = PharoDisplay.create({ mode: 'detached' }, (m, xfer) => posted.push({ m, xfer }));
  const drv = { module: fake.mod, dead: false, kick() {} };
  disp.handle({ kind: 'attach' }, drv);

  // First present must always be full: true regardless of dirty rect subset
  fake.setRects([[1, 1, 2, 2]]);
  disp.present(fake.pixelsOffset, W, H, fake.rectsOffset, 1);
  assert.equal(posted.length, 1);
  assert.equal(posted[0].m.kind, 'frame');
  assert.equal(posted[0].m.full, true);
  assert.equal(posted[0].m.patches.length, 1);
  assert.deepEqual(posted[0].m.patches[0], { x: 0, y: 0, w: W, h: H, offset: 0 });
  assert.equal(posted[0].xfer.length, 1);
  assert.equal(posted[0].xfer[0], posted[0].m.pixels);
  assert.equal(posted[0].m.pixels.byteLength, W * H * 4);

  // Apply to memory renderer AND mock 2D canvas renderer
  const memRenderer = PharoDisplay.createRenderer(null);
  const putCalls = [];
  const mockCanvas = {
    width: 0,
    height: 0,
    getContext() {
      return {
        putImageData(img, x, y) {
          putCalls.push({ x, y, w: img.width, h: img.height, bytes: new Uint8ClampedArray(img.data) });
        },
      };
    },
  };
  const canvasRenderer = PharoDisplay.createRenderer(mockCanvas);

  assert.equal(memRenderer.apply(posted[0].m), true);
  assert.equal(canvasRenderer.apply(posted[0].m), true);
  assert.equal(memRenderer.width, W);
  assert.equal(memRenderer.height, H);
  assert.equal(mockCanvas.width, W);
  assert.equal(mockCanvas.height, H);
  assert.equal(putCalls.length, 1);
  assert.deepEqual([putCalls[0].x, putCalls[0].y, putCalls[0].w, putCalls[0].h], [0, 0, W, H]);

  // Second present: two small dirty rects + one out-of-bounds/empty rect + one partially overhanging rect
  fake.setPixel(2, 1, 200, 10, 20, 255);
  fake.setPixel(3, 1, 201, 11, 21, 255);
  fake.setPixel(7, 5, 99, 88, 77, 255);
  fake.setRects([
    [2, 1, 2, 1],        // 2x1 rect
    [100, 100, 5, 5],    // completely out of bounds -> skipped
    [7, 5, 4, 4],        // overhangs right/bottom -> clamped to [7, 5, 1, 1]
  ]);
  disp.present(fake.pixelsOffset, W, H, fake.rectsOffset, 3);
  assert.equal(posted.length, 2);
  const msg2 = posted[1].m;
  assert.equal(msg2.full, false);
  assert.equal(msg2.patches.length, 2);
  assert.deepEqual(msg2.patches[0], { x: 2, y: 1, w: 2, h: 1, offset: 0 });
  assert.deepEqual(msg2.patches[1], { x: 7, y: 5, w: 1, h: 1, offset: 8 });
  assert.equal(msg2.pixels.byteLength, 12);

  assert.equal(memRenderer.apply(msg2), true);
  assert.equal(canvasRenderer.apply(msg2), true);
  // Check exact pixel values reconstructed in memRenderer
  const p21 = (1 * W + 2) * 4;
  assert.deepEqual([...memRenderer.frame.data.subarray(p21, p21 + 8)], [200, 10, 20, 255, 201, 11, 21, 255]);
  const p75 = (5 * W + 7) * 4;
  assert.deepEqual([...memRenderer.frame.data.subarray(p75, p75 + 4)], [99, 88, 77, 255]);
  // Unmodified pixel must stay intact
  const p00 = 0;
  assert.deepEqual([...memRenderer.frame.data.subarray(p00, p00 + 4)], [0, 0, 50, 255]);
  // Canvas renderer received both patches
  assert.equal(putCalls.length, 3);
  assert.deepEqual([putCalls[1].x, putCalls[1].y, putCalls[1].w, putCalls[1].h], [2, 1, 2, 1]);
  assert.deepEqual([putCalls[2].x, putCalls[2].y, putCalls[2].w, putCalls[2].h], [7, 5, 1, 1]);

  // Third present: resize to 4x3 must force full: true
  const W2 = 4, H2 = 3;
  const fake2 = makeFakeModule(W2, H2);
  for (let y = 0; y < H2; y++) for (let x = 0; x < W2; x++) fake2.setPixel(x, y, 1, 2, 3, 255);
  drv.module = fake2.mod;
  fake2.setRects([[0, 0, 1, 1]]);
  disp.present(fake2.pixelsOffset, W2, H2, fake2.rectsOffset, 1);
  const msg3 = posted[2].m;
  assert.equal(msg3.full, true);
  assert.equal(msg3.width, W2);
  assert.equal(msg3.height, H2);
  assert.equal(msg3.pixels.byteLength, W2 * H2 * 4);
  assert.equal(memRenderer.apply(msg3), true);
  assert.equal(canvasRenderer.apply(msg3), true);
  assert.equal(memRenderer.width, W2);
  assert.equal(mockCanvas.width, W2);
  disp.close();
});

await check('PharoDisplay MessagePort transport: separates pixel stream from controller metadata and queues early port messages', async () => {
  const ch = new MessageChannel();
  const ctrlMsgs = [];
  const portMsgs = [];
  ch.port2.onmessage = ({ data }) => portMsgs.push(data);

  const disp = PharoDisplay.create({ mode: 'detached', port: ch.port1 }, m => ctrlMsgs.push(m));
  // Send a resize over port2 BEFORE attach -> must be queued and replayed on attach
  ch.port2.postMessage({ kind: 'resize', width: 320, height: 240, pixelWidth: 640, pixelHeight: 480 });
  await new Promise(r => setTimeout(r, 20));

  const fake = makeFakeModule(4, 4);
  fake.setPixel(0, 0, 12, 34, 56, 255);
  fake.setRects([[0, 0, 4, 4]]);
  let kicked = 0;
  const drv = { module: fake.mod, dead: false, kick() { kicked++; } };
  disp.handle({ kind: 'attach' }, drv);

  assert.deepEqual(fake.getExtent(), { extW: 320, extH: 240, pixW: 640, pixH: 480 });
  assert.ok(kicked >= 1, 'early port resize kicked VM');

  disp.present(fake.pixelsOffset, 4, 4, fake.rectsOffset, 1);
  await new Promise(r => setTimeout(r, 20));

  assert.equal(ctrlMsgs.length, 1);
  assert.equal(ctrlMsgs[0].kind, 'frame');
  assert.equal(ctrlMsgs[0].detached, true);
  assert.equal(ctrlMsgs[0].pixels, undefined, 'controller notification carries no pixel buffer');

  assert.equal(portMsgs.length, 1);
  assert.equal(portMsgs[0].kind, 'frame');
  assert.ok(portMsgs[0].pixels instanceof ArrayBuffer);
  assert.equal(portMsgs[0].pixels.byteLength, 4 * 4 * 4);
  const bytes = new Uint8ClampedArray(portMsgs[0].pixels);
  assert.deepEqual([...bytes.subarray(0, 4)], [12, 34, 56, 255]);

  disp.close();
  ch.port2.close();
});

await check('PharoDisplay MessagePort FIFO ordering when a controller message attaches VM before explicit attach', async () => {
  const ch = new MessageChannel();
  const disp = PharoDisplay.create({ mode: 'detached', port: ch.port1 }, () => {});
  // Queue port resize #1 (320x240) before VM is attached
  ch.port2.postMessage({ kind: 'resize', width: 320, height: 240, pixelWidth: 320, pixelHeight: 240 });
  await new Promise(r => setTimeout(r, 20));

  const fake = makeFakeModule(4, 4);
  const drv = { module: fake.mod, dead: false, kick() {} };
  // Controller delivers a non-attach message first -> must flush pendingPort (#1) immediately
  disp.handle({ kind: 'event', event: [1, 0, 10, 10, 0, 0, 0, 0] }, drv);
  assert.deepEqual(fake.getExtent(), { extW: 320, extH: 240, pixW: 320, pixH: 240 });

  // Subsequent port resize #2 (640x480) then explicit attach must keep 640x480 (not revert to 320x240)
  ch.port2.postMessage({ kind: 'resize', width: 640, height: 480, pixelWidth: 640, pixelHeight: 480 });
  await new Promise(r => setTimeout(r, 20));
  disp.handle({ kind: 'attach' }, drv);
  assert.deepEqual(fake.getExtent(), { extW: 640, extH: 480, pixW: 640, pixH: 480 });

  disp.close();
  ch.port2.close();
});

// ---------------------------------------------------------------------------
// 2. Unit tests for PharoEmbed.startWorker validation, AbortSignal & 3-thread wiring
// ---------------------------------------------------------------------------

await check('PharoEmbed.startWorker validation: rejects bridge: true, bad sliceMs, bad displayMode, missing offscreen, and pre-aborted signal', async () => {
  await assert.rejects(() => PharoEmbed.start({ worker: true, bridge: true, PharoChannel }), /main thread/);
  await assert.rejects(() => PharoEmbed.startWorker({ sliceMs: 0, PharoChannel }), /sliceMs/);
  await assert.rejects(() => PharoEmbed.startWorker({ sliceMs: -1, PharoChannel }), /sliceMs/);
  await assert.rejects(() => PharoEmbed.startWorker({ displayMode: 'invalid', PharoChannel }), /displayMode/);
  await assert.rejects(() => PharoEmbed.startWorker({ displayMode: 'worker', PharoChannel }), /requires canvas or container/);
  await assert.rejects(() => PharoEmbed.startWorker({ displayMode: 'offscreen', PharoChannel }), /requires canvas or container/);
  await assert.rejects(() => PharoEmbed.startWorker({ image: {}, PharoChannel }), /image\.image/);

  // Pre-aborted signal must reject before spawning any worker
  const ac = new AbortController();
  ac.abort();
  let spawned = false;
  await assert.rejects(
    () => PharoEmbed.startWorker({
      signal: ac.signal,
      PharoChannel,
      createWorker() { spawned = true; return {}; },
    }),
    err => err && err.name === 'AbortError'
  );
  assert.equal(spawned, false);

  // Canvas lacking transferControlToOffscreen must fail cleanly in 'worker' and 'offscreen' modes
  const bareCanvas = { width: 100, height: 100, clientWidth: 100, clientHeight: 100, style: {} };
  await assert.rejects(
    () => PharoEmbed.startWorker({
      manifest: { build: 'test', image: 'Pharo.image', files: [], st: [], libraries: [] },
      manifestUrl: null,
      wasmModule: {},
      canvas: bareCanvas,
      displayMode: 'worker',
      PharoChannel,
      createWorker() { return { postMessage() {}, terminate() {} }; },
    }),
    /transferControlToOffscreen/
  );
  await assert.rejects(
    () => PharoEmbed.startWorker({
      manifest: { build: 'test', image: 'Pharo.image', files: [], st: [], libraries: [] },
      manifestUrl: null,
      wasmModule: {},
      canvas: bareCanvas,
      displayMode: 'offscreen',
      PharoChannel,
      createWorker() { return { postMessage() {}, terminate() {} }; },
    }),
    /transferControlToOffscreen/
  );
});

await check('PharoEmbed.startWorker: AbortSignal mid-startup terminates worker; 3-thread displayMode worker wires OffscreenCanvas + MessagePort', async () => {
  // Mid-startup abort terminates the spawned worker
  const ac = new AbortController();
  let vmTerminated = false;
  const pAbort = PharoEmbed.startWorker({
    manifest: { build: 't1', image: 'Pharo.image', files: [], st: [], libraries: [] },
    manifestUrl: null,
    wasmModule: {},
    signal: ac.signal,
    PharoChannel,
    createWorker() {
      return {
        onmessage: null,
        onerror: null,
        postMessage() { setTimeout(() => ac.abort(), 10); },
        terminate() { vmTerminated = true; },
      };
    },
  });
  await assert.rejects(() => pAbort, err => err && err.name === 'AbortError');
  assert.equal(vmTerminated, true);

  // 3-thread displayMode: 'worker' wiring test
  const fakeOffscreen = { __offscreen: true };
  const fakeCanvas = {
    width: 400,
    height: 300,
    clientWidth: 400,
    clientHeight: 300,
    style: { width: '400px', height: '300px', cursor: 'default' },
    transferControlToOffscreen() { return fakeOffscreen; },
  };
  let rwInit = null, rwTerminated = false;
  let vmInit = null, vmInitTransfer = null, vmResize = null, vmTerminated2 = false;
  const handle = await PharoEmbed.startWorker({
    manifest: { build: 't2', image: 'Pharo.image', files: [], st: [], libraries: [] },
    manifestUrl: null,
    wasmModule: {},
    canvas: fakeCanvas,
    displayMode: 'worker',
    channel: false,
    PharoChannel,
    createRenderWorker() {
      const rw = {
        onmessage: null,
        onerror: null,
        postMessage(m, xfer) {
          rwInit = { m, xfer };
          setImmediate(() => rw.onmessage && rw.onmessage({ data: { type: 'ready' } }));
        },
        terminate() { rwTerminated = true; },
      };
      return rw;
    },
    createWorker() {
      const w = {
        onmessage: null,
        onerror: null,
        postMessage(m, xfer) {
          if (m.type === 'init') {
            vmInit = m;
            vmInitTransfer = xfer;
            setImmediate(() => w.onmessage && w.onmessage({ data: { type: 'ready', world: true } }));
          } else if (m.type === 'display' && m.kind === 'resize') {
            vmResize = m;
          }
        },
        terminate() { vmTerminated2 = true; },
      };
      return w;
    },
  });

  assert.equal(handle.isWorker, true);
  assert.equal(handle.displayMode, 'worker');
  assert.equal(rwInit.m.type, 'init');
  assert.equal(rwInit.m.canvas, fakeOffscreen);
  assert.ok(rwInit.m.port, 'drawing worker received port2');
  assert.equal(vmInit.display.mode, 'detached');
  assert.ok(vmInit.display.port, 'VM worker received port1');
  assert.equal(vmInitTransfer[0], vmInit.display.port);
  assert.deepEqual(
    { width: vmResize.width, height: vmResize.height },
    { width: 400, height: 300 }
  );

  // Close the fake MessagePorts created for the mock test and dispose
  rwInit.m.port.close();
  vmInit.display.port.close();
  handle.dispose();
  assert.equal(rwTerminated, true, 'drawing worker terminated on dispose');
  assert.equal(vmTerminated2, true, 'VM worker terminated on dispose');
});

await check('PharoEmbed.startWorker: displayPort precedence, conflict validation, and port cleanup on createWorker failure', async () => {
  // displayPort with canvas defaults displayMode to 'detached' (not silently ignored)
  const ch1 = new MessageChannel();
  let capturedInit = null, capturedXfer = null;
  const fakeCanvas = {
    width: 300, height: 200, clientWidth: 300, clientHeight: 200,
    style: { width: '300px', height: '200px', cursor: 'default' },
  };
  const h = await PharoEmbed.startWorker({
    manifest: { build: 't3', image: 'Pharo.image', files: [], st: [], libraries: [] },
    manifestUrl: null,
    wasmModule: {},
    canvas: fakeCanvas,
    displayPort: ch1.port1,
    channel: false,
    PharoChannel,
    createWorker() {
      const w = {
        onmessage: null, onerror: null,
        postMessage(m, xfer) {
          if (m.type === 'init') {
            capturedInit = m;
            capturedXfer = xfer;
            setImmediate(() => w.onmessage && w.onmessage({ data: { type: 'ready', world: true } }));
          }
        },
        terminate() {},
      };
      return w;
    },
  });
  assert.equal(h.displayMode, 'detached');
  assert.equal(capturedInit.display.port, ch1.port1);
  assert.equal(capturedXfer[0], ch1.port1);
  h.dispose();
  ch1.port1.close();
  ch1.port2.close();

  // Conflicting displayPort + displayMode: 'main' rejects cleanly
  const ch2 = new MessageChannel();
  await assert.rejects(
    () => PharoEmbed.startWorker({
      canvas: fakeCanvas,
      displayMode: 'main',
      displayPort: ch2.port1,
      PharoChannel,
    }),
    /displayPort/
  );
  ch2.port1.close();
  ch2.port2.close();

  // If createWorker throws in displayMode: 'worker', renderWorker is terminated and port1 is closed
  let rwTerminatedOnFail = false;
  let rwPort2 = null;
  const fakeCanvas2 = {
    width: 300, height: 200, clientWidth: 300, clientHeight: 200,
    style: { width: '300px', height: '200px', cursor: 'default' },
    transferControlToOffscreen() { return { __offscreen: true }; },
  };
  await assert.rejects(
    () => PharoEmbed.startWorker({
      manifest: { build: 't4', image: 'Pharo.image', files: [], st: [], libraries: [] },
      manifestUrl: null,
      wasmModule: {},
      canvas: fakeCanvas2,
      displayMode: 'worker',
      PharoChannel,
      createRenderWorker() {
        const rw = {
          onmessage: null, onerror: null,
          postMessage(m) {
            rwPort2 = m.port;
            setImmediate(() => rw.onmessage && rw.onmessage({ data: { type: 'ready' } }));
          },
          terminate() { rwTerminatedOnFail = true; },
        };
        return rw;
      },
      createWorker() { throw new Error('simulated worker spawn failure'); },
    }),
    /simulated worker spawn failure/
  );
  assert.equal(rwTerminatedOnFail, true, 'renderWorker terminated when VM worker spawn fails');
  if (rwPort2) rwPort2.close();
});

await check('PharoEmbed.startWorker: state() reports PharoVMDriver.EXITED (3) on crash, onerror, and stop without PharoVMDriver global', async () => {
  assert.equal(PharoVMDriver.EXITED, 3);
  assert.notEqual(PharoVMDriver.EXITED, PharoVMDriver.SLEEPING);

  // 1. Crash message after ready -> state() === 3
  let mockW = null;
  let crashSeen = null;
  const hCrash = await PharoEmbed.startWorker({
    manifest: { build: 's1', image: 'Pharo.image', files: [], st: [], libraries: [] },
    manifestUrl: null,
    wasmModule: {},
    channel: false,
    PharoChannel,
    onCrash(msg) { crashSeen = msg; },
    createWorker() {
      mockW = {
        onmessage: null, onerror: null,
        postMessage(m) {
          if (m.type === 'init') setImmediate(() => mockW.onmessage && mockW.onmessage({ data: { type: 'ready' } }));
        },
        terminate() {},
      };
      return mockW;
    },
  });
  assert.equal(hCrash.state(), PharoVMDriver.RUNNING);
  mockW.onmessage({ data: { type: 'state', state: PharoVMDriver.SLEEPING } });
  assert.equal(hCrash.state(), PharoVMDriver.SLEEPING);
  mockW.onmessage({ data: { type: 'crash', message: 'boom', stack: '', stacks: '' } });
  assert.equal(crashSeen, 'boom');
  assert.equal(hCrash.isRunning, false);
  assert.equal(hCrash.state(), PharoVMDriver.EXITED, 'state() must be EXITED (3) after crash, not SLEEPING (4)');
  hCrash.dispose();

  // 2. Worker onerror after ready -> state() === 3
  let mockW2 = null;
  let errSeen = null;
  const hErr = await PharoEmbed.startWorker({
    manifest: { build: 's2', image: 'Pharo.image', files: [], st: [], libraries: [] },
    manifestUrl: null,
    wasmModule: {},
    channel: false,
    PharoChannel,
    onCrash(msg) { errSeen = msg; },
    createWorker() {
      mockW2 = {
        onmessage: null, onerror: null,
        postMessage(m) {
          if (m.type === 'init') setImmediate(() => mockW2.onmessage && mockW2.onmessage({ data: { type: 'ready' } }));
        },
        terminate() {},
      };
      return mockW2;
    },
  });
  mockW2.onerror({ message: 'worker crashed hard' });
  assert.equal(errSeen, 'worker crashed hard');
  assert.equal(hErr.state(), PharoVMDriver.EXITED, 'state() must be EXITED (3) after worker.onerror');
  hErr.dispose();
});

// ---------------------------------------------------------------------------
// 3. Real VM in Worker Thread integration tests (pharo-web.wasm + vm-worker.js)
// ---------------------------------------------------------------------------

const manifestPath = path.join(webDir, 'manifest.json');
const hasRealWeb = fs.existsSync(manifestPath)
  && fs.existsSync(path.join(webDir, 'pharo-web.js'))
  && fs.existsSync(path.join(webDir, 'pharo-web.wasm'))
  && fs.existsSync(path.join(webDir, 'st', 'web-channel.st'));

if (hasRealWeb) {
  const manifest = JSON.parse(fs.readFileSync(manifestPath, 'utf8'));
  const wasmModule = await WebAssembly.compile(fs.readFileSync(path.join(webDir, 'pharo-web.wasm')));
  const memory = PharoStorage.memory();
  const shim = await WorkerShim.start(webDir, { memory });

  // Override vm-worker.js and display-worker.js in the shim with our working-copy sources
  // so the real worker_threads Worker executes the exact code under test.
  const workerOverrides = {
    'vm-worker.js': path.join(srcdir, 'packaging/emscripten/web/vm-worker.js'),
    'display-worker.js': path.join(srcdir, 'packaging/emscripten/web/display-worker.js'),
    'vm-driver.js': path.join(srcdir, 'packaging/emscripten/web/vm-driver.js'),
    'channel-client.js': path.join(srcdir, 'packaging/emscripten/web/channel-client.js'),
    'catalog.js': path.join(srcdir, 'packaging/emscripten/web/catalog.js'),
    'vm-storage.js': path.join(srcdir, 'packaging/emscripten/web/vm-storage.js'),
  };

  function makeWorkerFactory() {
    const ww = shim.webWorker({ overrides: workerOverrides });
    return { ww, site: ww.site };
  }

  try {
    await check('real worker VM (headless): boot, channel eval, extra files/env, async FS, stdout >1 MiB ack, and cooperative interrupt', async () => {
      const { ww, site } = makeWorkerFactory();
      let stdoutChars = 0;
      const vm = await PharoEmbed.startWorker({
        manifestUrl: site.url + 'manifest.json',
        wasmModule,
        sliceMs: 10,
        files: [{ path: '/pharo/init-note.txt', data: 'hello-from-embed' }],
        env: { PHARO_EMBED_TEST: 'worker-42' },
        PharoChannel,
        PharoDisplay,
        createWorker: () => ww,
        onOutput(fd, text) {
          if (fd === 1 && text) stdoutChars += text.length;
        },
      });
      try {
        await vm.whenOpen(60000);
        assert.equal(vm.isWorker, true);
        assert.equal(vm.isRunning, true);
        assert.equal(vm.isOpen, true);
        assert.equal(vm.bridge, null);
        assert.equal(vm.mode, 'headless');

        assert.equal(await vm.call('eval', '3 + 4'), 7);
        assert.deepEqual(await vm.call('ping', { ok: true, n: 9 }), { ok: true, n: 9 });

        // Extra init file and env var must be visible inside the worker VM
        assert.equal(await vm.call('eval', "'/pharo/init-note.txt' asFileReference contents"), 'hello-from-embed');
        assert.equal(await vm.call('eval', "OSEnvironment current at: 'PHARO_EMBED_TEST'"), 'worker-42');

        // Runtime sliceMs update
        vm.setSliceMs(15);
        assert.equal(vm.sliceMs, 15);

        // Async MEMFS helpers
        await vm.mkdir('/pharo/testdir');
        await vm.writeFile('/pharo/testdir/a.txt', 'abc123');
        const readBack = new TextDecoder().decode(await vm.readFile('/pharo/testdir/a.txt'));
        assert.equal(readBack, 'abc123');
        const st = await vm.stat('/pharo/testdir/a.txt');
        assert.equal(st.size, 6);
        const entries = await vm.listDir('/pharo/testdir');
        assert.deepEqual(entries, ['a.txt']);
        // vm.fs with ArrayBuffer must not silently neuter caller's buffer
        const callerBuf = new TextEncoder().encode('keep-me').buffer;
        await vm.fs('writeFile', '/pharo/testdir/buf.txt', { data: callerBuf });
        assert.equal(callerBuf.byteLength, 7, 'caller ArrayBuffer must remain intact');
        assert.equal(new TextDecoder().decode(await vm.readFile('/pharo/testdir/buf.txt')), 'keep-me');
        await vm.remove('/pharo/testdir/buf.txt');
        await vm.remove('/pharo/testdir/a.txt');
        await vm.remove('/pharo/testdir');

        // Output backpressure ack test: emit > 1.2 MiB on stdout; VM must not stall
        const printed = await vm.call('eval', `
          | chunk |
          chunk := String new: 65536 withAll: $x.
          20 timesRepeat: [ Stdio stdout nextPutAll: chunk ].
          Stdio stdout flush.
          20 * 65536
        `, { timeoutMs: 30000 });
        assert.equal(printed, 20 * 65536);
        assert.ok(stdoutChars >= 1024 * 1024, 'received >1 MiB stdout without stalling: ' + stdoutChars);

        // Cooperative interrupt of a busy REPL loop while worker stays alive
        vm.feed('[ true ] whileTrue: [ 1 + 1 ]\n');
        await new Promise(r => setTimeout(r, 150));
        assert.equal(vm.interrupt(), true);
        await new Promise(r => setTimeout(r, 150));
        assert.equal(await vm.call('eval', '6 * 7', { timeoutMs: 15000 }), 42);
      } finally {
        vm.dispose();
      }
    });

    await check('real worker VM: forceful stop() terminates endless loop, rejects pending call, fires onStop, and allows reopen', async () => {
      const { ww, site } = makeWorkerFactory();
      let stopCount = 0;
      const vm = await PharoEmbed.startWorker({
        manifestUrl: site.url + 'manifest.json',
        wasmModule,
        PharoChannel,
        createWorker: () => ww,
        onStop() { stopCount++; },
      });
      await vm.whenOpen(60000);

      const stuckCall = vm.call('eval', '[ true ] whileTrue: [ 1 + 1 ]');
      await new Promise(r => setTimeout(r, 100));
      vm.stop();

      await assert.rejects(() => stuckCall, err => err && err.name === 'VMExitedError');
      assert.equal(stopCount, 1);
      assert.equal(vm.isRunning, false);
      assert.equal(vm.stopped, true);
      assert.equal(PharoVMDriver.EXITED, 3, 'PharoVMDriver.EXITED must be 3');
      assert.equal(vm.state(), PharoVMDriver.EXITED, 'state() must be PharoVMDriver.EXITED (3) after stop()');
      vm.dispose();

      // Reopen a fresh worker VM cleanly and verify normal exit leaves stopped === false
      const { ww: ww2, site: site2 } = makeWorkerFactory();
      let exitRes;
      const exitP = new Promise(r => { exitRes = r; });
      const vm2 = await PharoEmbed.startWorker({
        manifestUrl: site2.url + 'manifest.json',
        wasmModule,
        PharoChannel,
        createWorker: () => ww2,
        onExit(code) { exitRes(code); },
      });
      try {
        await vm2.whenOpen(60000);
        assert.equal(await vm2.call('eval', '100 + 23'), 123);
        vm2.call('eval', 'Smalltalk snapshot: false andQuit: true').catch(() => {});
        const code = await withTimeout(exitP, 15000, 'timed out waiting for normal VM exit');
        assert.equal(code, 0);
        assert.equal(vm2.exitedCode, 0);
        assert.equal(vm2.state(), PharoVMDriver.EXITED, 'state() must be PharoVMDriver.EXITED (3) after normal exit');
        assert.equal(vm2.stopped, false);
      } finally {
        vm2.dispose();
      }
      assert.equal(vm2.stopped, false, 'dispose() after normal exit must not mark stopped === true');
    });

    await check('real worker VM: custom image { image } with manifestUrl: null boots without a manifest', async () => {
      const defEntry = (manifest.images && (manifest.images.find(e => e.default) || manifest.images[0])) || { files: manifest.files };
      const imgFile = defEntry.files.find(f => f.path.endsWith('.image'));
      const rawGz = fs.readFileSync(path.join(webDir, imgFile.url));
      const imgBytes = rawGz[0] === 0x1f && rawGz[1] === 0x8b ? zlib.gunzipSync(rawGz) : rawGz;
      const replSt = fs.readFileSync(path.join(webDir, 'st/web-repl.st'));
      const chanSt = fs.readFileSync(path.join(webDir, 'st/web-channel.st'));
      const { ww } = makeWorkerFactory();
      const vm = await PharoEmbed.startWorker({
        image: { name: 'custom-worker-test', image: new Uint8Array(imgBytes) },
        manifestUrl: null,
        wasmModule,
        files: [
          { path: '/pharo/st/web-repl.st', data: new Uint8Array(replSt) },
          { path: '/pharo/st/web-channel.st', data: new Uint8Array(chanSt) },
        ],
        PharoChannel,
        createWorker: () => ww,
      });
      try {
        await vm.whenOpen(60000);
        assert.equal(await vm.call('eval', '19 + 23'), 42);
      } finally {
        vm.dispose();
      }
    });

    if (manifest.world) {
      await check('real worker VM (detached World -> main-thread renderer): paints real Pharo World pixels, handles resize and channel eval', async () => {
        const { ww, site } = makeWorkerFactory();
        const frames = [];
        let firstFrameResolve = null;
        const firstFrame = new Promise(r => { firstFrameResolve = r; });

        const vm = await PharoEmbed.startWorker({
          manifestUrl: site.url + 'manifest.json',
          wasmModule,
          mode: 'world',
          displayMode: 'detached',
          width: 640,
          height: 480,
          PharoChannel,
          PharoDisplay,
          createWorker: () => ww,
          onFrame(m) {
            frames.push({ width: m.width, height: m.height, full: m.full, patches: m.patches ? m.patches.length : 0 });
            if (firstFrameResolve) { const r = firstFrameResolve; firstFrameResolve = null; r(); }
          },
        });
        try {
          await vm.whenOpen(60000);
          await withTimeout(firstFrame, 30000, 'timed out waiting for first detached World frame');
          assert.equal(vm.mode, 'world');
          assert.equal(vm.displayMode, 'detached');
          assert.ok(vm.stats.frames >= 1);
          assert.ok(vm.display && vm.display.frame, 'memory framebuffer renderer active');
          const fb = vm.display.frame;
          assert.equal(fb.width, 640);
          assert.equal(fb.height, 480);

          // Sample pixels to verify a real non-uniform Pharo World was rendered
          const colors = new Set();
          for (let i = 0; i < fb.data.length; i += 400) {
            colors.add((fb.data[i] << 16) | (fb.data[i + 1] << 8) | fb.data[i + 2]);
          }
          assert.ok(colors.size >= 3, 'expected >= 3 distinct RGB colors in World framebuffer, got ' + colors.size);

          // Resize and verify a new full frame arrives at the new dimensions
          vm.resize(500, 360, 1);
          const t0 = Date.now();
          while (vm.display.frame.width !== 500 || vm.display.frame.height !== 360) {
            if (Date.now() - t0 > 15000) throw new Error('timed out waiting for resized 500x360 frame');
            await new Promise(r => setTimeout(r, 50));
          }
          assert.equal(vm.display.frame.width, 500);
          assert.equal(vm.display.frame.height, 360);

          // Command channel works alongside live detached World
          assert.equal(await vm.call('eval', 'World extent x asInteger'), 500);
        } finally {
          vm.dispose();
        }
      });

      await check('real worker VM (3-thread detached World via MessagePort): streams pixels directly to drawing port while controller gets lightweight metadata', async () => {
        const { ww, site } = makeWorkerFactory();
        const ch = new MessageChannel();
        const drawingRenderer = PharoDisplay.createRenderer(null);
        const ctrlFrames = [];
        let portFrameResolve = null;
        const portFrameReady = new Promise(r => { portFrameResolve = r; });

        ch.port2.onmessage = ({ data }) => {
          if (data && data.kind === 'frame') {
            drawingRenderer.apply(data);
            if (portFrameResolve) { const r = portFrameResolve; portFrameResolve = null; r(); }
          }
        };

        const vm = await PharoEmbed.startWorker({
          manifestUrl: site.url + 'manifest.json',
          wasmModule,
          mode: 'world',
          displayPort: ch.port1,
          width: 480,
          height: 320,
          PharoChannel,
          createWorker: () => ww,
          onFrame(m) { ctrlFrames.push(m); },
        });
        try {
          await vm.whenOpen(60000);
          await withTimeout(portFrameReady, 30000, 'timed out waiting for MessagePort frame');
          assert.equal(vm.displayMode, 'detached');
          assert.equal(drawingRenderer.width, 480);
          assert.equal(drawingRenderer.height, 320);

          const colors = new Set();
          const data = drawingRenderer.frame.data;
          for (let i = 0; i < data.length; i += 400) {
            colors.add((data[i] << 16) | (data[i + 1] << 8) | data[i + 2]);
          }
          assert.ok(colors.size >= 3, 'expected >= 3 distinct RGB colors on drawing port, got ' + colors.size);
          assert.ok(ctrlFrames.length >= 1, 'controller received frame notification');
          assert.equal(ctrlFrames[0].detached, true);
          assert.equal(ctrlFrames[0].pixels, undefined, 'controller notification must not carry pixels');
        } finally {
          ch.port2.close();
          vm.dispose();
        }
      });

      await check('real 3-thread pipeline: vm-worker.js <-> real display-renderer-worker.js in two separate worker_threads', async () => {
        const { ww, site } = makeWorkerFactory();
        const webSrcDir = path.join(srcdir, 'packaging/emscripten/web');
        const renderPrelude = `
          'use strict';
          const { parentPort, workerData } = require('worker_threads');
          const fs = require('fs'), path = require('path'), vm = require('vm');
          globalThis.self = globalThis;
          self.location = new URL('http://127.0.0.1/display-renderer-worker.js');
          delete globalThis.module;
          delete globalThis.exports;
          globalThis.onmessage = null;
          globalThis.postMessage = (m, xfer) => parentPort.postMessage(m, xfer);
          globalThis.importScripts = (...files) => files.forEach(p => {
            const name = p.split('?')[0];
            const file = path.join(workerData.dir, name);
            vm.runInThisContext(fs.readFileSync(file, 'utf8'), { filename: file });
          });
          let fb = null, paints = 0;
          const makeMockOffscreen = () => ({
            _w: 0, _h: 0,
            get width() { return this._w; },
            set width(v) { this._w = v; if (this._w > 0 && this._h > 0) fb = new Uint8ClampedArray(this._w * this._h * 4); },
            get height() { return this._h; },
            set height(v) { this._h = v; if (this._w > 0 && this._h > 0) fb = new Uint8ClampedArray(this._w * this._h * 4); },
            getContext() {
              return {
                putImageData(img, x, y) {
                  paints++;
                  const stride = this._w * 4;
                  const rowBytes = img.width * 4;
                  for (let row = 0; row < img.height; row++) {
                    const srcOff = row * rowBytes;
                    fb.set(img.data.subarray(srcOff, srcOff + rowBytes), (y + row) * stride + x * 4);
                  }
                },
              };
            },
          });
          importScripts('display-renderer-worker.js');
          const realOnMessage = globalThis.onmessage;
          let offscreen = null;
          parentPort.on('message', m => {
            if (m && m.type === 'snapshot') {
              const colors = new Set();
              if (fb) {
                for (let i = 0; i < fb.length; i += 400) {
                  colors.add((fb[i] << 16) | (fb[i + 1] << 8) | fb[i + 2]);
                }
              }
              parentPort.postMessage({ type: 'snapshot', paints, width: offscreen ? offscreen.width : 0, height: offscreen ? offscreen.height : 0, distinctColors: colors.size });
              return;
            }
            if (m && m.type === 'init') {
              offscreen = makeMockOffscreen();
              realOnMessage({ data: { type: 'init', canvas: offscreen, port: m.port } });
              return;
            }
            realOnMessage({ data: m });
          });
        `;

        let renderNodeWorker = null;
        let snapshotResolve = null;
        const fakeCanvas = {
          width: 480,
          height: 320,
          clientWidth: 480,
          clientHeight: 320,
          style: { width: '480px', height: '320px', cursor: 'default' },
          transferControlToOffscreen() { return { marker: 'offscreen' }; },
        };
        let firstCtrlFrame = null;
        const firstFrameP = new Promise(r => { firstCtrlFrame = r; });

        const vm = await PharoEmbed.startWorker({
          manifestUrl: site.url + 'manifest.json',
          wasmModule,
          mode: 'world',
          canvas: fakeCanvas,
          displayMode: 'worker',
          PharoChannel,
          createWorker: () => ww,
          createRenderWorker() {
            renderNodeWorker = new NodeWorker(renderPrelude, { eval: true, workerData: { dir: webSrcDir } });
            const wrapper = {
              onmessage: null,
              onerror: null,
              postMessage(m, xfer) {
                // Only transfer MessagePorts in Node worker_threads (plain mock offscreen is cloned)
                const nodeXfer = (xfer || []).filter(x => x && typeof x.postMessage === 'function');
                renderNodeWorker.postMessage(m, nodeXfer);
              },
              terminate() { renderNodeWorker.terminate(); },
            };
            renderNodeWorker.on('message', d => {
              if (d && d.type === 'snapshot' && snapshotResolve) {
                const r = snapshotResolve; snapshotResolve = null; r(d);
                return;
              }
              if (wrapper.onmessage) wrapper.onmessage({ data: d });
            });
            renderNodeWorker.on('error', e => { if (wrapper.onerror) wrapper.onerror(e); });
            return wrapper;
          },
          onFrame(m) {
            if (firstCtrlFrame) { const r = firstCtrlFrame; firstCtrlFrame = null; r(m); }
          },
        });
        try {
          await vm.whenOpen(60000);
          const ctrlMsg = await withTimeout(firstFrameP, 30000, 'timed out waiting for 3-thread frame');
          assert.equal(ctrlMsg.detached, true);
          assert.equal(ctrlMsg.pixels, undefined);

          // Wait briefly for the port message to be painted in display-renderer-worker.js, then query snapshot
          let snap = null;
          const deadline = Date.now() + 10000;
          while (Date.now() < deadline) {
            snap = await new Promise(r => {
              snapshotResolve = r;
              renderNodeWorker.postMessage({ type: 'snapshot' });
            });
            if (snap.paints >= 1 && snap.distinctColors >= 3) break;
            await new Promise(r => setTimeout(r, 50));
          }
          assert.ok(snap.paints >= 1, 'display-renderer-worker painted >= 1 frame: ' + JSON.stringify(snap));
          assert.equal(snap.width, 480);
          assert.equal(snap.height, 320);
          assert.ok(snap.distinctColors >= 3, 'real Pharo World colors painted in dedicated drawing worker: ' + JSON.stringify(snap));
        } finally {
          vm.dispose();
        }
      });
    } else {
      console.log('skip - real detached World tests (manifest.world is false)');
    }
  } finally {
    await shim.close();
  }
} else {
  console.log('skip - real worker VM tests (no up-to-date build-wasm/web with st/web-channel.st at ' + webDir + ')');
}

console.log(`\nworker-embed.test.mjs: ${passed} passed, ${failed} failed`);
if (failed) process.exit(1);
