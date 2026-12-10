// embed.js - controller for the experimental main-thread embedding demo (embed.html)

(function () {
  'use strict';

  const BUILD = (document.querySelector('meta[name="pharo-build"]') || {}).content || '';
  const Q = BUILD && BUILD.indexOf('@') < 0 ? '?v=' + encodeURIComponent(BUILD) : '';
  const $ = id => document.getElementById(id);

  let vm = null;
  let startGen = 0;
  let startAbort = null;
  let longTasks = [];
  let activeRuns = 0;
  let runQueue = Promise.resolve();
  let cachedManifest = null;

  // Observe main-thread long tasks (>50 ms) after the VM becomes ready
  let observeLongTasks = false;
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
    } catch (e) { /* browser may not support longtask observer */ }
  }

  // rAF heartbeat to show main-thread responsiveness visually
  let rafFrames = 0, rafWindowStart = performance.now(), angle = 0;
  function tick(t) {
    rafFrames++;
    angle = (angle + 6) % 360;
    const p = $('pulse');
    if (p) p.style.opacity = String(0.35 + 0.65 * (0.5 + 0.5 * Math.sin(angle * Math.PI / 180)));
    if (t - rafWindowStart >= 500) {
      const fps = Math.round(rafFrames * 1000 / (t - rafWindowStart));
      $('raf-fps').textContent = String(fps);
      rafFrames = 0;
      rafWindowStart = t;
      if (vm && vm.bridge) $('handle-count').textContent = String(vm.bridge.handleCount);
      if (vm && vm.stats && $('world-frames')) $('world-frames').textContent = String(vm.stats.frames);
    }
    requestAnimationFrame(tick);
  }
  requestAnimationFrame(tick);

  function setWorldPlaceholder(text) {
    const el = $('world-placeholder');
    if (!el) return;
    if (text) {
      el.textContent = text;
      el.hidden = false;
    } else {
      el.hidden = true;
    }
  }

  function updateRunButtons() {
    const ready = $('status').dataset.state === 'ready';
    const busy = activeRuns > 0;
    const hasWorld = !!(vm && vm.isRunning && vm.mode === 'world');
    $('btn-run').disabled = !ready || busy;
    $('btn-gc').disabled = !ready || busy;
    $('btn-stop').disabled = !ready;
    if ($('btn-playground')) $('btn-playground').disabled = !ready || busy || !hasWorld;
  }

  function setStatus(state, text) {
    const el = $('status');
    el.dataset.state = state;
    el.textContent = text;
    updateRunButtons();
  }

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

  function playgroundSmalltalk(source) {
    const escaped = String(source || '').replace(/\r\n?/g, '\n').replace(/'/g, "''");
    return [
      '| sem err |',
      'sem := Semaphore new.',
      'err := nil.',
      'UIManager default defer: [',
      '  [ | area pad x y w h p win |',
      '    World submorphs copy do: [ :m | (m isKindOf: SystemWindow) ifTrue: [ m delete ] ].',
      '    area := (World respondsTo: #clearArea) ifTrue: [ World clearArea ] ifFalse: [ World bounds ].',
      '    pad := 12.',
      '    x := (area left + pad) rounded.',
      '    y := (area top + pad) rounded.',
      '    w := ((area width - (pad * 2)) max: 240) rounded.',
      '    h := ((area height - (pad * 2)) max: 160) rounded.',
      "    p := Smalltalk tools workspace openContents: '" + escaped + "'.",
      '    win := (p notNil and: [ p respondsTo: #window ]) ifTrue: [ p window ] ifFalse: [ nil ].',
      '    (win notNil and: [ (win respondsTo: #position:) and: [ win respondsTo: #extent: ] ]) ifFalse: [',
      "      win := World submorphs detect: [ :m | (m isKindOf: SystemWindow) and: [ m label asString includesSubstring: 'Playground' ] ] ifNone: [ nil ] ].",
      '    win ifNotNil: [',
      '      win position: x @ y.',
      '      win extent: w @ h ] ]',
      '    on: Error do: [ :e | err := e description ].',
      '  sem signal ].',
      'sem waitTimeoutSeconds: 15.',
      'err ifNotNil: [ self error: err ].',
      "'Playground opened'",
    ].join('\n');
  }

  function waitForFirstFrame(firstFramePromise, signal, timeoutMs) {
    return new Promise(resolve => {
      let done = false;
      let timer = 0;
      const finish = () => {
        if (done) return;
        done = true;
        if (timer) clearTimeout(timer);
        if (signal) signal.removeEventListener('abort', finish);
        resolve();
      };
      timer = setTimeout(finish, timeoutMs);
      if (signal) {
        if (signal.aborted) { finish(); return; }
        signal.addEventListener('abort', finish, { once: true });
      }
      firstFramePromise.then(finish, finish);
    });
  }

  function enqueueRun(targetVm, fn) {
    activeRuns++;
    updateRunButtons();
    const task = async () => {
      try {
        if (vm !== targetVm || !targetVm.isRunning) return null;
        return await fn();
      } finally {
        activeRuns = Math.max(0, activeRuns - 1);
        updateRunButtons();
      }
    };
    const p = runQueue.then(task, task);
    runQueue = p.catch(() => {});
    return p;
  }

  function runCode(source) {
    if (!vm || !vm.isRunning) {
      $('result').textContent = 'VM is not running. Click Reopen to start a new VM.';
      return Promise.resolve(null);
    }
    const targetVm = vm;
    return enqueueRun(targetVm, async () => {
      try {
        $('result').textContent = 'Running…';
        const val = await targetVm.call('eval', source);
        if (vm === targetVm) {
          $('result').textContent = '=> ' + JSON.stringify(val);
          if (vm.bridge) $('handle-count').textContent = String(vm.bridge.handleCount);
        }
        return val;
      } catch (e) {
        if (vm === targetVm) {
          $('result').textContent = 'Error (' + (e.name || 'Error') + '): ' + (e.message || e);
        }
        return null;
      }
    });
  }

  function openPlayground(source) {
    if (!vm || !vm.isRunning || vm.mode !== 'world') return Promise.resolve(null);
    const targetVm = vm;
    const code = source !== undefined ? source : $('st-code').value;
    return enqueueRun(targetVm, async () => {
      try {
        return await targetVm.call('eval', playgroundSmalltalk(code), { timeoutMs: 30000 });
      } catch (e) {
        if (vm === targetVm) console.warn('[embed] openPlayground:', e && e.message ? e.message : e);
        return null;
      }
    });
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
    if ($('world-frames')) $('world-frames').textContent = '0';
    setStatus('loading', 'Loading…');
    $('result').textContent = 'Starting Pharo on the main thread…';
    $('dom-stage').textContent = 'Waiting for Pharo…';
    setWorldPlaceholder('Loading Pharo World…');

    const sliceMs = Number($('slice-select').value) || 6;
    const o = opts || {};
    const manifestUrl = o.manifestUrl || 'manifest.json' + Q;
    const urlImage = new URLSearchParams(location.search).get('image') || undefined;
    const customImage = o.image && typeof o.image === 'object' ? o.image : null;
    let manifest = o.manifest || null;
    let started = null;
    let firstFrameSeen = false;
    let resolveFirstFrame = null;
    const firstFramePromise = new Promise(r => { resolveFirstFrame = r; });

    try {
      if (!manifest && !customImage) {
        manifest = await loadManifest(manifestUrl, ac ? ac.signal : null);
        if (gen !== startGen) return null;
      }
      const requestedId = typeof o.image === 'string' ? o.image : urlImage;
      let entry = !customImage ? selectManifestEntry(manifest, requestedId) : null;
      if (!entry && !customImage && !o.image && urlImage) {
        entry = selectManifestEntry(manifest, undefined);
      }
      const worldAvailable = !!(entry ? entry.world : manifest && manifest.world);
      const wantWorld = o.mode !== 'headless' && o.canvas !== null &&
        (o.mode === 'world' || !!o.canvas || !!o.container || worldAvailable);

      if (!wantWorld) {
        setWorldPlaceholder('This build has no world image — running headless on the main thread.');
      }

      const startOpts = Object.assign({
        manifestUrl,
        manifest: manifest || undefined,
        image: customImage || (typeof o.image === 'string' ? o.image : (entry && entry.id)) || undefined,
        container: wantWorld && !o.canvas && !o.container ? $('world-stage') : undefined,
        mode: wantWorld ? 'world' : 'headless',
        sliceMs,
        bridge: true,
        signal: ac ? ac.signal : undefined,
      }, o, {
        onProgress(info) {
          if (gen !== startGen) return;
          const { phase, loaded, total } = info || {};
          if (phase === 'fetch' && total) {
            const pct = Math.floor(100 * loaded / total);
            setStatus('loading', 'Loading ' + pct + '%');
            if (wantWorld) setWorldPlaceholder('Loading Pharo World… ' + pct + '%');
          } else if (phase === 'boot') {
            setStatus('loading', 'Booting…');
            if (wantWorld) setWorldPlaceholder('Booting Pharo World…');
          }
          if (o.onProgress) o.onProgress(info);
        },
        onFrame(m) {
          if (gen !== startGen) return;
          if (!firstFrameSeen) {
            firstFrameSeen = true;
            setWorldPlaceholder('');
            if (resolveFirstFrame) resolveFirstFrame();
          }
          const active = vm || started;
          if (active && active.stats && $('world-frames')) {
            $('world-frames').textContent = String(active.stats.frames);
          }
          if (o.onFrame) o.onFrame(m);
        },
        onExit(code) {
          if (gen !== startGen) return;
          if (resolveFirstFrame) resolveFirstFrame();
          setStatus('stopped', 'Stopped (' + code + ')');
          setWorldPlaceholder('VM exited (' + code + '). Click Reopen to start again.');
          if (o.onExit) o.onExit(code);
        },
        onStop() {
          if (gen !== startGen) return;
          if (resolveFirstFrame) resolveFirstFrame();
          setStatus('stopped', 'Stopped');
          if (o.onStop) o.onStop();
        },
        onCrash(msg) {
          if (gen !== startGen) return;
          if (resolveFirstFrame) resolveFirstFrame();
          setStatus('error', 'Crashed');
          setWorldPlaceholder('VM crashed: ' + msg);
          $('result').textContent = 'VM crashed: ' + msg;
          if (o.onCrash) o.onCrash(msg);
        },
      });

      started = await PharoEmbed.start(startOpts);
      if (gen !== startGen) {
        started.dispose();
        return null;
      }
      vm = started;
      if (started.stats && $('world-frames')) {
        $('world-frames').textContent = String(started.stats.frames);
      }
      await started.whenOpen(120000);
      if (gen !== startGen) {
        if (vm === started) vm = null;
        started.dispose();
        return null;
      }

      if (started.mode === 'world') {
        if (!firstFrameSeen && started.isRunning) {
          await waitForFirstFrame(firstFramePromise, ac ? ac.signal : null, 15000);
        }
        if (gen !== startGen || !started.isRunning) {
          if (vm === started) vm = null;
          started.dispose();
          return null;
        }
        if (o.autoPlayground !== false) {
          await openPlayground($('st-code').value);
        }
        if (gen !== startGen || !started.isRunning) {
          if (vm === started) vm = null;
          started.dispose();
          return null;
        }
      }

      if (o.autoRun !== false) {
        await runCode($('st-code').value);
      }
      if (gen !== startGen || !started.isRunning) return null;
      setStatus('ready', started.mode === 'world' ? 'Running (world, main thread)' : 'Running (main thread)');
      observeLongTasks = true;
      return vm;
    } catch (e) {
      if (started) {
        if (vm === started) vm = null;
        started.dispose();
      }
      if (gen !== startGen || (e && e.name === 'AbortError')) return null;
      setStatus('error', 'Failed');
      setWorldPlaceholder('Failed to start Pharo World.');
      $('result').textContent = 'Start failed: ' + ((e && e.message) || e);
      throw e;
    }
  }

  $('btn-run').addEventListener('click', () => runCode($('st-code').value));
  if ($('btn-playground')) {
    $('btn-playground').addEventListener('click', async () => {
      const res = await openPlayground($('st-code').value);
      if (res && vm && vm.isRunning) {
        $('result').textContent = '=> ' + JSON.stringify(res);
      }
    });
  }
  $('btn-gc').addEventListener('click', async () => {
    const res = await runCode('3 timesRepeat: [ Smalltalk garbageCollect. (Delay forMilliseconds: 30) wait ]. WebJS stats');
    if (res && vm && vm.bridge) $('handle-count').textContent = String(vm.bridge.handleCount);
  });
  $('btn-stop').addEventListener('click', () => {
    if (vm) {
      vm.stop();
      setStatus('stopped', 'Stopped');
      setWorldPlaceholder('VM stopped. Click Reopen to start a new Pharo World.');
      $('result').textContent = 'VM stopped cooperatively. DOM event listeners cleaned up.';
      $('handle-count').textContent = '0';
    }
  });
  $('btn-reopen').addEventListener('click', () => { startVM().catch(() => {}); });
  $('slice-select').addEventListener('change', () => {
    if (vm && vm.isRunning) vm.setSliceMs(Number($('slice-select').value) || 6);
  });

  window.PharoEmbedDemo = {
    get vm() { return vm; },
    get longTasks() { return longTasks.slice(); },
    resetLongTasks() { longTasks = []; $('long-tasks').textContent = '0'; },
    start: startVM,
    run: runCode,
    openPlayground,
    stop() { if (vm) vm.stop(); },
    dispose() {
      startGen++;
      if (startAbort) { startAbort.abort(); startAbort = null; }
      if (vm) { vm.dispose(); vm = null; }
    },
  };

  // Skip auto-boot when ?manual=1 is passed (for Playwright specs that construct custom PharoEmbed instances)
  if (!new URLSearchParams(location.search).has('manual')) {
    startVM().catch(() => {});
  } else {
    setStatus('stopped', 'Manual mode');
    setWorldPlaceholder('Manual mode (?manual=1).');
  }
})();
