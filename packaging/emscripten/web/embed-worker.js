// embed-worker.js - controller for embed-worker.html (VM in worker thread, detached drawing)

(function () {
  'use strict';

  const BUILD = (document.querySelector('meta[name="pharo-build"]') || {}).content || '';
  const Q = BUILD && BUILD.indexOf('@') < 0 ? '?v=' + encodeURIComponent(BUILD) : '';
  const $ = id => document.getElementById(id);

  let vm = null;
  let startGen = 0;
  let startAbort = null;
  let longTasks = [];
  let observeLongTasks = false;
  let activeRuns = 0;
  let cachedManifest = null;

  async function loadManifest(url, signal) {
    if (cachedManifest && cachedManifest.url === url) return cachedManifest.data;
    const res = await fetch(url, signal ? { signal } : undefined);
    if (!res.ok) throw new Error('Failed to fetch manifest ' + url + ' (HTTP ' + res.status + ')');
    const data = await res.json();
    cachedManifest = { url, data };
    return data;
  }

  function selectManifestEntry(manifest, requestedImageId) {
    if (!manifest) return null;
    if (typeof PharoCatalog !== 'undefined') {
      if (requestedImageId) return PharoCatalog.find(manifest, requestedImageId);
      return PharoCatalog.worldEntry(manifest);
    }
    const list = Array.isArray(manifest.images) ? manifest.images : [];
    if (requestedImageId) return list.find(e => e.id === requestedImageId) || null;
    if (manifest.worldImageId) {
      const we = list.find(e => e.id === manifest.worldImageId);
      if (we) return we;
    }
    return list.find(e => e.default) || list[0] || { id: manifest.imageId || 'default', world: !!manifest.world };
  }

  if (typeof PerformanceObserver !== 'undefined') {
    try {
      const obs = new PerformanceObserver(list => {
        if (!observeLongTasks) return;
        for (const entry of list.getEntries()) {
          longTasks.push({ startTime: entry.startTime, duration: entry.duration });
        }
        $('long-tasks').textContent = String(longTasks.length);
      });
      obs.observe({ entryTypes: ['longtask'] });
    } catch (_) {}
  }

  let rafFrames = 0, rafWindowStart = performance.now(), angle = 0;
  function tick(t) {
    rafFrames++;
    angle = (angle + 6) % 360;
    const p = $('pulse');
    if (p) p.style.opacity = String(0.35 + 0.65 * (0.5 + 0.5 * Math.sin(angle * Math.PI / 180)));
    if (t - rafWindowStart >= 500) {
      $('raf-fps').textContent = String(Math.round(rafFrames * 1000 / (t - rafWindowStart)));
      rafFrames = 0;
      rafWindowStart = t;
      if (vm && vm.stats) $('world-frames').textContent = String(vm.stats.frames);
    }
    requestAnimationFrame(tick);
  }
  requestAnimationFrame(tick);

  function setPlaceholder(text) {
    const el = $('world-placeholder');
    if (!el) return;
    if (text) {
      el.textContent = text;
      el.hidden = false;
    } else {
      el.hidden = true;
    }
  }

  function updateButtons() {
    const ready = $('status').dataset.state === 'ready';
    const busy = activeRuns > 0;
    $('btn-run').disabled = !ready || busy;
    $('btn-busy').disabled = !ready || busy;
    $('btn-interrupt').disabled = !ready;
    $('btn-stop').disabled = !ready;
  }

  function setStatus(state, text) {
    const el = $('status');
    el.dataset.state = state;
    el.textContent = text;
    updateButtons();
  }

  async function runCode(source) {
    if (!vm || !vm.isRunning) {
      $('result').textContent = 'VM is not running. Click Reopen to start a new worker.';
      return null;
    }
    const target = vm;
    activeRuns++;
    updateButtons();
    $('result').textContent = 'Running in worker…';
    try {
      const t0 = performance.now();
      const val = await target.call('eval', source);
      const dt = Math.round(performance.now() - t0);
      if (vm === target) $('result').textContent = '=> ' + JSON.stringify(val) + ' (' + dt + ' ms)';
      return val;
    } catch (e) {
      if (vm === target && !target.stopped) {
        $('result').textContent = 'Error (' + (e.name || 'Error') + '): ' + (e.message || e);
      }
      return null;
    } finally {
      activeRuns = Math.max(0, activeRuns - 1);
      updateButtons();
    }
  }

  async function startVM(opts) {
    const gen = ++startGen;
    if (startAbort) { startAbort.abort(); startAbort = null; }
    const ac = typeof AbortController !== 'undefined' ? new AbortController() : null;
    startAbort = ac;
    if (vm) { vm.dispose(); vm = null; }

    observeLongTasks = false;
    longTasks = [];
    $('long-tasks').textContent = '0';
    $('world-frames').textContent = '0';
    setStatus('loading', 'Loading…');
    $('result').textContent = 'Starting Pharo VM in worker thread…';
    setPlaceholder('Loading Pharo World in worker…');

    const o = opts || {};
    const manifestUrl = o.manifestUrl !== undefined ? o.manifestUrl : 'manifest.json' + Q;
    const urlImage = new URLSearchParams(location.search).get('image') || undefined;
    const customImage = o.image && typeof o.image === 'object' ? o.image : null;
    let manifest = o.manifest || null;
    let firstFrameSeen = false;
    let started = null;

    try {
      if (!manifest && !customImage && manifestUrl) {
        manifest = await loadManifest(manifestUrl, ac ? ac.signal : null);
        if (gen !== startGen) return null;
      }
      const requestedId = typeof o.image === 'string' ? o.image : urlImage;
      let entry = !customImage && manifest ? selectManifestEntry(manifest, requestedId) : null;
      if (!entry && !customImage && !o.image && urlImage && manifest) {
        entry = selectManifestEntry(manifest, undefined);
      }
      const worldAvailable = !!(entry ? entry.world : manifest && manifest.world);
      const wantWorld = o.mode !== 'headless' && o.mode !== 'notebook' && o.canvas !== null &&
        (o.mode === 'world' || !!o.canvas || !!o.container || worldAvailable);
      const displayMode = wantWorld ? (o.displayMode || $('display-mode').value || 'main') : null;
      const resolvedImage = customImage || (typeof o.image === 'string' ? o.image : (entry && entry.id)) || undefined;
      const resolvedMode = o.mode || (wantWorld ? 'world' : 'headless');
      $('active-mode').textContent = displayMode || 'headless';
      if (!wantWorld) {
        setPlaceholder('This build has no world image — running headless in a worker.');
      }

      const startOpts = Object.assign({}, o, {
        manifestUrl,
        manifest: manifest || undefined,
        image: resolvedImage,
        container: o.container !== undefined ? o.container : (wantWorld && !o.canvas ? $('world-stage') : undefined),
        displayMode: displayMode || undefined,
        mode: resolvedMode,
        signal: ac ? ac.signal : o.signal,
        onProgress(info) {
          if (gen !== startGen) return;
          if (info && info.phase === 'fetch' && info.total) {
            const pct = Math.floor(100 * info.loaded / info.total);
            setStatus('loading', 'Loading ' + pct + '%');
            if (wantWorld) setPlaceholder('Loading Pharo World… ' + pct + '%');
          } else if (info && info.phase === 'boot') {
            setStatus('loading', 'Booting…');
            if (wantWorld) setPlaceholder('Booting Pharo World in worker…');
          }
          if (o.onProgress) o.onProgress(info);
        },
        onFrame(m) {
          if (gen !== startGen) return;
          if (!firstFrameSeen) {
            firstFrameSeen = true;
            setPlaceholder('');
          }
          const active = vm || started;
          if (active && active.stats) $('world-frames').textContent = String(active.stats.frames);
          if (o.onFrame) o.onFrame(m);
        },
        onExit(code) {
          if (gen !== startGen) return;
          setStatus('stopped', 'Exited (' + code + ')');
          setPlaceholder('VM exited (' + code + '). Click Reopen to start again.');
          if (o.onExit) o.onExit(code);
        },
        onStop() {
          if (gen !== startGen) return;
          setStatus('stopped', 'Stopped');
          setPlaceholder('VM worker terminated. Click Reopen to start a new VM.');
          if (o.onStop) o.onStop();
        },
        onCrash(msg) {
          if (gen !== startGen) return;
          setStatus('error', 'Crashed');
          setPlaceholder('VM crashed: ' + msg);
          $('result').textContent = 'VM crashed: ' + msg;
          if (o.onCrash) o.onCrash(msg);
        },
      });
      started = await PharoEmbed.startWorker(startOpts);

      if (gen !== startGen) { started.dispose(); return null; }
      vm = started;
      if (started.stats) $('world-frames').textContent = String(started.stats.frames);
      await started.whenOpen(120000);
      if (gen !== startGen || !started.isRunning) {
        if (vm === started) vm = null;
        started.dispose();
        return null;
      }
      setStatus('ready', wantWorld ? 'Running (worker, draw: ' + displayMode + ')' : 'Running (worker, headless)');
      observeLongTasks = true;
      if (o.autoRun !== false) await runCode($('st-code').value);
      if (gen !== startGen || !started.isRunning) return null;
      return started;
    } catch (e) {
      if (started) {
        if (vm === started) vm = null;
        started.dispose();
      }
      if (gen !== startGen || (e && e.name === 'AbortError')) return null;
      setStatus('error', 'Failed');
      setPlaceholder('Failed to start: ' + ((e && e.message) || e));
      $('result').textContent = 'Start failed: ' + ((e && e.message) || e);
      throw e;
    }
  }

  $('btn-run').addEventListener('click', () => runCode($('st-code').value));
  $('btn-busy').addEventListener('click', () => runCode('| t0 n | t0 := Time millisecondClockValue. n := 0. [ Time millisecondClockValue - t0 < 2000 ] whileTrue: [ n := n + 1 ]. Smalltalk garbageCollect. n'));
  $('btn-interrupt').addEventListener('click', () => { if (vm) vm.interrupt(); });
  $('btn-stop').addEventListener('click', () => {
    if (vm) {
      vm.stop();
      $('result').textContent = 'VM worker forcefully terminated.';
    }
  });
  $('btn-reopen').addEventListener('click', () => { startVM().catch(() => {}); });
  $('display-mode').addEventListener('change', () => { startVM().catch(() => {}); });

  window.PharoWorkerEmbedDemo = {
    get vm() { return vm; },
    get longTasks() { return longTasks.slice(); },
    start: startVM,
    run: runCode,
    stop() { if (vm) vm.stop(); },
    dispose() {
      startGen++;
      if (startAbort) { startAbort.abort(); startAbort = null; }
      if (vm) { vm.dispose(); vm = null; }
    },
  };

  if (!new URLSearchParams(location.search).has('manual')) {
    startVM().catch(() => {});
  } else {
    setStatus('stopped', 'Manual mode');
    setPlaceholder('Manual mode (?manual=1).');
  }
})();
