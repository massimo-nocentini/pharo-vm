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
    }
    requestAnimationFrame(tick);
  }
  requestAnimationFrame(tick);

  function updateRunButtons() {
    const ready = $('status').dataset.state === 'ready';
    const busy = activeRuns > 0;
    $('btn-run').disabled = !ready || busy;
    $('btn-gc').disabled = !ready || busy;
    $('btn-stop').disabled = !ready;
  }

  function setStatus(state, text) {
    const el = $('status');
    el.dataset.state = state;
    el.textContent = text;
    updateRunButtons();
  }

  function runCode(source) {
    if (!vm || !vm.isRunning) {
      $('result').textContent = 'VM is not running. Click Reopen to start a new VM.';
      return Promise.resolve(null);
    }
    const targetVm = vm;
    activeRuns++;
    updateRunButtons();
    const task = async () => {
      try {
        if (vm !== targetVm || !targetVm.isRunning) return null;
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
      } finally {
        activeRuns = Math.max(0, activeRuns - 1);
        updateRunButtons();
      }
    };
    const p = runQueue.then(task, task);
    runQueue = p.catch(() => {});
    return p;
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
    setStatus('loading', 'Loading…');
    $('result').textContent = 'Starting Pharo on the main thread…';
    $('dom-stage').textContent = 'Waiting for Pharo…';
    const sliceMs = Number($('slice-select').value) || 6;
    let started = null;
    try {
      started = await PharoEmbed.start(Object.assign({
        manifestUrl: 'manifest.json' + Q,
        sliceMs,
        bridge: true,
        signal: ac ? ac.signal : undefined,
        onProgress({ phase, loaded, total }) {
          if (gen !== startGen) return;
          if (phase === 'fetch' && total) {
            setStatus('loading', 'Loading ' + Math.floor(100 * loaded / total) + '%');
          } else if (phase === 'boot') {
            setStatus('loading', 'Booting…');
          }
        },
        onExit(code) {
          if (gen !== startGen) return;
          setStatus('stopped', 'Stopped (' + code + ')');
        },
        onStop() {
          if (gen !== startGen) return;
          setStatus('stopped', 'Stopped');
        },
        onCrash(msg) {
          if (gen !== startGen) return;
          setStatus('error', 'Crashed');
          $('result').textContent = 'VM crashed: ' + msg;
        },
      }, opts || {}));
      if (gen !== startGen) {
        started.dispose();
        return null;
      }
      vm = started;
      await started.whenOpen(120000);
      if (gen !== startGen) {
        if (vm === started) vm = null;
        started.dispose();
        return null;
      }
      if (!opts || opts.autoRun !== false) {
        await runCode($('st-code').value);
      }
      if (gen !== startGen) return null;
      setStatus('ready', 'Running (main thread)');
      observeLongTasks = true;
      return vm;
    } catch (e) {
      if (started) {
        if (vm === started) vm = null;
        started.dispose();
      }
      if (gen !== startGen || (e && e.name === 'AbortError')) return null;
      setStatus('error', 'Failed');
      $('result').textContent = 'Start failed: ' + ((e && e.message) || e);
      throw e;
    }
  }

  $('btn-run').addEventListener('click', () => runCode($('st-code').value));
  $('btn-gc').addEventListener('click', async () => {
    const res = await runCode('3 timesRepeat: [ Smalltalk garbageCollect. (Delay forMilliseconds: 30) wait ]. WebJS stats');
    if (res && vm && vm.bridge) $('handle-count').textContent = String(vm.bridge.handleCount);
  });
  $('btn-stop').addEventListener('click', () => {
    if (vm) {
      vm.stop();
      setStatus('stopped', 'Stopped');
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
  }
})();
