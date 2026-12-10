// pharo-embed.js - embed the WebAssembly Pharo VM as a library (main thread or
// Web Worker detached from the drawing thread)
//
// UMD: a CommonJS module in node (unit tests), the global PharoEmbed on a page.
//
//   // 1) Worker thread detached from the drawing thread (non-blocking):
//   const vm = await PharoEmbed.start({
//     worker: true,                   // run VM in a Web Worker (or PharoEmbed.startWorker)
//     manifestUrl: 'manifest.json',   // or manifest, or image: {image, changes, sources}
//     image: 'p12',                   // optional catalog id, or {image, changes, sources}
//     canvas,                         // or container: drawing stays detached on main thread!
//     displayMode: 'main',            // 'main' (default) | 'worker' | 'offscreen' | 'detached'
//     displayPort,                    // optional MessagePort for a custom drawing thread
//     sliceMs: 20,                    // worker slice length in ms (default 20)
//     signal,                         // optional AbortSignal to cancel startup
//     files: [],                      // extra MEMFS files {path, data, mode?, mtime?}
//   });
//   await vm.whenOpen(30000);
//   const answer = await vm.call('eval', '3 + 4');
//   vm.stop();                        // terminates the VM worker (and drawing worker)
//   vm.dispose();                     // tear down listeners and DOM resources
//
//   // 2) Main-thread embedding (experimental, enables synchronous JS/DOM bridge):
//   const vmMain = await PharoEmbed.start({
//     manifestUrl: 'manifest.json',
//     canvas,                         // or container (renders world directly in page)
//     sliceMs: 6,                     // short slices to keep the page responsive (default 6)
//     bridge: true,                   // opt-in (default false): synchronous JS/DOM bridge
//   });
//
// Unlike vm-worker.js (the default for Console, World and Notebook), PharoEmbed
// runs pharo-web.wasm on the browser's main thread through PharoVMDriver
// (vm-driver.js).  This enables synchronous JavaScript/DOM access (WebJS, M3+)
// and direct 2D canvas rendering without OffscreenCanvas transfer (M2).
//
// Honest limits of main-thread execution:
//   - A full GC, an image load/save, or a long C primitive that does not yield
//     will block the browser tab for its duration.
//   - There is no worker thread to terminate forcefully: stop() is cooperative
//     (it halts scheduling between slices, or cuts the current slice short at
//     the next event check when called inside a slice).
//   - Worker-only browser APIs (synchronous OPFS access handles, importScripts)
//     are unavailable on the main thread.
//   - Network fetches from the image are asynchronous (WebFetchPlugin /
//     WebSocketPlugin); synchronous XMLHttpRequest (used by libgit2 smart HTTP
//     in workers) blocks the main thread and is discouraged by browsers.

(function (root, factory) {
  if (typeof module === 'object' && module.exports) module.exports = factory(root);
  else root.PharoEmbed = factory(root);
})(typeof self !== 'undefined' ? self : (typeof globalThis !== 'undefined' ? globalThis : this), function (root) {
  'use strict';

  const DEFAULT_SLICE_MS = 6;
  const DEFAULT_WORKER_SLICE_MS = 20;
  const DEFAULT_FRAME_BUDGET_MS = 10;
  const VALID_DISPLAY_MODES = new Set(['main', 'worker', 'offscreen', 'detached']);
  const DIR = '/pharo';
  const HOME = DIR + '/home';
  const EMPTY_CHANGES = new TextEncoder().encode('"VERSION:1.0"!\n');

  // Cache compiled WebAssembly.Module per URL across reopens on the same page
  const wasmCache = new Map();
  // Cache dynamically loaded scripts per URL
  const scriptCache = new Map();
  // Cache PharoWebJS host service per resolved script URL (keyed by build id / path)
  const webJSCache = new Map();

  function getDriverLib(o) {
    if (o && o.PharoVMDriver) return o.PharoVMDriver;
    if (root && root.PharoVMDriver) return root.PharoVMDriver;
    if (typeof require === 'function') return require('./vm-driver.js');
    throw new Error('PharoEmbed: PharoVMDriver (vm-driver.js) is not loaded');
  }

  function getChannelLib(o) {
    if (o && o.PharoChannel) return o.PharoChannel;
    if (root && root.PharoChannel) return root.PharoChannel;
    if (typeof require === 'function') return require('./channel-client.js');
    throw new Error('PharoEmbed: PharoChannel (channel-client.js) is not loaded');
  }

  function getCatalogLib(o) {
    if (o && o.PharoCatalog) return o.PharoCatalog;
    if (root && root.PharoCatalog) return root.PharoCatalog;
    if (typeof require === 'function') {
      try { return require('./catalog.js'); } catch (e) { return null; }
    }
    return null;
  }

  function getDisplayLib(o) {
    if (o && o.PharoDisplay) return o.PharoDisplay;
    if (root && root.PharoDisplay) return root.PharoDisplay;
    if (typeof require === 'function') {
      try { return require('./display-worker.js'); } catch (e) { return null; }
    }
    return null;
  }

  function getKeymapLib(o) {
    if (o && o.PharoKeymap) return o.PharoKeymap;
    if (root && root.PharoKeymap) return root.PharoKeymap;
    if (typeof require === 'function') {
      try { return require('./keymap.js'); } catch (e) { return null; }
    }
    return null;
  }

  function resolveUrl(rel, base) {
    if (!rel) return base || '';
    const href = (typeof location !== 'undefined' && location.href) ? location.href : '';
    if (/^(https?:|blob:|data:)/i.test(rel)) return rel;
    if (rel.startsWith('/')) {
      if (href) {
        try { return new URL(rel, href).href; } catch (e) { /* relative */ }
      }
      return rel;
    }
    if (base) {
      let absBase = base;
      if (href && !/^(https?:|blob:|data:)/i.test(base)) {
        try { absBase = new URL(base, href).href; } catch (e) { /* relative */ }
      }
      try { return new URL(rel, absBase).href; } catch (e) { /* relative */ }
    }
    if (href) {
      try { return new URL(rel, href).href; } catch (e) { /* relative */ }
    }
    return rel;
  }

  function dirOf(url) {
    if (!url) return '';
    const q = url.indexOf('?');
    const clean = q >= 0 ? url.slice(0, q) : url;
    const slash = clean.lastIndexOf('/');
    return slash >= 0 ? clean.slice(0, slash + 1) : '';
  }

  function withQuery(url, q) {
    if (!q) return url;
    return url + (url.indexOf('?') >= 0 ? '&' : '?') + q;
  }

  async function toBytes(data) {
    if (data instanceof Uint8Array) return data;
    if (data instanceof ArrayBuffer) return new Uint8Array(data);
    if (ArrayBuffer.isView(data)) return new Uint8Array(data.buffer, data.byteOffset, data.byteLength);
    if (typeof Blob !== 'undefined' && data instanceof Blob) return new Uint8Array(await data.arrayBuffer());
    if (typeof data === 'string') return new TextEncoder().encode(data);
    return new Uint8Array(0);
  }

  function abortError() {
    const e = new Error('PharoEmbed: start aborted');
    e.name = 'AbortError';
    return e;
  }

  function checkAborted(signal) {
    if (signal && signal.aborted) throw abortError();
  }

  function raceAbort(promise, signal) {
    if (!signal) return promise;
    if (signal.aborted) {
      promise.catch(() => {});
      return Promise.reject(abortError());
    }
    return new Promise((resolve, reject) => {
      const onAbort = () => {
        promise.catch(() => {});
        reject(abortError());
      };
      signal.addEventListener('abort', onAbort, { once: true });
      promise.then(
        v => { signal.removeEventListener('abort', onAbort); resolve(v); },
        e => { signal.removeEventListener('abort', onAbort); reject(e); }
      );
    });
  }

  // Fetch a file (optionally gzipped) and inflate with DecompressionStream if
  // its magic bytes are gzip's 1f 8b (a server sending Content-Encoding: gzip
  // has the browser inflate it already).
  async function fetchInflated(url, expectedSize, onBytes, signal) {
    const res = await raceAbort(fetch(url), signal);
    if (!res.ok) throw new Error('PharoEmbed: failed to fetch ' + url + ' (HTTP ' + res.status + ')');
    const raw = new Uint8Array(await raceAbort(res.arrayBuffer(), signal));
    checkAborted(signal);
    if (raw.length >= 2 && raw[0] === 0x1f && raw[1] === 0x8b) {
      if (typeof DecompressionStream === 'undefined') {
        throw new Error('PharoEmbed: this browser lacks DecompressionStream to inflate ' + url);
      }
      const stream = new Blob([raw]).stream().pipeThrough(new DecompressionStream('gzip'));
      const reader = stream.getReader();
      const chunks = [];
      let total = 0;
      try {
        for (;;) {
          const { done, value } = await raceAbort(reader.read(), signal);
          if (done) break;
          chunks.push(value);
          total += value.length;
          if (onBytes) onBytes(value.length);
        }
      } catch (e) {
        reader.cancel().catch(() => {});
        throw e;
      }
      const out = new Uint8Array(total);
      let at = 0;
      for (const c of chunks) { out.set(c, at); at += c.length; }
      return out;
    }
    if (onBytes) onBytes(raw.length);
    return raw;
  }

  async function fetchText(url, signal) {
    const res = await raceAbort(fetch(url), signal);
    if (!res.ok) throw new Error('PharoEmbed: failed to fetch ' + url + ' (HTTP ' + res.status + ')');
    return new Uint8Array(await raceAbort(res.arrayBuffer(), signal));
  }

  function loadScript(url) {
    if (scriptCache.has(url)) return scriptCache.get(url);
    if (typeof document === 'undefined') {
      return Promise.reject(new Error('PharoEmbed: createPharoVM is not loaded and document is unavailable'));
    }
    const p = new Promise((resolve, reject) => {
      const s = document.createElement('script');
      s.src = url;
      s.async = true;
      s.onload = () => resolve();
      s.onerror = () => {
        scriptCache.delete(url);
        reject(new Error('PharoEmbed: failed to load script ' + url));
      };
      (document.head || document.documentElement).appendChild(s);
    });
    scriptCache.set(url, p);
    return p;
  }

  function compileWasm(url) {
    if (wasmCache.has(url)) return wasmCache.get(url);
    const p = (async () => {
      if (typeof WebAssembly !== 'undefined' && WebAssembly.compileStreaming) {
        try {
          return await WebAssembly.compileStreaming(fetch(url));
        } catch (e) { /* fallback for servers without application/wasm */ }
      }
      const res = await fetch(url);
      if (!res.ok) throw new Error('PharoEmbed: failed to fetch ' + url + ' (HTTP ' + res.status + ')');
      return WebAssembly.compile(await res.arrayBuffer());
    })().catch(e => {
      wasmCache.delete(url);
      throw e;
    });
    wasmCache.set(url, p);
    return p;
  }

  // Main-thread cooperative scheduler:
  // Uses MessageChannel (0 ms macrotask, avoiding nested setTimeout's 4 ms
  // clamp) and yields to requestAnimationFrame once cumulative busy slice time
  // reaches frameBudgetMs so the browser paints smoothly at 60 fps and never
  // hits a >50 ms long task.
  function createMainThreadScheduler(o) {
    const customSchedule = o.schedule;
    const customLater = o.later;
    const customCancel = o.cancel;
    const sliceMs = o.sliceMs > 0 ? Number(o.sliceMs) : DEFAULT_SLICE_MS;
    const frameBudgetMs = o.frameBudgetMs > 0 ? Number(o.frameBudgetMs) : Math.max(sliceMs, DEFAULT_FRAME_BUDGET_MS);
    const yieldToFrame = o.yieldToFrame !== false;
    const now = () => (typeof performance !== 'undefined' ? performance.now() : Date.now());

    let closed = false;
    let burstMs = 0;
    let hiddenBusyMs = 0;
    let pendingJob = null;
    let rafId = 0;
    let rafFallbackTimer = 0;
    let pendingImmediate = null;
    let ch = null;
    const timers = new Set();

    if (!customSchedule && typeof MessageChannel !== 'undefined') {
      ch = new MessageChannel();
      ch.port1.onmessage = () => {
        if (closed) return;
        const j = pendingJob;
        pendingJob = null;
        if (j) runMeasured(j);
      };
    }

    function runMeasured(fn) {
      if (closed) return;
      const t0 = now();
      fn();
      const dt = now() - t0;
      burstMs += dt;
      if (o._onSliceDuration) o._onSliceDuration(dt);
    }

    function cancelFrameYield() {
      if (rafId && typeof cancelAnimationFrame === 'function') cancelAnimationFrame(rafId);
      rafId = 0;
      if (rafFallbackTimer) clearTimeout(rafFallbackTimer);
      rafFallbackTimer = 0;
      if (pendingImmediate && typeof clearImmediate === 'function') clearImmediate(pendingImmediate);
      pendingImmediate = null;
    }

    function schedule(fn) {
      if (closed) return;
      if (customSchedule) {
        customSchedule(() => runMeasured(fn));
        return;
      }
      cancelFrameYield();
      const visible = typeof document === 'undefined' || document.visibilityState !== 'hidden';
      if (visible) hiddenBusyMs = 0;
      if (burstMs >= frameBudgetMs) {
        pendingJob = fn;
        const fire = () => {
          cancelFrameYield();
          if (closed) return;
          burstMs = 0;
          const j = pendingJob;
          pendingJob = null;
          if (j) runMeasured(j);
        };
        if (yieldToFrame && visible && typeof requestAnimationFrame === 'function') {
          rafId = requestAnimationFrame(fire);
          // Fallback in case rAF is paused (occluded window / headless throttling)
          rafFallbackTimer = setTimeout(fire, 32);
        } else if (typeof setImmediate === 'function') {
          // Node: yield once via setImmediate so timers stay fair without setTimeout(0)'s >=1 ms clamp.
          pendingImmediate = setImmediate(fire);
        } else if (!visible && ch && hiddenBusyMs < 1000) {
          // Hidden browser tab: browsers throttle setTimeout to ~1 Hz (or 1/min), so stay on
          // MessageChannel and only yield to setTimeout(0) once per ~1 s of continuous busy work.
          hiddenBusyMs += burstMs;
          burstMs = 0;
          ch.port2.postMessage(0);
        } else {
          hiddenBusyMs = 0;
          rafFallbackTimer = setTimeout(fire, 0);
        }
        return;
      }
      if (ch) {
        pendingJob = fn;
        ch.port2.postMessage(0);
      } else {
        const id = setTimeout(() => {
          timers.delete(id);
          runMeasured(fn);
        }, 0);
        timers.add(id);
      }
    }

    function later(fn, ms) {
      if (closed) return 0;
      cancelFrameYield();
      burstMs = 0;
      hiddenBusyMs = 0;
      if (customLater) return customLater(() => runMeasured(fn), ms);
      const id = setTimeout(() => {
        timers.delete(id);
        runMeasured(fn);
      }, ms);
      timers.add(id);
      return id;
    }

    function cancel(handle) {
      if (customCancel) { customCancel(handle); return; }
      timers.delete(handle);
      clearTimeout(handle);
    }

    function resetBurst() {
      burstMs = 0;
      hiddenBusyMs = 0;
    }

    function close() {
      if (closed) return;
      closed = true;
      pendingJob = null;
      cancelFrameYield();
      for (const id of timers) clearTimeout(id);
      timers.clear();
      if (ch) {
        ch.port1.onmessage = null;
        try { ch.port1.close(); } catch (e) {}
        try { ch.port2.close(); } catch (e) {}
        ch = null;
      }
    }

    return { schedule, later, cancel, resetBurst, close };
  }

  // Page display & input controller (shared between main-thread VM mode and
  // worker VM mode with detached drawing):
  //   - In main-thread mode (transport == null): instantiates PharoDisplay
  //     directly over the page's <canvas> 2D context.
  //   - In worker mode (transport != null): forwards input/resize/clipboard over
  //     transport.send(msg) to the VM worker; when transport.paintOnMain is true,
  //     uses PharoDisplay.createRenderer(canvas) to paint incoming detached RGBA
  //     dirty-rect patches on the main thread (or memory framebuffer if canvas is null).
  function createPageDisplayController(o, stats, transport) {
    const isTransport = !!transport;
    const needDisplayLib = !isTransport || !!transport.paintOnMain;
    const Display = needDisplayLib ? getDisplayLib(o) : null;
    if (needDisplayLib && !Display) throw new Error('PharoEmbed: PharoDisplay (display-worker.js) is not loaded');
    const Keymap = getKeymapLib(o);

    // Event record types matching OSWebDriver (packaging/emscripten/st/OSWindow-Web)
    const MOVE = 1, PRESS = 2, RELEASE = 3, WHEEL = 4, KEY_DOWN = 5, KEY_UP = 6, TEXT = 7, FOCUS = 9;
    const RESIZE_MS = 100, PASTE_MS = 200;
    const NOTCH = 40, LINE = NOTCH / 3, PAGE = 800;
    const BUTTONS = [[1, 1], [2, 2], [4, 3]];

    const container = o.container || null;
    let canvas = o.canvas || null;
    let createdCanvas = false;
    let savedCursor = null, savedTabIndex = undefined;
    let lockedStyleSize = false, savedStyleWidth = '', savedStyleHeight = '';
    let sink = null;
    let drv = null;
    let disposed = false;
    let framed = false;
    let focused = false;
    let staleClipboard = false;
    let moveFrame = 0, moveMods = 0, resizeTimer = 0;
    let pendingPaste = null;
    let sentSize = null;
    let resizeObserver = null;
    let dprQuery = null;
    const ac = typeof AbortController !== 'undefined' ? new AbortController() : null;
    const sig = ac ? { signal: ac.signal } : undefined;
    const pointer = { x: 0, y: 0, buttons: 0 };
    const held = new Map();
    const cursors = new Map();
    const OS = Keymap ? Keymap.platform() : 'other';

    if (!canvas && container && typeof document !== 'undefined') {
      canvas = document.createElement('canvas');
      canvas.setAttribute('aria-label', o.ariaLabel || 'Pharo world');
      canvas.style.display = 'block';
      canvas.style.width = o.width ? o.width + 'px' : '100%';
      canvas.style.height = o.height ? o.height + 'px' : '100%';
      canvas.style.cursor = 'default';
      canvas.tabIndex = -1;
      container.appendChild(canvas);
      createdCanvas = true;
    }

    if (canvas && typeof document !== 'undefined') {
      if (!createdCanvas) {
        savedCursor = canvas.style.cursor;
        if (canvas.tabIndex >= 0) {
          savedTabIndex = canvas.hasAttribute('tabindex') ? canvas.getAttribute('tabindex') : null;
          canvas.tabIndex = -1;
        }
      }
      sink = document.createElement('textarea');
      sink.setAttribute('aria-label', o.ariaLabel || 'Pharo keyboard input');
      sink.setAttribute('autocomplete', 'off');
      sink.setAttribute('autocorrect', 'off');
      sink.setAttribute('autocapitalize', 'off');
      sink.spellcheck = false;
      sink.tabIndex = -1;
      Object.assign(sink.style, {
        position: 'fixed',
        top: '0',
        left: '-9999px',
        width: '1px',
        height: '1px',
        minWidth: '0',
        minHeight: '0',
        maxWidth: '1px',
        maxHeight: '1px',
        opacity: '0',
        margin: '0',
        padding: '0',
        border: '0',
        outline: 'none',
        overflow: 'hidden',
        resize: 'none',
        pointerEvents: 'none',
        boxSizing: 'border-box',
      });
      if (canvas.parentNode) canvas.parentNode.insertBefore(sink, canvas.nextSibling);
      else if (container) container.appendChild(sink);
      else if (document.body) document.body.appendChild(sink);
    }

    const ratio = () => (typeof window !== 'undefined' && window.devicePixelRatio > 0 ? window.devicePixelRatio : 1);
    const measureSize = () => {
      const el = container || canvas;
      const w = o.width || (el && el.clientWidth) || (canvas && canvas.width) || 800;
      const h = o.height || (el && el.clientHeight) || (canvas && canvas.height) || 600;
      return { width: Math.max(1, Math.round(w)), height: Math.max(1, Math.round(h)) };
    };

    function fnv(bytes) {
      let h = 0x811c9dc5;
      for (let i = 0; i < bytes.length; i++) h = Math.imul(h ^ bytes[i], 0x01000193);
      return (h >>> 0).toString(16);
    }

    function applyCursor(m) {
      if (o.onCursor) { o.onCursor(m); return; }
      if (!canvas || typeof document === 'undefined') return;
      const { rgba, width, height, hotX, hotY } = m;
      const bytes = new Uint8Array(rgba);
      const key = width + 'x' + height + '@' + hotX + ',' + hotY + ':' + fnv(bytes);
      let css = cursors.get(key);
      if (!css) {
        let visible = false;
        for (let i = 3; i < bytes.length; i += 4) if (bytes[i]) { visible = true; break; }
        if (!width || !height || width > 128 || height > 128) css = 'default';
        else if (!visible) css = 'none';
        else {
          const c = document.createElement('canvas');
          c.width = width;
          c.height = height;
          c.getContext('2d').putImageData(new ImageData(new Uint8ClampedArray(rgba), width, height), 0, 0);
          css = 'url(' + c.toDataURL('image/png') + ') ' + hotX + ' ' + hotY + ', default';
        }
        if (cursors.size >= 64) cursors.delete(cursors.keys().next().value);
        cursors.set(key, css);
      }
      canvas.style.cursor = css;
    }

    function writeClipboard(text) {
      if (o.onClipboard) { o.onClipboard(text); return; }
      try {
        if (typeof navigator === 'undefined' || !navigator.clipboard || !navigator.clipboard.writeText) {
          staleClipboard = true;
          return;
        }
        navigator.clipboard.writeText(String(text).replace(/\r\n?/g, '\n'))
          .then(() => { staleClipboard = false; }, () => { staleClipboard = true; });
      } catch (e) { staleClipboard = true; }
    }

    function focusSink() {
      if (sink && typeof document !== 'undefined' && document.activeElement !== sink) {
        sink.focus({ preventScroll: true });
      }
    }

    const isAlive = () => !disposed && (isTransport ? transport.isAlive() : (!!drv && !drv.dead));

    // Safely forward a display message to the VM (between slices on main thread,
    // or over postMessage in worker mode)
    function deliver(msg) {
      if (!isAlive()) return;
      if (isTransport) {
        transport.send(msg);
        return;
      }
      if (drv.inSlice) {
        Promise.resolve().then(() => { if (!disposed && drv && !drv.dead) display.handle(msg, drv); });
      } else {
        display.handle(msg, drv);
      }
    }

    const now = () => (typeof performance !== 'undefined' ? performance.now() : Date.now());
    const live = () => isAlive() && framed;

    function sendEvent(rec) {
      if (!isAlive()) return;
      deliver({ kind: 'event', event: rec });
    }

    function record(type, a = 0, c = 0, d = 0, mods = 0) {
      if (!live()) return;
      sendEvent([type, Math.round(now()) | 0, pointer.x, pointer.y, a, mods | (pointer.buttons << 8), c, d]);
    }

    function flushMove() {
      if (!moveFrame) return;
      if (typeof cancelAnimationFrame === 'function') cancelAnimationFrame(moveFrame);
      moveFrame = 0;
      record(MOVE, 0, 0, 0, moveMods);
    }

    function moveTo(x, y, mods) {
      if (x === pointer.x && y === pointer.y) return;
      pointer.x = x;
      pointer.y = y;
      moveMods = mods;
      if (!moveFrame && typeof requestAnimationFrame === 'function') {
        moveFrame = requestAnimationFrame(() => { moveFrame = 0; record(MOVE, 0, 0, 0, moveMods); });
      } else if (!moveFrame) {
        record(MOVE, 0, 0, 0, moveMods);
      }
    }

    function positionOf(e) {
      const r = canvas.getBoundingClientRect();
      return [Math.round(e.clientX - r.left), Math.round(e.clientY - r.top)];
    }

    function onPointer(e) {
      if (!live() || !Keymap) return;
      const [x, y] = positionOf(e), mods = Keymap.modifiers(e, OS), b = Keymap.buttons(e.buttons);
      moveTo(x, y, mods);
      if (b === pointer.buttons) return;
      flushMove();
      for (const [mask, n] of BUTTONS) {
        if ((b & mask) && !(pointer.buttons & mask)) {
          pointer.buttons |= mask;
          record(PRESS, n, 0, 0, mods);
        } else if (!(b & mask) && (pointer.buttons & mask)) {
          pointer.buttons &= ~mask;
          record(RELEASE, n, 0, 0, mods);
        }
      }
    }

    function releaseButtons() {
      flushMove();
      for (const [mask, n] of BUTTONS) {
        if (!(pointer.buttons & mask)) continue;
        pointer.buttons &= ~mask;
        record(RELEASE, n);
      }
    }

    function sendKey(type, k, repeat) {
      record(type, k.sym, k.scan, repeat ? 1 : 0, k.mods);
    }

    function flushPaste(drop) {
      if (!pendingPaste) return;
      const { k, repeat, timer } = pendingPaste;
      pendingPaste = null;
      clearTimeout(timer);
      if (!drop) sendKey(KEY_DOWN, k, repeat);
    }

    function releaseAll(notify) {
      flushPaste(true);
      flushMove();
      for (const k of held.values()) sendKey(KEY_UP, Object.assign({}, k, { mods: 0 }), false);
      held.clear();
      releaseButtons();
      if (notify) record(FOCUS, 0);
    }

    function sendSize(w, h, dpr) {
      if (!isAlive()) return;
      const measured = (w && h) ? { width: Math.max(1, Math.round(w)), height: Math.max(1, Math.round(h)) } : measureSize();
      const r = dpr > 0 ? dpr : ratio();
      const pixelWidth = Math.max(1, Math.round(measured.width * r));
      const pixelHeight = Math.max(1, Math.round(measured.height * r));
      if (sentSize && sentSize.width === measured.width && sentSize.height === measured.height &&
          sentSize.pixelWidth === pixelWidth && sentSize.pixelHeight === pixelHeight) return;
      sentSize = { width: measured.width, height: measured.height, pixelWidth, pixelHeight };
      deliver({ kind: 'resize', width: measured.width, height: measured.height, pixelWidth, pixelHeight });
    }

    const renderer = (isTransport && transport.paintOnMain) ? Display.createRenderer(canvas) : null;

    function onDisplayMessage(m) {
      if (disposed || !m || m.type !== 'display') return;
      switch (m.kind) {
      case 'frame': {
        if (renderer && m.pixels) renderer.apply(m);
        const t = now();
        stats.frames++;
        stats.lastFrameAt = t;
        if (!framed) {
          framed = true;
          stats.firstFrameAt = t;
          stats.firstFrameSize = [m.width, m.height];
          if (sink) sink.tabIndex = 0;
        }
        if (o.onFrame) o.onFrame(m);
        break;
      }
      case 'displayOpen':
      case 'title':
        if (o.onTitle) o.onTitle(m.title);
        break;
      case 'cursor':
        applyCursor(m);
        break;
      case 'clipboardSet':
        writeClipboard(m.text);
        break;
      case 'focus':
        if (o.autoFocus) focusSink();
        break;
      }
    }

    const display = !isTransport ? Display.create({ canvas }, onDisplayMessage) : renderer;

    // Wire scoped DOM input listeners when running in a browser with a canvas
    if (canvas && Keymap && typeof window !== 'undefined') {
      const add = (el, type, fn, opts) => {
        const merged = opts ? Object.assign({}, opts, sig) : sig;
        el.addEventListener(type, fn, merged);
      };
      add(canvas, 'pointerdown', e => {
        e.preventDefault();
        focusSink();
        try { canvas.setPointerCapture(e.pointerId); } catch (_) {}
        onPointer(e);
      });
      add(canvas, 'pointermove', onPointer);
      add(canvas, 'pointerup', onPointer);
      add(canvas, 'pointercancel', () => releaseButtons());
      add(canvas, 'mousedown', e => e.preventDefault());
      add(canvas, 'contextmenu', e => e.preventDefault());
      add(canvas, 'focus', e => {
        if (e.relatedTarget === sink) return;
        focusSink();
      });
      add(canvas, 'blur', e => {
        if (e.relatedTarget === sink || e.relatedTarget === canvas) return;
        releaseAll(focused);
        focused = false;
      });

      let wheelX = 0, wheelY = 0;
      add(canvas, 'wheel', e => {
        if (!live()) return;
        e.preventDefault();
        const unit = e.deltaMode === 1 ? LINE : e.deltaMode === 2 ? PAGE : 1;
        wheelX += e.deltaX * unit;
        wheelY += e.deltaY * unit;
        const nx = Math.trunc(wheelX / NOTCH), ny = Math.trunc(wheelY / NOTCH);
        if (!nx && !ny) return;
        wheelX -= nx * NOTCH;
        wheelY -= ny * NOTCH;
        const [x, y] = positionOf(e), mods = Keymap.modifiers(e, OS);
        moveTo(x, y, mods);
        flushMove();
        record(WHEEL, 0, nx, -ny, mods);
      }, { passive: false });

      if (sink) {
        // Scoped keyboard handling: only when the embedded sink has focus,
        // leaving ordinary inputs/buttons on the host page untouched.
        add(sink, 'keydown', e => {
          if (!live()) return;
          if (e.isComposing || e.keyCode === 229) return;
          const k = Keymap.key(e, OS);
          if (!k.sym && !k.text) return;
          if (k.prevent) e.preventDefault();
          held.set(e.code || e.key, k);
          flushMove();
          flushPaste();
          if (k.paste) {
            pendingPaste = { k, repeat: e.repeat, timer: setTimeout(() => flushPaste(), PASTE_MS) };
            return;
          }
          sendKey(KEY_DOWN, k, e.repeat);
          if (k.text) record(TEXT, 0, k.text, 0, k.mods);
        });
        add(sink, 'keyup', e => {
          const id = e.code || e.key;
          if (!held.has(id) && document.activeElement !== sink) return;
          held.delete(id);
          if (!live()) return;
          const k = Keymap.key(e, OS);
          if (k.prevent) e.preventDefault();
          flushPaste();
          sendKey(KEY_UP, k, false);
        });
        add(sink, 'paste', e => {
          e.preventDefault();
          const text = e.clipboardData ? e.clipboardData.getData('text/plain') : '';
          if (text && live() && !staleClipboard) deliver({ kind: 'clipboard', text });
          flushPaste();
        });
        const typed = () => {
          const text = sink.value;
          sink.value = '';
          if (!live()) return;
          for (const ch of text) {
            const c = ch.codePointAt(0);
            if (c >= 32 && c !== 127) record(TEXT, 0, c);
          }
        };
        add(sink, 'input', e => { if (!e.isComposing) typed(); });
        add(sink, 'compositionend', typed);
        add(sink, 'focus', () => {
          if (focused) return;
          focused = true;
          record(FOCUS, 1);
        });
        add(sink, 'blur', e => {
          if (e.relatedTarget === sink || e.relatedTarget === canvas) return;
          releaseAll(focused);
          focused = false;
        });
      }

      if (typeof document !== 'undefined') {
        for (const type of ['copy', 'cut']) {
          add(document, type, e => { if (e.target !== sink) staleClipboard = false; });
        }
      }
      add(window, 'blur', () => {
        staleClipboard = false;
        if (focused || held.size || pointer.buttons) {
          releaseAll(focused);
          focused = false;
        }
      });

      if (typeof ResizeObserver === 'function' && (container || canvas)) {
        let observed = false;
        resizeObserver = new ResizeObserver(() => {
          clearTimeout(resizeTimer);
          if (!observed) { observed = true; sendSize(); }
          else resizeTimer = setTimeout(() => sendSize(), RESIZE_MS);
        });
        resizeObserver.observe(container || canvas);
      }

      if (typeof matchMedia === 'function') {
        const watchDpr = () => {
          if (disposed) return;
          const r = ratio();
          dprQuery = matchMedia('(resolution: ' + r + 'dppx)');
          dprQuery.addEventListener('change', () => { watchDpr(); sendSize(); }, Object.assign({ once: true }, sig));
        };
        watchDpr();
      }
    }

    function prepareCanvas() {
      const { width, height } = measureSize();
      const r = ratio();
      const pixelWidth = Math.max(1, Math.round(width * r));
      const pixelHeight = Math.max(1, Math.round(height * r));
      if (canvas) {
        // On a caller-supplied <canvas> whose CSS width and height are both
        // intrinsic ('auto'), scaling canvas.width/height by devicePixelRatio
        // expands its CSS layout box and triggers an exponential ResizeObserver
        // feedback loop on HiDPI displays.  Detect intrinsic sizing once (a 2x
        // backing-store probe changes clientWidth/clientHeight only when both
        // CSS axes are auto) and pin the CSS box to the measured CSS size.
        // Must run BEFORE any transferControlToOffscreen().
        if (!createdCanvas && canvas.clientWidth > 0 && canvas.clientHeight > 0 &&
            !canvas.style.width && !canvas.style.height) {
          const cw0 = canvas.clientWidth, ch0 = canvas.clientHeight;
          const bw0 = canvas.width || cw0, bh0 = canvas.height || ch0;
          canvas.width = bw0 * 2;
          canvas.height = bh0 * 2;
          if (canvas.clientWidth !== cw0 || canvas.clientHeight !== ch0) {
            savedStyleWidth = canvas.style.width;
            savedStyleHeight = canvas.style.height;
            canvas.style.width = width + 'px';
            canvas.style.height = height + 'px';
            lockedStyleSize = true;
          }
        }
        canvas.width = pixelWidth;
        canvas.height = pixelHeight;
      }
      return { width, height, r, pixelWidth, pixelHeight };
    }

    function attach(driver) {
      drv = driver;
      display.handle({ kind: 'attach' }, drv);
      const s = prepareCanvas();
      sendSize(s.width, s.height, s.r);
    }

    function recordSentSize(s) {
      if (!s) return;
      sentSize = { width: s.width, height: s.height, pixelWidth: s.pixelWidth, pixelHeight: s.pixelHeight };
    }

    function dispose() {
      if (disposed) return;
      disposed = true;
      clearTimeout(resizeTimer);
      flushPaste(true);
      if (moveFrame && typeof cancelAnimationFrame === 'function') cancelAnimationFrame(moveFrame);
      moveFrame = 0;
      if (resizeObserver) { resizeObserver.disconnect(); resizeObserver = null; }
      if (ac) ac.abort();
      held.clear();
      cursors.clear();
      if (sink && sink.parentNode) sink.parentNode.removeChild(sink);
      sink = null;
      if (createdCanvas && canvas && canvas.parentNode) canvas.parentNode.removeChild(canvas);
      else if (canvas) {
        if (savedCursor !== null) canvas.style.cursor = savedCursor;
        if (lockedStyleSize) {
          canvas.style.width = savedStyleWidth;
          canvas.style.height = savedStyleHeight;
        }
        if (savedTabIndex !== undefined) {
          if (savedTabIndex === null) canvas.removeAttribute('tabindex');
          else canvas.setAttribute('tabindex', savedTabIndex);
        }
      }
    }

    return {
      display,
      renderer,
      canvas,
      prepareCanvas,
      attach,
      recordSentSize,
      handleMessage: onDisplayMessage,
      sendEvent,
      sendSize,
      focus: focusSink,
      dispose,
    };
  }
  // Pick a catalog entry from manifest by id or default
  function selectCatalogEntry(manifest, imageId, catalogLib) {
    if (catalogLib && catalogLib.find && catalogLib.defaultEntry) {
      if (imageId) {
        const found = catalogLib.find(manifest, imageId);
        if (!found) throw new Error("PharoEmbed: unknown image id '" + imageId + "' in manifest");
        return found;
      }
      return catalogLib.defaultEntry(manifest);
    }
    const list = (manifest && manifest.images) || [];
    if (imageId) {
      const found = list.find(e => e.id === imageId);
      if (!found) throw new Error("PharoEmbed: unknown image id '" + imageId + "' in manifest");
      return found;
    }
    const def = list.find(e => e.default) || list[0];
    if (def) return def;
    if (manifest && manifest.files) return { id: manifest.imageId || 'default', files: manifest.files, world: !!manifest.world };
    throw new Error('PharoEmbed: manifest has no images');
  }

  /**
   * Start a Pharo VM in a Web Worker thread detached from the drawing thread
   * (either the main thread, a dedicated drawing worker with OffscreenCanvas,
   * a caller-supplied MessagePort, or optional worker-owned OffscreenCanvas).
   *
   * @param {object} [options]
   * @returns {Promise<object>} handle with call(), whenOpen(), interrupt(), stop(), dispose(), ...
   */
  async function startWorker(options) {
    const o = Object.assign({}, options);
    const signal = o.signal || null;
    checkAborted(signal);
    if (o.bridge) {
      throw new Error('PharoEmbed: bridge: true (synchronous DOM bridge) is only available on the main thread, not in worker mode');
    }
    const Channel = getChannelLib(o);
    const sliceMs = o.sliceMs !== undefined ? Number(o.sliceMs) : DEFAULT_WORKER_SLICE_MS;
    if (!(sliceMs > 0) || !Number.isFinite(sliceMs)) {
      throw new Error('PharoEmbed: sliceMs must be a positive number, got ' + o.sliceMs);
    }

    const hasCanvasOrContainer = !!(o.canvas || o.container);
    const hasDisplayPort = !!o.displayPort;
    let displayMode = null;
    if (o.displayMode !== undefined && o.displayMode !== null && o.displayMode !== 'none') {
      if (!VALID_DISPLAY_MODES.has(o.displayMode)) {
        throw new Error("PharoEmbed: displayMode must be 'main', 'worker', 'offscreen', or 'detached', got " + o.displayMode);
      }
      displayMode = o.displayMode;
    } else if (hasDisplayPort) {
      displayMode = 'detached';
    } else if (hasCanvasOrContainer) {
      displayMode = 'main';
    } else if (o.display || o.mode === 'world') {
      displayMode = 'detached';
    }
    if (hasDisplayPort && displayMode !== 'detached') {
      throw new Error("PharoEmbed: displayPort can only be used with displayMode 'detached', got " + displayMode);
    }
    if ((displayMode === 'worker' || displayMode === 'offscreen') && !hasCanvasOrContainer) {
      throw new Error("PharoEmbed: displayMode '" + displayMode + "' requires canvas or container");
    }

    const customImage = o.image && typeof o.image === 'object' ? o.image : null;
    if (customImage && !customImage.image) {
      throw new Error('PharoEmbed: image.image is required');
    }
    const imageId = typeof o.image === 'string' ? o.image : undefined;
    const manifestUrl = o.manifestUrl !== undefined ? o.manifestUrl : (customImage ? null : 'manifest.json');
    let baseUrl = o.baseUrl || (manifestUrl ? dirOf(resolveUrl(manifestUrl)) : '');

    const mode = o.mode || (displayMode ? 'world' : 'headless');
    const vmMode = mode === 'world' ? 'world' : mode === 'notebook' ? 'notebook' : 'console';

    const reportProgress = (phase, loaded, total) => {
      if (o.onProgress) {
        try { o.onProgress({ phase, loaded, total }); } catch (e) { /* user callback */ }
      }
    };

    // 1. Load manifest (so we have build id for cache-busting and avoid fetching twice)
    let manifest = o.manifest || null;
    if (!manifest && manifestUrl) {
      const mUrl = resolveUrl(manifestUrl, baseUrl);
      baseUrl = o.baseUrl || dirOf(mUrl);
      const res = await raceAbort(fetch(mUrl), signal);
      if (!res.ok) throw new Error('PharoEmbed: failed to fetch manifest ' + mUrl + ' (HTTP ' + res.status + ')');
      manifest = await raceAbort(res.json(), signal);
      checkAborted(signal);
    }
    const buildId = manifest && manifest.build ? String(manifest.build) : '';
    const buildQuery = buildId ? 'v=' + encodeURIComponent(buildId) : '';

    // 2. Precompile wasm module once (reused across reopens via wasmCache)
    let wasmModule = o.wasmModule || null;
    if (!wasmModule && typeof fetch === 'function' && typeof WebAssembly !== 'undefined') {
      const defaultWasmName = o.interpreter === 'stock' ? 'pharo-web-stock.wasm' : 'pharo-web.wasm';
      const wasmFile = o.wasmUrl
        || (o.moduleUrl ? o.moduleUrl.replace(/\.js(\?.*)?$/, '.wasm$1') : resolveUrl(defaultWasmName, baseUrl));
      const wasmUrlFinal = (buildQuery && !/[?&]v=/.test(wasmFile)) ? withQuery(wasmFile, buildQuery) : wasmFile;
      wasmModule = await raceAbort(compileWasm(wasmUrlFinal), signal);
      checkAborted(signal);
    }

    // 3. Prepare custom upload & extra files
    let uploadPayload = null;
    if (customImage) {
      const imgBytes = await toBytes(customImage.image);
      const chgBytes = customImage.changes ? await toBytes(customImage.changes) : EMPTY_CHANGES;
      uploadPayload = { name: customImage.name || 'image', image: imgBytes, changes: chgBytes };
      if (customImage.sources && customImage.sources.name && customImage.sources.data) {
        uploadPayload.sources = { name: customImage.sources.name, data: await toBytes(customImage.sources.data) };
      }
      checkAborted(signal);
    }

    let extraFiles = null;
    if (Array.isArray(o.files) && o.files.length) {
      extraFiles = [];
      for (const f of o.files) {
        if (!f || typeof f.path !== 'string') continue;
        if (f.dir) extraFiles.push({ path: f.path, dir: true, mode: f.mode });
        else if (f.link !== undefined) extraFiles.push({ path: f.path, link: f.link });
        else extraFiles.push({ path: f.path, data: await toBytes(f.data), mode: f.mode, mtime: f.mtime });
      }
      checkAborted(signal);
    }

    const stats = {
      slices: 0,
      maxSliceMs: 0,
      lastSliceMs: 0,
      frames: 0,
      firstFrameAt: 0,
      lastFrameAt: 0,
      firstFrameSize: null,
      startedAt: typeof performance !== 'undefined' ? performance.now() : Date.now(),
    };
    const diag = o.onDiag || (t => console.warn('[pharo-embed] ' + t));
    let stderrBuf = '';
    const flushStderr = () => {
      if (!stderrBuf) return;
      const out = stderrBuf;
      stderrBuf = '';
      diag(out);
    };

    let worker = null;
    let renderWorker = null;
    let displayCtl = null;
    let displayChannel = null;
    let port1Transferred = false;
    let port2Transferred = false;
    let channel = null;
    let running = false;
    let terminated = false;
    let disposed = false;
    let stoppedByUser = false;
    let exitedCode = null;
    let crashedError = null;
    let readyInfo = null;
    let currentState = 0;
    let currentSliceMs = sliceMs;
    let fsSeq = 0;
    const fsReqs = new Map();

    const failFsReqs = reason => {
      for (const req of fsReqs.values()) req.reject(new Error(reason));
      fsReqs.clear();
    };

    const drvLib = (o && o.PharoVMDriver) || (root && root.PharoVMDriver) || null;
    const STATE_EXITED = (drvLib && typeof drvLib.EXITED === 'number') ? drvLib.EXITED : 3; // matches PharoVMDriver.EXITED / VM_EXITED
    const cleanupWorkers = reason => {
      running = false;
      terminated = true;
      currentState = STATE_EXITED;
      flushStderr();
      if (channel) channel.fail(reason);
      failFsReqs(reason);
      if (worker) {
        worker.onmessage = null;
        worker.onerror = null;
        try { worker.terminate(); } catch (_) {}
      }
      if (renderWorker) {
        renderWorker.onmessage = null;
        renderWorker.onerror = null;
        try { renderWorker.terminate(); } catch (_) {}
      }
      if (displayChannel) {
        if (!port1Transferred) { try { displayChannel.port1.close(); } catch (_) {} }
        if (!port2Transferred) { try { displayChannel.port2.close(); } catch (_) {} }
        displayChannel = null;
      }
    };

    try {
      const sendToWorker = (msg, xfer) => {
        if (worker && !terminated) worker.postMessage(msg, xfer || []);
      };

      // 4. Create page display & input controller (if display requested)
      let initDisplay = null;
      const initTransfer = [];
      let initialSize = null;
      if (displayMode) {
        const paintOnMain = displayMode === 'main' || (displayMode === 'detached' && !hasDisplayPort);
        displayCtl = createPageDisplayController(o, stats, {
          isAlive: () => running && !terminated,
          send: msg => sendToWorker(Object.assign({ type: 'display' }, msg)),
          paintOnMain,
        });
        initialSize = displayCtl.prepareCanvas();

        if (displayMode === 'main') {
          initDisplay = { mode: 'detached' };
        } else if (displayMode === 'detached') {
          if (hasDisplayPort) {
            initDisplay = { mode: 'detached', port: o.displayPort };
            initTransfer.push(o.displayPort);
          } else {
            initDisplay = { mode: 'detached' };
          }
        } else if (displayMode === 'worker') {
          if (!displayCtl.canvas || typeof displayCtl.canvas.transferControlToOffscreen !== 'function') {
            throw new Error("PharoEmbed: displayMode 'worker' requires canvas.transferControlToOffscreen() (use displayMode: 'main' instead)");
          }
          if (typeof MessageChannel !== 'function') {
            throw new Error("PharoEmbed: displayMode 'worker' requires MessageChannel");
          }
          if (!o.createRenderWorker && typeof Worker !== 'function') {
            throw new Error("PharoEmbed: displayMode 'worker' requires Web Worker support");
          }
          const offscreen = displayCtl.canvas.transferControlToOffscreen();
          displayChannel = new MessageChannel();
          const rwBase = o.renderWorkerUrl || resolveUrl('display-renderer-worker.js', baseUrl);
          const rwUrl = (buildQuery && !/[?&]v=/.test(rwBase)) ? withQuery(rwBase, buildQuery) : rwBase;
          renderWorker = o.createRenderWorker ? o.createRenderWorker(rwUrl) : new Worker(rwUrl);
          await raceAbort(new Promise((resolve, reject) => {
            renderWorker.onmessage = ({ data: m }) => {
              if (!m) return;
              if (m.type === 'ready') resolve();
              else if (m.type === 'error') reject(new Error('PharoEmbed: drawing worker error: ' + m.message));
            };
            renderWorker.onerror = e => {
              reject(new Error('PharoEmbed: drawing worker failed: ' + ((e && e.message) || e)));
            };
            renderWorker.postMessage({ type: 'init', canvas: offscreen, port: displayChannel.port2 },
                                     [offscreen, displayChannel.port2]);
            port2Transferred = true;
          }), signal);
          checkAborted(signal);
          renderWorker.onmessage = ({ data: m }) => {
            if (m && m.type === 'error') diag('drawing worker: ' + m.message);
          };
          renderWorker.onerror = e => {
            diag('drawing worker error: ' + ((e && e.message) || e));
          };
          initDisplay = { mode: 'detached', port: displayChannel.port1 };
          initTransfer.push(displayChannel.port1);
        } else if (displayMode === 'offscreen') {
          if (!displayCtl.canvas || typeof displayCtl.canvas.transferControlToOffscreen !== 'function') {
            throw new Error("PharoEmbed: displayMode 'offscreen' requires canvas.transferControlToOffscreen() (use displayMode: 'main' instead)");
          }
          const offscreen = displayCtl.canvas.transferControlToOffscreen();
          initDisplay = { canvas: offscreen };
          initTransfer.push(offscreen);
        }
      }

      // 5. Spawn VM worker
      if (!o.createWorker && typeof Worker !== 'function') {
        throw new Error('PharoEmbed: Web Worker is unavailable in this environment');
      }
      const wBase = o.workerUrl || resolveUrl('vm-worker.js', baseUrl);
      const queryParts = [];
      if (buildQuery && !/[?&]v=/.test(wBase)) queryParts.push(buildQuery);
      if (o.interpreter === 'stock' && !/[?&]vm=/.test(wBase)) queryParts.push('vm=stock');
      const wUrl = withQuery(wBase, queryParts.join('&'));
      worker = o.createWorker ? o.createWorker(wUrl) : new Worker(wUrl);
      running = true;

      channel = Channel.overWorker((m, xfer) => sendToWorker(m, xfer));

      let resolveReady = null, rejectReady = null;
      let bootSettled = false;
      const readyPromise = new Promise((res, rej) => { resolveReady = res; rejectReady = rej; });

      worker.onmessage = ({ data: m }) => {
        if (!m || terminated) return;
        if (channel && channel.handle(m)) return;
        switch (m.type) {
        case 'progress':
          reportProgress(m.phase, m.loaded, m.total);
          break;
        case 'ready':
          readyInfo = m;
          if (!bootSettled) {
            bootSettled = true;
            resolveReady(m);
          }
          if (o.channel !== false) sendToWorker({ type: 'channel' });
          if (o.onReady) {
            try { o.onReady(m); } catch (e) { diag('onReady: ' + e); }
          }
          break;
        case 'output': {
          const isBin = m.fd === 3;
          const len = isBin ? (m.bytes ? m.bytes.length : 0) : (m.text ? m.text.length : 0);
          if (len > 0) sendToWorker({ type: 'ack', chars: len });
          if (o.onOutput) {
            o.onOutput(m.fd, isBin ? '' : (m.text || ''), isBin ? m.bytes : undefined);
          } else if (m.fd === 2 && m.text) {
            stderrBuf += m.text;
            let nl;
            while ((nl = stderrBuf.indexOf('\n')) >= 0) {
              const line = stderrBuf.slice(0, nl);
              stderrBuf = stderrBuf.slice(nl + 1);
              if (line) diag(line);
            }
          }
          break;
        }
        case 'state':
          currentState = m.state;
          if (o.onState) o.onState(m.state);
          break;
        case 'display':
          if (displayCtl) displayCtl.handleMessage(m);
          break;
        case 'fs-result': {
          const req = fsReqs.get(m.id);
          if (req) {
            fsReqs.delete(m.id);
            req.resolve(m);
          }
          break;
        }
        case 'error': {
          const req = m.id !== undefined ? fsReqs.get(m.id) : null;
          if (req) {
            fsReqs.delete(m.id);
            req.reject(new Error(m.message || 'worker error'));
          } else {
            diag(m.message || 'worker error');
          }
          break;
        }
        case 'saved':
          if (o.onSaved) o.onSaved(m);
          break;
        case 'git':
          if (o.onGit) o.onGit(m);
          break;
        case 'exit':
          running = false;
          currentState = STATE_EXITED;
          exitedCode = m.code;
          flushStderr();
          if (channel) channel.fail('the VM exited (' + m.code + ')');
          if (!bootSettled) {
            bootSettled = true;
            rejectReady(new Error('PharoEmbed: VM exited during startup (' + m.code + ')'));
          }
          if (o.onExit) o.onExit(m.code);
          break;
        case 'crash':
          running = false;
          currentState = STATE_EXITED;
          crashedError = { message: m.message, stack: m.stack, stacks: m.stacks };
          flushStderr();
          if (channel) channel.fail('the VM crashed: ' + m.message);
          if (!bootSettled) {
            bootSettled = true;
            rejectReady(new Error('PharoEmbed: VM crashed: ' + m.message));
          }
          if (o.onCrash) o.onCrash(m.message, m.stack, m.stacks);
          break;
        }
      };

      worker.onerror = e => {
        if (terminated) return;
        const msg = String((e && e.message) || e || 'worker error');
        running = false;
        currentState = STATE_EXITED;
        crashedError = { message: msg, stack: '', stacks: '' };
        flushStderr();
        if (channel) channel.fail('worker error: ' + msg);
        failFsReqs('worker error: ' + msg);
        if (!bootSettled) {
          bootSettled = true;
          rejectReady(new Error('PharoEmbed: worker error: ' + msg));
        }
        if (o.onCrash) o.onCrash(msg, '', '');
      };

      const initMsg = {
        type: 'init',
        wasmModule: wasmModule || undefined,
        manifest: manifest || undefined,
        manifestUrl: manifestUrl === null ? null : (manifestUrl ? resolveUrl(manifestUrl, baseUrl) : undefined),
        baseUrl: baseUrl || undefined,
        build: buildId || undefined,
        mode: vmMode,
        sliceMs,
        persist: !!o.persist,
        slot: o.slot !== undefined ? o.slot : undefined,
        fresh: imageId,
        upload: uploadPayload || undefined,
        name: o.name,
        prepare: !!o.prepare,
        display: initDisplay || undefined,
        gitProxy: o.gitProxy,
        network: o.network !== false,
        files: extraFiles || undefined,
        env: o.env || undefined,
        args: o.args ? o.args.slice() : undefined,
        cwd: o.cwd || undefined,
        channel: o.channel !== undefined ? o.channel : true,
      };
      worker.postMessage(initMsg, initTransfer);
      if (displayChannel && initTransfer.includes(displayChannel.port1)) port1Transferred = true;

      // Deliver initial canvas dimensions before the first VM slice runs
      if (displayCtl && initialSize) {
        displayCtl.recordSentSize(initialSize);
        sendToWorker({
          type: 'display',
          kind: 'resize',
          width: initialSize.width,
          height: initialSize.height,
          pixelWidth: initialSize.pixelWidth,
          pixelHeight: initialSize.pixelHeight,
        });
      }

      await raceAbort(readyPromise, signal);
      checkAborted(signal);
    } catch (e) {
      cleanupWorkers((e && e.message) || 'PharoEmbed: startup failed');
      if (displayCtl) displayCtl.dispose();
      throw e;
    }

    function fsCall(op, path, fields) {
      if (!worker || terminated) {
        return Promise.reject(new Error('PharoEmbed: worker is terminated'));
      }
      return new Promise((resolve, reject) => {
        const id = ++fsSeq;
        fsReqs.set(id, { resolve, reject });
        const msg = Object.assign({ type: 'fs', id, op, path }, fields || {});
        worker.postMessage(msg);
      });
    }

    const handle = {
      call(op, callArgs, callOpts) {
        return channel.call(op, callArgs, callOpts);
      },
      async whenOpen(timeoutMs) {
        if (o.channel === false) return;
        await channel.whenOpen(timeoutMs);
      },
      interrupt() {
        if (!running || terminated) return false;
        worker.postMessage({ type: 'interrupt' });
        return true;
      },
      stop() {
        if (terminated) return;
        const wasRunning = running;
        if (wasRunning) stoppedByUser = true;
        cleanupWorkers('the VM was stopped');
        if (wasRunning && o.onStop) o.onStop();
      },
      dispose() {
        if (disposed) return;
        disposed = true;
        handle.stop();
        if (displayCtl) displayCtl.dispose();
      },
      feed(data) {
        if (!running || terminated) return;
        const text = typeof data === 'string' ? data : new TextDecoder().decode(data);
        worker.postMessage({ type: 'input', text });
      },
      eof() {
        if (!running || terminated) return;
        worker.postMessage({ type: 'eof' });
      },
      sendEvent(rec) {
        if (displayCtl) displayCtl.sendEvent(rec);
      },
      resize(width, height, dpr) {
        if (displayCtl) displayCtl.sendSize(width, height, dpr);
      },
      focus() {
        if (displayCtl) displayCtl.focus();
      },
      setSliceMs(ms) {
        const n = Number(ms);
        if (!(n > 0) || !Number.isFinite(n)) throw new Error('PharoEmbed: sliceMs must be a positive number');
        currentSliceMs = n;
        if (running && !terminated) worker.postMessage({ type: 'setSliceMs', sliceMs: n });
      },
      setNetwork(on) {
        if (!terminated && worker) worker.postMessage({ type: 'network', network: on !== false });
      },
      setGitProxy(proxy) {
        if (!terminated && worker) worker.postMessage({ type: 'gitProxy', gitProxy: proxy });
      },
      state() {
        return currentState;
      },
      fs: fsCall,
      async readFile(path) {
        const r = await fsCall('readFile', path);
        return r.data instanceof Uint8Array ? r.data : new Uint8Array(r.data || 0);
      },
      async writeFile(path, data, opts) {
        const payload = typeof data === 'string' ? data : await toBytes(data);
        const fields = Object.assign({ data: payload }, opts || {});
        await fsCall('writeFile', path, fields);
      },
      async listDir(path) {
        const r = await fsCall('listDir', path);
        return r.entries || [];
      },
      async stat(path) {
        const r = await fsCall('stat', path);
        return { mode: r.mode, size: r.size, mtime: r.mtime, link: r.link };
      },
      async mkdir(path, opts) {
        await fsCall('mkdir', path, opts);
      },
      async remove(path) {
        await fsCall('remove', path);
      },
      get isWorker() { return true; },
      get worker() { return worker; },
      get renderWorker() { return renderWorker; },
      get displayMode() { return displayMode; },
      get readyInfo() { return readyInfo; },
      get sliceMs() { return currentSliceMs; },
      get isRunning() { return running && !terminated; },
      get isOpen() { return o.channel === false ? (running && !terminated) : channel.isOpen; },
      get disposed() { return disposed; },
      get exitedCode() { return exitedCode; },
      get crashed() { return crashedError; },
      get stopped() { return stoppedByUser; },
      get channel() { return channel; },
      get bridge() { return null; },
      get display() { return displayCtl ? displayCtl.display : null; },
      get canvas() { return displayCtl ? displayCtl.canvas : null; },
      get driver() { return null; },
      get module() { return null; },
      get FS() { return null; },
      get stats() { return stats; },
      get mode() { return mode; },
    };

    return handle;
  }

  /**
   * Start a Pharo VM (on the main thread by default, or in a Web Worker thread
   * detached from the drawing thread when options.worker is true).
   *
   * @param {object} [options]
   * @returns {Promise<object>} handle with call(), whenOpen(), interrupt(), stop(), dispose(), ...
   */
  async function start(options) {
    const o = Object.assign({}, options);
    if (o.worker) return startWorker(o);
    const signal = o.signal || null;
    checkAborted(signal);
    const Driver = getDriverLib(o);
    const Channel = getChannelLib(o);
    const Catalog = getCatalogLib(o);
    const sliceMs = o.sliceMs !== undefined ? Number(o.sliceMs) : DEFAULT_SLICE_MS;
    if (!(sliceMs > 0) || !Number.isFinite(sliceMs)) {
      throw new Error('PharoEmbed: sliceMs must be a positive number, got ' + o.sliceMs);
    }
    const enableBridge = !!o.bridge;

    const reportProgress = (phase, loaded, total) => {
      if (o.onProgress) {
        try { o.onProgress({ phase, loaded, total }); } catch (e) { /* user callback */ }
      }
    };

    const customImage = o.image && typeof o.image === 'object' ? o.image : null;
    const imageId = typeof o.image === 'string' ? o.image : undefined;
    const manifestUrl = o.manifestUrl || (customImage ? null : 'manifest.json');
    let baseUrl = o.baseUrl || (manifestUrl ? dirOf(resolveUrl(manifestUrl)) : '');

    // 1. Load manifest if needed
    let manifest = o.manifest || null;
    if (!manifest && manifestUrl) {
      const mUrl = resolveUrl(manifestUrl, baseUrl);
      baseUrl = o.baseUrl || dirOf(mUrl);
      const res = await raceAbort(fetch(mUrl), signal);
      if (!res.ok) throw new Error('PharoEmbed: failed to fetch manifest ' + mUrl + ' (HTTP ' + res.status + ')');
      manifest = await raceAbort(res.json(), signal);
      checkAborted(signal);
    }
    const buildQuery = manifest && manifest.build ? 'v=' + encodeURIComponent(manifest.build) : '';

    // 2. Assemble MEMFS files
    const memFiles = [];
    // Always create /pharo/home
    memFiles.push({ path: HOME, dir: true });

    // Library placeholders (empty files so FFIUnix64LibraryFinder finds libcairo.so.2 etc.)
    for (const lib of (manifest && manifest.libraries) || []) {
      memFiles.push({ path: DIR + '/' + lib, data: new Uint8Array(0) });
    }

    // Fetch image files or use customImage
    if (customImage) {
      if (!customImage.image) throw new Error('PharoEmbed: image.image is required');
      const imgBytes = await toBytes(customImage.image);
      const chgBytes = customImage.changes ? await toBytes(customImage.changes) : EMPTY_CHANGES;
      memFiles.push({ path: DIR + '/Pharo.image', data: imgBytes });
      memFiles.push({ path: DIR + '/Pharo.changes', data: chgBytes });
      if (customImage.sources && customImage.sources.name && customImage.sources.data) {
        memFiles.push({ path: DIR + '/' + customImage.sources.name, data: await toBytes(customImage.sources.data) });
      }
    } else if (manifest) {
      const entry = selectCatalogEntry(manifest, imageId, Catalog);
      const imageFiles = entry.files || manifest.files || [];
      const totalBytes = imageFiles.reduce((n, f) => n + (f.size || 0), 0);
      let loadedBytes = 0;
      reportProgress('fetch', 0, totalBytes);
      const fetched = await Promise.all(imageFiles.map(async f => {
        const url = withQuery(resolveUrl(f.url, baseUrl), buildQuery);
        const data = await fetchInflated(url, f.size, n => {
          loadedBytes += n;
          reportProgress('fetch', Math.min(loadedBytes, totalBytes), totalBytes);
        }, signal);
        return { path: DIR + '/' + f.path, data };
      }));
      memFiles.push(...fetched);
    }
    checkAborted(signal);

    // Fetch st/* scripts listed in manifest (and opt-in embedSt such as st/web-js.st only when bridge is enabled)
    const stList = ((manifest && manifest.st) || []).slice();
    if (enableBridge && manifest && Array.isArray(manifest.embedSt)) {
      for (const rel of manifest.embedSt) {
        if (!stList.includes(rel)) stList.push(rel);
      }
    }
    if (stList.length) {
      const fetchedSt = await Promise.all(stList.map(async rel => {
        const url = withQuery(resolveUrl(rel, baseUrl), buildQuery);
        const data = await fetchText(url, signal);
        return { path: DIR + '/' + rel, data };
      }));
      memFiles.push(...fetchedSt);
    }
    checkAborted(signal);

    // Caller-supplied extra files (written last so they can override if desired)
    for (const f of o.files || []) {
      if (f.dir) memFiles.push({ path: f.path, dir: true, mode: f.mode });
      else if (f.link !== undefined) memFiles.push({ path: f.path, link: f.link });
      else memFiles.push({ path: f.path, data: await toBytes(f.data), mode: f.mode, mtime: f.mtime });
    }
    checkAborted(signal);

    // 3. Obtain createPharoVM factory and precompile wasm module
    let createModule = o.createPharoVM || (root && root.createPharoVM) || null;
    const moduleFile = o.moduleUrl || resolveUrl('pharo-web.js', baseUrl);
    const wasmFile = o.wasmUrl || moduleFile.replace(/\.js(\?.*)?$/, '.wasm$1');
    if (!createModule) {
      await raceAbort(loadScript(withQuery(moduleFile, buildQuery)), signal);
      checkAborted(signal);
      createModule = (root && root.createPharoVM) || null;
      if (!createModule) throw new Error('PharoEmbed: createPharoVM was not defined after loading ' + moduleFile);
    }
    let wasmModule = o.wasmModule || null;
    if (!wasmModule && typeof fetch === 'function' && typeof WebAssembly !== 'undefined') {
      wasmModule = await raceAbort(compileWasm(withQuery(wasmFile, buildQuery)), signal);
      checkAborted(signal);
    }
    let webJSLib = null;
    if (enableBridge) {
      webJSLib = o.PharoWebJS || null;
      if (!webJSLib && typeof document !== 'undefined') {
        const buildId = manifest && manifest.build ? String(manifest.build) : '';
        const byBuild = root && root.__PharoWebJSByBuild;
        if (buildId && byBuild && byBuild[buildId]) {
          webJSLib = byBuild[buildId];
        } else {
          const hostBridgeFile = o.bridgeHostUrl || resolveUrl('web-js.js', dirOf(moduleFile) || baseUrl);
          const scriptUrl = withQuery(hostBridgeFile, buildQuery);
          if (webJSCache.has(scriptUrl)) {
            webJSLib = webJSCache.get(scriptUrl);
          } else {
            let loadErr = null;
            try {
              await raceAbort(loadScript(scriptUrl), signal);
              checkAborted(signal);
            } catch (e) {
              if (signal && signal.aborted) throw e;
              loadErr = e;
            }
            if (!loadErr) {
              const matched = buildId && root && root.__PharoWebJSByBuild && root.__PharoWebJSByBuild[buildId];
              const fallback = root && root.PharoWebJS;
              if (buildId) {
                webJSLib = matched
                  || (fallback && (!fallback.buildId || fallback.buildId === '@' + 'BUILD@' || fallback.buildId === buildId) ? fallback : null);
              } else {
                webJSLib = fallback || null;
              }
              if (webJSLib) webJSCache.set(scriptUrl, webJSLib);
            } else if (!buildId && !o.bridgeHostUrl && root && root.PharoWebJS) {
              webJSLib = root.PharoWebJS;
            } else {
              throw new Error('PharoEmbed: failed to load ' + scriptUrl
                + (buildId ? ' for build ' + buildId : '')
                + ': ' + (loadErr && loadErr.message ? loadErr.message : String(loadErr)));
            }
          }
        }
      }
      if (!webJSLib && !(manifest && manifest.build && typeof document !== 'undefined')) {
        webJSLib = (root && root.PharoWebJS) || null;
      }
      if (!webJSLib && typeof require === 'function') {
        for (const rel of ['./web-js.js', '../host/web-js.js']) {
          try { webJSLib = require(rel); if (webJSLib) break; } catch (_) {}
        }
      }
      if (!webJSLib || typeof webJSLib.attach !== 'function') {
        throw new Error('PharoEmbed: PharoWebJS host service could not be loaded for bridge: true');
      }
    }

    // 4. Determine mode & arguments
    const hasDisplay = !!(o.canvas || o.container || o.display);
    const mode = o.mode || (hasDisplay ? 'world' : 'headless');
    const vmMode = mode === 'world' ? 'world' : mode === 'notebook' ? 'notebook' : 'console';
    const args = o.args ? o.args.slice() : Driver.vmArgs(vmMode);
    const channelFile = typeof o.channel === 'string' ? o.channel : Driver.CHANNEL_FILE;
    const bridgeFile = typeof o.bridge === 'string' ? o.bridge : Driver.BRIDGE_FILE;
    if (!o.args && (vmMode === 'console' || vmMode === 'notebook')) {
      // Run web-repl.st / web-notebook.st BEFORE web-js-boot.st and web-channel-boot.st
      // so class installation (WebRepl / NotebookKernel) and web-libgit.st finish
      // before whenOpen() resolves and concurrent channel evals can arrive. Otherwise
      // Smalltalk globals>>#grow during boot can race with OpalCompiler in a concurrent
      // eval and raise spurious "Undeclared variable named JSObject/Smalltalk" errors.
      if (enableBridge && memFiles.some(f => f.path === bridgeFile && !f.dir)) {
        args.push(Driver.channelLoaderPath(bridgeFile));
      }
      if (o.channel !== false && memFiles.some(f => f.path === channelFile && !f.dir)) {
        args.push(Driver.channelLoaderPath(channelFile));
      }
    }
    const env = Object.assign({ HOME }, o.env || {});

    // 5. Create main-thread scheduler, display (if requested) & stats
    const stats = {
      slices: 0,
      maxSliceMs: 0,
      lastSliceMs: 0,
      frames: 0,
      firstFrameAt: 0,
      lastFrameAt: 0,
      firstFrameSize: null,
      startedAt: typeof performance !== 'undefined' ? performance.now() : Date.now(),
    };
    let displayCtl = null;
    let scheduler = null;
    let drv = null;
    let started = false;
    const decoders = { 1: new TextDecoder(), 2: new TextDecoder() };
    const diag = o.onDiag || (t => console.warn('[pharo-embed] ' + t));
    let stderrBuf = '';
    const flushStderr = () => {
      if (!stderrBuf) return;
      const out = stderrBuf;
      stderrBuf = '';
      diag(out);
    };
    let disposed = false;
    let exitedCode = null;
    let crashedError = null;
    let currentSliceMs = sliceMs;

    try {
      displayCtl = hasDisplay ? createPageDisplayController(o, stats, null) : null;
      scheduler = createMainThreadScheduler({
        schedule: o.schedule,
        later: o.later,
        cancel: o.cancel,
        sliceMs,
        frameBudgetMs: o.frameBudgetMs,
        yieldToFrame: o.yieldToFrame,
        _onSliceDuration(dt) {
          stats.slices++;
          stats.lastSliceMs = dt;
          if (dt > stats.maxSliceMs) stats.maxSliceMs = dt;
        },
      });

      reportProgress('boot', 1, 1);

      const moduleConfig = Object.assign({}, o.config);
      if (o.network === false) moduleConfig.hostNetwork = false;
      if (displayCtl) moduleConfig.webDisplay = displayCtl.display;
      if (enableBridge) {
        const bridgeOpts = typeof o.bridge === 'object' ? o.bridge : true;
        moduleConfig.enableWebJS = bridgeOpts;
        const prevPreRun = moduleConfig.preRun
          ? (Array.isArray(moduleConfig.preRun) ? moduleConfig.preRun.slice() : [moduleConfig.preRun])
          : [];
        prevPreRun.push(mod => {
          if (!mod.webJS) webJSLib.attach(mod, bridgeOpts);
        });
        moduleConfig.preRun = prevPreRun;
      } else {
        delete moduleConfig.enableWebJS;
      }

      drv = await Driver.start(createModule, {
        args,
        channel: o.channel !== false ? (typeof o.channel === 'string' ? o.channel : true) : false,
        bridge: enableBridge ? (typeof o.bridge === 'string' ? o.bridge : true) : false,
        files: memFiles,
        cwd: o.cwd || DIR,
        env,
        sliceMs,
        config: moduleConfig,
        wasmModule: wasmModule || undefined,
        locateFile: o.locateFile || (file => withQuery(resolveUrl(file, dirOf(moduleFile) || baseUrl), buildQuery)),
        schedule: scheduler.schedule,
        later: scheduler.later,
        cancel: scheduler.cancel,
        onOutput(fd, bytes) {
          const text = decoders[fd] ? decoders[fd].decode(bytes, { stream: true }) : '';
          if (o.onOutput) {
            o.onOutput(fd, text, bytes);
          } else if (fd === 2 && text) {
            stderrBuf += text;
            let nl;
            while ((nl = stderrBuf.indexOf('\n')) >= 0) {
              const line = stderrBuf.slice(0, nl);
              stderrBuf = stderrBuf.slice(nl + 1);
              if (line) diag(line);
            }
          }
        },
        onState(st) {
          if (st === Driver.SLEEPING || st === Driver.WAITING) scheduler.resetBurst();
          if (o.onState) o.onState(st);
        },
        onHost(kind, text) {
          if (o.onHost) o.onHost(kind, text);
        },
        onStop() {
          flushStderr();
          scheduler.close();
          if (started && o.onStop) o.onStop();
        },
        onExit(code) {
          exitedCode = code;
          flushStderr();
          scheduler.close();
          if (o.onExit) o.onExit(code);
        },
        onCrash(message, stack, stacks) {
          crashedError = { message, stack, stacks };
          flushStderr();
          scheduler.close();
          if (o.onCrash) o.onCrash(message, stack, stacks);
        },
        onDiag: diag,
      });

      if (!drv) {
        throw new Error('PharoEmbed: the VM failed to start' + (crashedError ? ': ' + crashedError.message : ''));
      }

      checkAborted(signal);

      if (displayCtl) displayCtl.attach(drv);
    } catch (e) {
      flushStderr();
      if (scheduler) scheduler.close();
      if (drv && !drv.dead) { try { drv.stop(); } catch (_) {} }
      if (displayCtl) displayCtl.dispose();
      throw e;
    }

    const channel = Channel.overDriver(drv);
    const bridgeLoaderFile = Driver.channelLoaderPath(bridgeFile);
    const waitForBridge = !!(enableBridge && drv.bridge && drv.args.includes(bridgeLoaderFile));

    // Start the first slice!
    started = true;
    drv.begin();

    const handle = {
      call(op, callArgs, callOpts) {
        return channel.call(op, callArgs, callOpts);
      },
      async whenOpen(timeoutMs) {
        const deadline = timeoutMs > 0 ? Date.now() + timeoutMs : 0;
        const remaining = () => (deadline ? Math.max(1, deadline - Date.now()) : timeoutMs);
        if (o.channel !== false) await channel.whenOpen(remaining());
        // On images where WebChannel is pre-compiled (world-prepared or saved images),
        // WebChannel>>#startUp: opens the channel before the st command loads web-js-boot.st.
        // Wait for the bridge to open as well so JSObject/WebJS are ready on return.
        if (waitForBridge && drv.bridge && typeof drv.bridge.whenOpen === 'function') {
          await drv.bridge.whenOpen(remaining());
        }
      },
      interrupt() {
        if (drv.dead) return false;
        return drv.interrupt();
      },
      stop() {
        if (drv.dead) return;
        scheduler.close();
        drv.stop();
      },
      dispose() {
        if (disposed) return;
        disposed = true;
        handle.stop();
        if (displayCtl) displayCtl.dispose();
      },
      feed(data) {
        drv.feed(data);
      },
      eof() {
        drv.eof();
      },
      sendEvent(rec) {
        if (displayCtl) displayCtl.sendEvent(rec);
      },
      resize(width, height, dpr) {
        if (displayCtl) displayCtl.sendSize(width, height, dpr);
      },
      focus() {
        if (displayCtl) displayCtl.focus();
      },
      setSliceMs(ms) {
        const n = Number(ms);
        if (!(n > 0) || !Number.isFinite(n)) throw new Error('PharoEmbed: sliceMs must be a positive number');
        currentSliceMs = n;
        drv.setSliceMs(n);
      },
      state() {
        return drv.state();
      },
      async readFile(path) {
        return drv.FS.readFile(path);
      },
      async writeFile(path, data, opts) {
        const dir = path.slice(0, path.lastIndexOf('/'));
        if (dir) drv.FS.mkdirTree(dir);
        drv.FS.writeFile(path, typeof data === 'string' ? data : await toBytes(data));
        if (opts && opts.mode) drv.FS.chmod(path, opts.mode & 0o7777);
        if (opts && opts.mtime) drv.FS.utime(path, opts.mtime, opts.mtime);
      },
      async listDir(path) {
        return drv.FS.readdir(path).filter(e => e !== '.' && e !== '..');
      },
      async stat(path) {
        const st = drv.FS.lstat(path);
        return { mode: st.mode, size: st.size, mtime: Number(st.mtime), link: drv.FS.isLink(st.mode) ? drv.FS.readlink(path) : null };
      },
      async mkdir(path, opts) {
        drv.FS.mkdirTree(path);
        if (opts && opts.mode) drv.FS.chmod(path, opts.mode & 0o7777);
      },
      async remove(path) {
        if (drv.FS.isDir(drv.FS.stat(path).mode)) drv.FS.rmdir(path);
        else drv.FS.unlink(path);
      },
      get isWorker() { return false; },
      get worker() { return null; },
      get renderWorker() { return null; },
      get displayMode() { return hasDisplay ? 'main' : null; },
      get sliceMs() { return currentSliceMs; },
      get isRunning() { return !drv.dead; },
      get isOpen() {
        const chOk = o.channel === false || channel.isOpen;
        const brOk = !waitForBridge || !!(drv.bridge && drv.bridge.epoch > 0);
        return !!(chOk && brOk);
      },
      get disposed() { return disposed; },
      get exitedCode() { return exitedCode; },
      get crashed() { return crashedError; },
      get channel() { return channel; },
      get bridge() { return drv.bridge; },
      get display() { return displayCtl ? displayCtl.display : null; },
      get canvas() { return displayCtl ? displayCtl.canvas : null; },
      get driver() { return drv; },
      get module() { return drv.module; },
      get FS() { return drv.FS; },
      get stats() { return stats; },
      get mode() { return mode; },
    };

    return handle;
  }

  function createCanvasRenderer(canvas, opts) {
    const Display = getDisplayLib(opts);
    if (!Display || typeof Display.createRenderer !== 'function') {
      throw new Error('PharoEmbed: PharoDisplay (display-worker.js) is not loaded');
    }
    return Display.createRenderer(canvas);
  }

  function clearCaches() {
    wasmCache.clear();
    scriptCache.clear();
  }

  return {
    start,
    startWorker,
    createMainThreadScheduler,
    createCanvasRenderer,
    clearCaches,
    DEFAULT_SLICE_MS,
    DEFAULT_WORKER_SLICE_MS,
  };
});
