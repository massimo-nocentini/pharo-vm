// pharo-embed.js - embed the WebAssembly Pharo VM on the page's own thread
// (experimental)
//
// UMD: a CommonJS module in node (unit tests), the global PharoEmbed on a page.
//
//   const vm = await PharoEmbed.start({
//     manifestUrl: 'manifest.json',   // or manifest, or image: {image, changes, sources}
//     image: 'p12',                   // optional catalog id, or {image, changes, sources}
//     canvas,                         // or container (M2: renders world directly in page)
//     sliceMs: 6,                     // short slices to keep the page responsive (default 6)
//     files: [],                      // extra MEMFS files {path, data, mode?, mtime?}
//   });
//   await vm.whenOpen(30000);
//   const answer = await vm.call('eval', '3 + 4');
//   vm.stop();                        // cooperative stop at the next slice
//   vm.dispose();                     // tear down listeners and DOM resources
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
  const DEFAULT_FRAME_BUDGET_MS = 10;
  const DIR = '/pharo';
  const HOME = DIR + '/home';
  const EMPTY_CHANGES = new TextEncoder().encode('"VERSION:1.0"!\n');

  // Cache compiled WebAssembly.Module per URL across reopens on the same page
  const wasmCache = new Map();
  // Cache dynamically loaded pharo-web.js script loads per URL
  const scriptCache = new Map();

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

  function resolveUrl(rel, base) {
    if (!rel) return base || '';
    if (/^(https?:|blob:|data:|\/)/i.test(rel)) return rel;
    if (base) {
      try { return new URL(rel, base).href; } catch (e) { /* relative */ }
    }
    if (typeof location !== 'undefined' && location.href) {
      try { return new URL(rel, location.href).href; } catch (e) { /* relative */ }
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

  // Fetch a file (optionally gzipped) and inflate with DecompressionStream if
  // its magic bytes are gzip's 1f 8b (a server sending Content-Encoding: gzip
  // has the browser inflate it already).
  async function fetchInflated(url, expectedSize, onBytes) {
    const res = await fetch(url);
    if (!res.ok) throw new Error('PharoEmbed: failed to fetch ' + url + ' (HTTP ' + res.status + ')');
    const raw = new Uint8Array(await res.arrayBuffer());
    if (raw.length >= 2 && raw[0] === 0x1f && raw[1] === 0x8b) {
      if (typeof DecompressionStream === 'undefined') {
        throw new Error('PharoEmbed: this browser lacks DecompressionStream to inflate ' + url);
      }
      const stream = new Blob([raw]).stream().pipeThrough(new DecompressionStream('gzip'));
      const reader = stream.getReader();
      const chunks = [];
      let total = 0;
      for (;;) {
        const { done, value } = await reader.read();
        if (done) break;
        chunks.push(value);
        total += value.length;
        if (onBytes) onBytes(value.length);
      }
      const out = new Uint8Array(total);
      let at = 0;
      for (const c of chunks) { out.set(c, at); at += c.length; }
      return out;
    }
    if (onBytes) onBytes(raw.length);
    return raw;
  }

  async function fetchText(url) {
    const res = await fetch(url);
    if (!res.ok) throw new Error('PharoEmbed: failed to fetch ' + url + ' (HTTP ' + res.status + ')');
    return new Uint8Array(await res.arrayBuffer());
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
    let pendingJob = null;
    let rafId = 0;
    let rafFallbackTimer = 0;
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
    }

    function schedule(fn) {
      if (closed) return;
      if (customSchedule) {
        customSchedule(() => runMeasured(fn));
        return;
      }
      const visible = typeof document === 'undefined' || document.visibilityState !== 'hidden';
      if (yieldToFrame && visible && typeof requestAnimationFrame === 'function' && burstMs >= frameBudgetMs) {
        cancelFrameYield();
        pendingJob = fn;
        const fire = () => {
          cancelFrameYield();
          if (closed) return;
          burstMs = 0;
          const j = pendingJob;
          pendingJob = null;
          if (j) runMeasured(j);
        };
        rafId = requestAnimationFrame(fire);
        // Fallback in case rAF is paused (occluded window / headless throttling)
        rafFallbackTimer = setTimeout(fire, 32);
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
      burstMs = 0;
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
   * Start a Pharo VM on the main thread.
   *
   * @param {object} [options]
   * @returns {Promise<object>} handle with call(), whenOpen(), interrupt(), stop(), dispose(), ...
   */
  async function start(options) {
    const o = Object.assign({}, options);
    const Driver = getDriverLib(o);
    const Channel = getChannelLib(o);
    const Catalog = getCatalogLib(o);
    const sliceMs = o.sliceMs !== undefined ? Number(o.sliceMs) : DEFAULT_SLICE_MS;
    if (!(sliceMs > 0) || !Number.isFinite(sliceMs)) {
      throw new Error('PharoEmbed: sliceMs must be a positive number, got ' + o.sliceMs);
    }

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
      const res = await fetch(mUrl);
      if (!res.ok) throw new Error('PharoEmbed: failed to fetch manifest ' + mUrl + ' (HTTP ' + res.status + ')');
      manifest = await res.json();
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
        });
        return { path: DIR + '/' + f.path, data };
      }));
      memFiles.push(...fetched);
    }

    // Fetch st/* scripts listed in manifest (web-repl.st, web-channel.st, web-js.st, web-libgit.st, ...)
    const stList = (manifest && manifest.st) || [];
    if (stList.length) {
      const fetchedSt = await Promise.all(stList.map(async rel => {
        const url = withQuery(resolveUrl(rel, baseUrl), buildQuery);
        const data = await fetchText(url);
        return { path: DIR + '/' + rel, data };
      }));
      memFiles.push(...fetchedSt);
    }

    // Caller-supplied extra files (written last so they can override if desired)
    for (const f of o.files || []) {
      if (f.dir) memFiles.push({ path: f.path, dir: true, mode: f.mode });
      else if (f.link !== undefined) memFiles.push({ path: f.path, link: f.link });
      else memFiles.push({ path: f.path, data: await toBytes(f.data), mode: f.mode, mtime: f.mtime });
    }

    // 3. Obtain createPharoVM factory and precompile wasm module
    let createModule = o.createPharoVM || (root && root.createPharoVM) || null;
    const moduleFile = o.moduleUrl || resolveUrl('pharo-web.js', baseUrl);
    const wasmFile = o.wasmUrl || moduleFile.replace(/\.js(\?.*)?$/, '.wasm$1');
    if (!createModule) {
      await loadScript(withQuery(moduleFile, buildQuery));
      createModule = (root && root.createPharoVM) || null;
      if (!createModule) throw new Error('PharoEmbed: createPharoVM was not defined after loading ' + moduleFile);
    }
    let wasmModule = o.wasmModule || null;
    if (!wasmModule && typeof fetch === 'function' && typeof WebAssembly !== 'undefined') {
      wasmModule = await compileWasm(withQuery(wasmFile, buildQuery));
    }

    // 4. Determine mode & arguments
    const hasDisplay = !!(o.canvas || o.container);
    const mode = o.mode || (hasDisplay ? 'world' : 'headless');
    const vmMode = mode === 'world' ? 'world' : mode === 'notebook' ? 'notebook' : 'console';
    const args = o.args ? o.args.slice() : Driver.vmArgs(vmMode);
    const env = Object.assign({ HOME }, o.env || {});

    // 5. Create main-thread scheduler & stats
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
    const scheduler = createMainThreadScheduler({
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

    const decoders = { 1: new TextDecoder(), 2: new TextDecoder() };
    let disposed = false;
    let exitedCode = null;
    let crashedError = null;
    let currentSliceMs = sliceMs;

    reportProgress('boot', 1, 1);

    const moduleConfig = Object.assign({}, o.config);
    if (o.network === false) moduleConfig.hostNetwork = false;

    const drv = await Driver.start(createModule, {
      args,
      channel: o.channel !== false ? (typeof o.channel === 'string' ? o.channel : true) : false,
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
        if (!o.onOutput) return;
        const text = decoders[fd] ? decoders[fd].decode(bytes, { stream: true }) : '';
        o.onOutput(fd, text, bytes);
      },
      onState(st) {
        if (st === Driver.SLEEPING || st === Driver.WAITING) scheduler.resetBurst();
        if (o.onState) o.onState(st);
      },
      onHost(kind, text) {
        if (o.onHost) o.onHost(kind, text);
      },
      onStop() {
        scheduler.close();
        if (o.onStop) o.onStop();
      },
      onExit(code) {
        exitedCode = code;
        scheduler.close();
        if (o.onExit) o.onExit(code);
      },
      onCrash(message, stack, stacks) {
        crashedError = { message, stack, stacks };
        scheduler.close();
        if (o.onCrash) o.onCrash(message, stack, stacks);
      },
      onDiag: o.onDiag || (t => console.warn('[pharo-embed] ' + t)),
    });

    if (!drv) {
      scheduler.close();
      throw new Error('PharoEmbed: the VM failed to start' + (crashedError ? ': ' + crashedError.message : ''));
    }

    const channel = Channel.overDriver(drv);

    // Start the first slice!
    drv.begin();

    const handle = {
      call(op, callArgs, callOpts) {
        return channel.call(op, callArgs, callOpts);
      },
      whenOpen(timeoutMs) {
        return channel.whenOpen(timeoutMs);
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
      },
      feed(data) {
        drv.feed(data);
      },
      eof() {
        drv.eof();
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
      get sliceMs() { return currentSliceMs; },
      get isRunning() { return !drv.dead; },
      get isOpen() { return channel.isOpen; },
      get disposed() { return disposed; },
      get exitedCode() { return exitedCode; },
      get crashed() { return crashedError; },
      get channel() { return channel; },
      get driver() { return drv; },
      get module() { return drv.module; },
      get FS() { return drv.FS; },
      get stats() { return stats; },
      get mode() { return mode; },
    };

    return handle;
  }

  function clearCaches() {
    wasmCache.clear();
    scriptCache.clear();
  }

  return { start, createMainThreadScheduler, clearCaches, DEFAULT_SLICE_MS };
});
