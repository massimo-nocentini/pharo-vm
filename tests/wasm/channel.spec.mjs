// channel.spec.mjs - the command channel in the browser (Phase 4 item 1)
//
// usage: node channel.spec.mjs WEB_DIR
//
// A plain node script on tests/wasm/lib/pw.mjs, never a build dependency.
// 1. The world page (vm-worker.js files st/web-channel.st in at every boot,
//    in every mode): PharoWorld.call() answers, and the boot did not log the
//    channel's source to the .changes; the round trip and the throughput of
//    #now, #fork and #ui calls in the idle world, in a world that animates a
//    morph, while the UI process loops for 3 s, while a user process loops
//    at 40 for 3 s; #ui handlers that fail leave the UI process as it was
//    (C2 of agy's counter-review), also when their caller cancelled them
//    first (F4 of the adversarial review); Stop leaves a call that loops
//    alone (the user's decision 2: OSWebDriver>>#processToInterrupt); a
//    world saved with a handler of the user's boots with it, and one
//    dispatcher; a worker that fails (error, messageerror) rejects the calls
//    (agy's M5);
//    the CPU of the browser's processes over 10 s of an idle world, with and
//    without the channel (a manifest without st/web-channel.st, and the
//    channel that the site's image opens anyway closed).
// 2. The Console page (index.html): PharoConsole.call answers, Stop ends the
//    REPL's evaluation and leaves a call that sleeps alone (decision 2),
//    Restart rejects the calls that wait and gives a new client; its
//    Notebook tab: PharoNotebook.call rejects before the kernel starts, then
//    answers from the kernel's image, not the Console's.
//    The Console's worker (vm-worker.js, mode console) driven from the page
//    with channel-client.js, as page.js would: the round trip, the
//    throughput, the REPL next to the calls, and payloads that are not bytes
//    (agy's M5); the notebook's worker (mode notebook) opens the channel
//    too.
// 3. With CHANNEL_SPEC_IMAGES (directories separated by ':', each with one
//    .image, its .changes and one .sources: e.g. Pharo 13, 14, 15, the
//    batteries image), each image opened (an upload) in a Console worker
//    answers calls.
// Prints the measures as '# ' lines.

import fs from 'node:fs';
import http from 'node:http';
import path from 'node:path';
import { run } from './lib/pw.mjs';

const quick = process.argv.includes('--quick');

// the CPU time (ms) of every process of the browser, from /proc (Linux)
function browserCpuMs() {
  let ticks = 0;
  for (const pid of fs.readdirSync('/proc').filter(p => /^\d+$/.test(p))) {
    try {
      const cmd = fs.readFileSync(`/proc/${pid}/cmdline`, 'utf8');
      if (!/chrom/i.test(cmd) || !/ms-playwright|playwright/.test(cmd)) continue;
      const f = fs.readFileSync(`/proc/${pid}/stat`, 'utf8').split(') ')[1].split(' ');
      ticks += Number(f[11]) + Number(f[12]);     // utime, stime
    } catch (e) { /* gone */ }
  }
  return ticks * 10;                              // USER_HZ 100
}

await run(async t => {
  const { check, assert, base, page } = t;
  const sleep = ms => new Promise(r => setTimeout(r, ms));
  // the workers of the page, for the checks that play a failing worker
  await page.addInitScript(() => {
    const W = self.Worker;
    self.__workers = [];
    self.Worker = class extends W { constructor(...a) { super(...a); self.__workers.push(this); } };
  });

  // in the page: n sequential calls, answering their stats
  const seq = (op, args, n) => page.evaluate(async ([op, args, n]) => {
    const xs = [];
    for (let i = 0; i < n; i++) { const t = performance.now(); await PharoWorld.call(op, args); xs.push(performance.now() - t); }
    xs.sort((a, b) => a - b);
    const q = p => xs[Math.min(xs.length - 1, Math.floor(p * xs.length))];
    return `n=${n} median=${q(0.5).toFixed(2)} p90=${q(0.9).toFixed(2)} p99=${q(0.99).toFixed(2)} max=${xs[xs.length - 1].toFixed(2)} ms`;
  }, [op, args, n]);
  const flight = (op, inflight, total) => page.evaluate(async ([op, inflight, total]) => {
    let sent = 0, done = 0;
    const t = performance.now();
    await new Promise((resolve, reject) => {
      const more = () => {
        while (sent < total && sent - done < inflight) {
          sent++;
          PharoWorld.call(op, sent).then(() => { done++; if (done === total) resolve(); else more(); }, reject);
        }
      };
      more();
    });
    return Math.round(total / ((performance.now() - t) / 1000));
  }, [op, inflight, total]);
  const N = quick ? 50 : 300;

  await check('the world opens the channel: PharoWorld.call answers', async () => {
    const t0 = Date.now();
    await page.goto(base + 'world.html');
    await page.waitForFunction(() => window.PharoWorld && window.PharoWorld.stats.frames > 0, null, { timeout: 180000 });
    const v = await page.evaluate(() => PharoWorld.call('ping', 42, { timeoutMs: 120000 }));
    assert(v === 42, 'ping ' + v);
    console.log(`#   world: first answer ${Date.now() - t0} ms after the goto`);
    assert(await page.evaluate(() => PharoWorld.call('eval', '3 + 4')) === 7, 'eval');
    const e = await page.evaluate(() => PharoWorld.call('eval', '1/0').then(() => 'resolved', e => e.name));
    assert(e === 'ZeroDivide', 'rejection ' + e);
    const open = await page.evaluate(() => PharoWorld.channel.whenOpen(1000).then(() => PharoWorld.channel.isOpen));
    assert(open === true, 'whenOpen, isOpen');
  });

  await check('world: the channel was filed in quietly (the .changes did not grow with its source), once', async () => {
    const shipped = (t.manifest.files.find(f => f.path === 'Pharo.changes') || {}).size;
    const size = await page.evaluate(() => PharoWorld.readFile('/pharo/Pharo.changes').then(d => d.length));
    const r = await page.evaluate(() => PharoWorld.call('eval', `{ (Process allSubInstances select: [ :p |
      p isTerminated not and: [ p name = 'WebChannel dispatcher' ] ]) size. Smalltalk at: #WebChannel ifPresent: [ :c | c name ] }`));
    console.log(`#   world: .changes ${shipped} -> ${size} bytes at boot; dispatchers, class: ${JSON.stringify(r)}`);
    assert(size - shipped < 1024, 'the .changes grew by ' + (size - shipped));
    assert(JSON.stringify(r) === '[1,"WebChannel"]', 'dispatchers ' + JSON.stringify(r));
  });

  await check('world: round trip and throughput, idle', async () => {
    for (const op of ['ping', 'ping-fork', 'ping-ui']) console.log(`#   world idle ${op}: ${await seq(op, 1, N)}`);
    for (const [op, k] of [['ping', 1], ['ping', 16], ['ping', 256], ['ping-fork', 256], ['ping-ui', 16]])
      console.log(`#   world idle ${op} ${k} in flight: ${await flight(op, k, quick ? 500 : 3000)} calls/s`);
  });

  await check('world: round trip while a morph animates (the world redraws every cycle)', async () => {
    await page.evaluate(() => PharoWorld.call('eval', `
      | m | m := Morph new color: Color red; extent: 40@40; position: 100@100; openInWorld.
      Smalltalk at: #ChannelSpecMorph put: m.
      [ 600 timesRepeat: [ m position: m position + (1@0). (Delay forMilliseconds: 10) wait ]. m delete ] forkAt: 40.
      1`));
    await sleep(200);
    const f0 = await page.evaluate(() => PharoWorld.stats.frames);
    for (const op of ['ping', 'ping-fork', 'ping-ui']) console.log(`#   world animating ${op}: ${await seq(op, 1, quick ? 30 : 100)}`);
    const f1 = await page.evaluate(() => PharoWorld.stats.frames);
    console.log(`#   (frames meanwhile: ${f1 - f0})`);
  });

  await check('world: while the UI process loops for 3 s (#now answers, #ui waits)', async () => {
    const r = await page.evaluate(async () => {
      await PharoWorld.call('eval', `UIManager default defer: [ | t | t := Time millisecondClockValue.
        [ Time millisecondClockValue - t < 3000 ] whileTrue ]. 1`);
      await new Promise(r => setTimeout(r, 300));
      const out = {};
      for (const op of ['ping', 'ping-fork', 'ping-ui']) {
        const t = performance.now();
        await PharoWorld.call(op, 1, { timeoutMs: 10000 }).catch(e => e.name);
        out[op] = (performance.now() - t).toFixed(1);
      }
      return out;
    });
    console.log(`#   world, UI loops 3 s: ${JSON.stringify(r)} ms`);
    await sleep(3000);
  });

  await check('world: while a user process loops at 40 for 3 s', async () => {
    const r = await page.evaluate(async () => {
      await PharoWorld.call('eval', `[ | t | t := Time millisecondClockValue.
        [ Time millisecondClockValue - t < 3000 ] whileTrue ] forkAt: 40. 1`);
      await new Promise(r => setTimeout(r, 300));
      const out = {};
      for (const op of ['ping', 'ping-fork', 'ping-ui']) {
        const xs = [];
        for (let i = 0; i < 5; i++) {
          const t = performance.now();
          await PharoWorld.call(op, 1, { timeoutMs: 10000 }).catch(e => e.name);
          xs.push((performance.now() - t).toFixed(1));
        }
        out[op] = xs.join(' ');
      }
      return out;
    });
    console.log(`#   world, user loop at 40: ${JSON.stringify(r)} ms`);
    await sleep(3000);
  });

  await check('world: a #ui handler that fails is answered, and the UI process stays itself, at 40 (C2)', async () => {
    const r = await page.evaluate(async () => {
      await PharoWorld.call('eval', `WebChannel at: 'ui-proto' mode: #ui put: [ :a | ProtoObject new ].
        WebChannel at: 'ui-exception' mode: #ui put: [ :a | Exception new signal: 'boom' ].
        WebChannel at: 'ui-info' mode: #ui put: [ :a | { Processor activeProcess priority. Processor activeProcess name asString. Processor activeProcess identityHash } ].
        true`, { timeoutMs: 10000 });
      const out = {};
      out.before = await PharoWorld.call('ui-info', null, { timeoutMs: 10000 }).catch(e => e.name);
      out.proto = await PharoWorld.call('ui-proto', null, { timeoutMs: 10000 }).then(() => 'resolved', e => e.name);
      out.exception = await PharoWorld.call('ui-exception', null, { timeoutMs: 10000 }).then(() => 'resolved', e => e.name);
      out.after = await PharoWorld.call('ui-info', null, { timeoutMs: 10000 }).catch(e => e.name);
      out.at41 = await PharoWorld.call('eval', `(Process allSubInstances select: [ :p | p isTerminated not and: [ p priority = 41 ] ])
        asArray collect: [ :p | p name asString ]`, { timeoutMs: 10000 }).catch(e => e.name);
      return out;
    });
    console.log(`#   world #ui failures: ${JSON.stringify(r)}`);
    assert(r.proto === 'SerializationError' && r.exception === 'Exception', 'rejections ' + JSON.stringify(r));
    assert(Array.isArray(r.before) && r.before[0] === 40 && r.before[1] === 'Morphic UI Process', 'before ' + JSON.stringify(r.before));
    assert(JSON.stringify(r.after) === JSON.stringify(r.before), 'the UI process changed: ' + JSON.stringify(r));
    assert(JSON.stringify(r.at41) === '["WebChannel dispatcher"]', 'at 41: ' + JSON.stringify(r.at41));
  });

  await check('review F4: a #ui call that its caller cancelled while the UI process ran it still catches its error: no debugger, the same UI process', async () => {
    const r = await page.evaluate(async () => {
      await PharoWorld.call('eval', `WebChannel at: 'ui-late-error' mode: #ui put: [ :ms | (Delay forMilliseconds: ms) wait. 1 / 0 ]. true`, { timeoutMs: 10000 });
      const state = `{ (World submorphs select: [ :m | m isSystemWindow ]) collect: [ :w | w label asString ]. UIManager default uiProcess identityHash }`;
      const out = {};
      out.before = await PharoWorld.call('eval', state, { timeoutMs: 10000 }).catch(e => e.name);
      out.late = await PharoWorld.call('ui-late-error', 800, { timeoutMs: 200 }).then(() => 'resolved', e => e.name);
      await new Promise(r => setTimeout(r, 2000));
      out.after = await PharoWorld.call('eval', state, { timeoutMs: 10000 }).catch(e => e.name);
      out.ping = await PharoWorld.call('ping-ui', 1, { timeoutMs: 10000 }).catch(e => e.name);
      return out;
    });
    console.log(`#   world, a #ui call cancelled before its error: ${JSON.stringify(r)}`);
    assert(r.late === 'TimeoutError', 'the call ' + r.late);
    assert(Array.isArray(r.before) && JSON.stringify(r.after) === JSON.stringify(r.before), 'the world changed: ' + JSON.stringify(r));
    assert(r.ping === 1, 'ping-ui after ' + r.ping);
  });

  await check('world: Stop leaves the channel alone: a call that loops ends with its value, the dispatcher answers (decision 2)', async () => {
    // the UI process waits on a semaphore (not on a Delay, which a loop
    // makes ready to run): Stop then looks for the busy process, which was
    // the call's on the spike (its debugger opened, the call timed out)
    await page.evaluate(() => PharoWorld.call('eval', `WebChannel at: 'spin' put: [ :ms | | t |
      t := Time millisecondClockValue. [ Time millisecondClockValue - t < ms ] whileTrue. ms ].
      Smalltalk at: #ChannelSpecSemaphore put: Semaphore new.
      UIManager default defer: [ (Smalltalk at: #ChannelSpecSemaphore) wait ].
      true`, { timeoutMs: 10000 }));
    await sleep(300);
    const spin = page.evaluate(() => PharoWorld.call('spin', 2500, { timeoutMs: 15000 }).then(v => v, e => e.name));
    await sleep(500);
    await page.click('#stop');
    const v = await spin;
    await page.evaluate(() => PharoWorld.call('eval', `(Smalltalk at: #ChannelSpecSemaphore) signal. true`, { timeoutMs: 10000 }));
    const after = await page.evaluate(async () => ({
      ping: await PharoWorld.call('ping', 5, { timeoutMs: 5000 }).catch(e => e.name),
      stats: await PharoWorld.call('stats', null, { timeoutMs: 5000 }).catch(e => e.name),
    }));
    console.log(`#   world Stop during a call: ${JSON.stringify(v)}, then ${JSON.stringify(after)}`);
    assert(v === 2500, 'the call: ' + v);
    assert(after.ping === 5 && after.stats.running === 0, JSON.stringify(after));
    // close the debugger that Stop opened on another process
    await page.evaluate(() => PharoWorld.call('eval', `(World submorphs select: [ :m | m isSystemWindow ]) do: [ :w | w delete ]. true`, { timeoutMs: 10000 }).catch(() => null));
  });

  await check('agy round 2 M4: Stop leaves alone the cleanup of a call that its caller cancelled (WebChannel cancel): it ends, and no debugger opens on it', async () => {
    // as above, the UI process waits on a semaphore: Stop looks for the busy
    // process, which was the cancelled call's (its ensure: loops) before
    const windows = `((World submorphs select: [ :m | m isSystemWindow ]) collect: [ :w | w label asString ]) asArray`;
    const before = await page.evaluate(w => PharoWorld.call('eval', `WebChannel at: 'spin-cleanup' put: [ :ms | [ (Delay forSeconds: 30) wait ] ensure: [ | t |
      t := Time millisecondClockValue. [ Time millisecondClockValue - t < ms ] whileTrue. Smalltalk at: #ChannelSpecCleanup put: true ] ].
      Smalltalk at: #ChannelSpecCleanup put: false.
      Smalltalk at: #ChannelSpecSemaphore put: Semaphore new.
      UIManager default defer: [ (Smalltalk at: #ChannelSpecSemaphore) wait ].
      ${w}`, { timeoutMs: 10000 }), windows);
    await sleep(300);
    const cancelled = await page.evaluate(() => PharoWorld.call('spin-cleanup', 2500, { timeoutMs: 200 }).then(() => 'resolved', e => e.name));
    await sleep(300);
    const procs = (await page.evaluate(() => PharoWorld.call('processes', null, { timeoutMs: 5000 }))).map(p => p[0]).filter(n => /^WebChannel/.test(n));
    await page.click('#stop');
    await sleep(3000);
    await page.evaluate(() => PharoWorld.call('eval', `(Smalltalk at: #ChannelSpecSemaphore) signal. true`, { timeoutMs: 10000 }));
    const after = await page.evaluate(w => PharoWorld.call('eval', `{ Smalltalk at: #ChannelSpecCleanup. ${w} }`, { timeoutMs: 10000 }), windows);
    const opened = after[1].filter(l => !before.includes(l));
    console.log(`#   world Stop during the cleanup of a cancelled call: ${JSON.stringify({ cancelled, procs, done: after[0], opened })}`);
    assert(cancelled === 'TimeoutError', 'the call ' + cancelled);
    assert(procs.includes('WebChannel cancel'), 'no WebChannel cancel: ' + JSON.stringify(procs));
    assert(after[0] === true, 'the cleanup did not end: ' + JSON.stringify(after));
    assert(!opened.some(l => /millisecondClockValue|spin-cleanup/.test(l)), 'a debugger on the cleanup: ' + JSON.stringify(opened));
    // close the debugger that Stop opened on another process
    await page.evaluate(() => PharoWorld.call('eval', `(World submorphs select: [ :m | m isSystemWindow ]) do: [ :w | w delete ]. true`, { timeoutMs: 10000 }).catch(() => null));
  });

  await check('world: saved with a handler of the user\'s, it boots with it and one dispatcher', async () => {
    assert(await page.evaluate(() => PharoWorld.call('eval', `WebChannel at: 'spec-mine' put: [ :a | 'mine ' , a printString ]. true`,
                                                     { timeoutMs: 10000 })) === true, 'registered');
    await page.click('#save');
    await page.waitForFunction(() => /saved in this browser/.test(document.getElementById('notice-text').textContent) &&
                               !document.getElementById('notice').hidden, null, { timeout: 120000 });
    const dialog = d => d.accept();
    page.on('dialog', dialog);
    try {
      await page.reload();
      await page.waitForFunction(() => window.PharoWorld && window.PharoWorld.stats.frames > 0, null, { timeout: 120000 });
    } finally { page.off('dialog', dialog); }
    assert(/Started the image saved in this browser/.test(await page.textContent('#notice-text')), 'booted the saved image');
    const r = await page.evaluate(async () => ({
      mine: await PharoWorld.call('spec-mine', 3, { timeoutMs: 60000 }).catch(e => e.name),
      stats: await PharoWorld.call('stats', null, { timeoutMs: 10000 }).catch(e => e.name),
      dispatchers: await PharoWorld.call('eval', `(Process allSubInstances select: [ :p |
        p isTerminated not and: [ p name = 'WebChannel dispatcher' ] ]) size`, { timeoutMs: 10000 }).catch(e => e.name),
    }));
    console.log(`#   world saved and booted again: ${JSON.stringify(r)}`);
    assert(r.mine === 'mine 3' && r.dispatchers === 1 && r.stats.running === 0, JSON.stringify(r));
  });

  await check('M5: a world whose worker fails (error, messageerror) rejects the calls that wait (VMExitedError), and those after', async () => {
    for (const event of ['onerror', 'onmessageerror']) {
      if (event !== 'onerror') {
        await page.goto(base + 'world.html');
        await page.waitForFunction(() => window.PharoWorld && window.PharoWorld.stats.frames > 0, null, { timeout: 180000 });
      }
      const r = await page.evaluate(async event => {
        await PharoWorld.channel.whenOpen(60000);
        const waiting = PharoWorld.call('sleep', 60000).then(() => 'resolved', e => e.name);
        const opening = PharoWorld.channel.whenOpen(60000).then(() => 'open', e => e.name);
        await new Promise(r => setTimeout(r, 100));
        const w = self.__workers[self.__workers.length - 1];
        // as the browser does: an uncaught error of the worker, a message that cannot be decoded
        w[event](event === 'onerror' ? new ErrorEvent('error', { message: 'channel.spec: a failing worker', cancelable: true }) : new MessageEvent('messageerror'));
        const t = performance.now();
        const out = { waiting: await Promise.race([waiting, new Promise(r => setTimeout(() => r('still waiting'), 5000))]) };
        out.ms = Math.round(performance.now() - t);
        out.opening = await opening;
        out.after = await PharoWorld.call('ping', 1).then(() => 'resolved', e => e.name);
        return out;
      }, event);
      console.log(`#   world, ${event}: ${JSON.stringify(r)}`);
      assert(r.waiting === 'VMExitedError' && r.after === 'VMExitedError' && r.opening === 'open', event + ' ' + JSON.stringify(r));
    }
    // (the fatal notices are the checks')
    t.errors.length = 0;
  });

  await check('world: CPU of the browser over 10 s idle, with and without the channel', async () => {
    const measure = async () => { await sleep(3000); const a = browserCpuMs(); await sleep(10000); return browserCpuMs() - a; };
    await page.goto(base + 'world.html?fresh=' + encodeURIComponent(t.manifest.imageId || 'p12'));
    await page.waitForFunction(() => window.PharoWorld && window.PharoWorld.stats.frames > 0, null, { timeout: 180000 });
    const withIt = await measure();
    // a site without st/web-channel.st: the worker loads nothing, but the
    // site's image, which prepare-web-image.st prepared with the channel,
    // opens it in its startUp:; closed (WebChannel stop) for the measure
    t.manifestOverride.st = (t.manifest.st || []).filter(p => !/web-channel\.st$/.test(p));
    try {
      await page.goto(base + 'world.html?fresh=' + encodeURIComponent(t.manifest.imageId || 'p12'));
      await page.waitForFunction(() => window.PharoWorld && window.PharoWorld.stats.frames > 0, null, { timeout: 180000 });
      const none = await page.evaluate(async () => {
        const open = await PharoWorld.call('eval', '[ WebChannel stop ] fork. true', { timeoutMs: 30000 }).then(v => v, e => e.name);
        await new Promise(r => setTimeout(r, 500));
        return [open, await PharoWorld.call('ping', 1, { timeoutMs: 3000 }).then(() => 'answered', e => e.name)];
      });
      assert(JSON.stringify(none) === '[true,"ChannelClosedError"]', 'without the file: ' + JSON.stringify(none));
      const without = await measure();
      console.log(`#   CPU of the browser in 10 s of an idle world (one run each, noisy): ${withIt} ms with the channel, ${without} ms without`);
    } finally { delete t.manifestOverride.st; }
  });

  // the Console page (page.js) and its Notebook tab (notebook.js, nb-kernel.js): M3's clients
  const consoleUrl = base + 'index.html?fresh=' + encodeURIComponent(t.manifest.imageId || 'p12');
  const prompt = () => page.waitForFunction(() => document.getElementById('status').dataset.state === 'waiting' &&
    /(^|\n)st> $/.test(document.getElementById('term').textContent), null, { timeout: 180000 });

  await check('the Console page: PharoConsole.call answers; Stop ends the REPL\'s evaluation and leaves a call alone; Restart rejects the calls that wait', async () => {
    await page.goto(consoleUrl);
    await prompt();
    const r = await page.evaluate(async () => {
      await PharoConsole.channel.whenOpen(60000);
      return { isOpen: PharoConsole.channel.isOpen, ping: await PharoConsole.call('ping', [1, 'two']),
               eval: await PharoConsole.call('eval', '3 + 4'),
               error: await PharoConsole.call('eval', '1/0').then(() => 'resolved', e => e.name) };
    });
    assert(JSON.stringify(r) === '{"isOpen":true,"ping":[1,"two"],"eval":7,"error":"ZeroDivide"}', JSON.stringify(r));
    // Stop (decision 2): the REPL loops at 40 while a call sleeps
    const at = await page.$eval('#term', e => e.textContent.length);
    await page.fill('#line', '| t | t := Time millisecondClockValue. [ Time millisecondClockValue - t < 30000 ] whileTrue. #looped');
    await page.press('#line', 'Enter');
    await page.waitForFunction(() => /^(running|busy)$/.test(document.getElementById('status').dataset.state));
    await page.evaluate(() => { self.__sleep = PharoConsole.call('sleep', 2000, { timeoutMs: 20000 }).then(v => v, e => e.name); });
    await sleep(500);
    const pending = await page.evaluate(() => PharoConsole.channel.pendingCount);
    const t0 = Date.now();
    await page.click('#stop');
    await page.waitForFunction(at => /\nst> $/.test(document.getElementById('term').textContent.slice(at)), at, { timeout: 20000 });
    const stopped = Date.now() - t0;
    const slept = await page.evaluate(() => self.__sleep);
    const tail = await page.$eval('#term', (e, at) => e.textContent.slice(at), at);
    console.log(`#   console: Stop ended the evaluation in ${stopped} ms; the call that slept answered ${JSON.stringify(slept)}`);
    // (the input is echoed: the value would be a line of its own)
    assert(pending === 1 && slept === 2000 && !/\n#looped\n/.test(tail) && /Interrupted/.test(tail),
           JSON.stringify({ pending, slept, tail: tail.slice(-300) }));
    // Restart: a new VM, a new client; the call of before rejects
    const after = await page.evaluate(async () => {
      const old = PharoConsole.channel;
      const waiting = PharoConsole.call('sleep', 60000).then(() => 'resolved', e => e.name);
      await new Promise(r => setTimeout(r, 200));
      document.getElementById('restart').click();
      const out = { waiting: await Promise.race([waiting, new Promise(r => setTimeout(() => r('still waiting'), 5000))]) };
      await PharoConsole.channel.whenOpen(120000);
      out.fresh = PharoConsole.channel !== old;
      out.ping = await PharoConsole.call('ping', 'again');
      out.old = await old.call('ping', 1).then(() => 'resolved', e => e.name);
      return out;
    });
    assert(JSON.stringify(after) === '{"waiting":"VMExitedError","fresh":true,"ping":"again","old":"VMExitedError"}', JSON.stringify(after));
    await prompt();
  });

  await check('the Notebook tab: no kernel, no call; then PharoNotebook.call answers from the kernel\'s own image', async () => {
    const before = await page.evaluate(() => PharoNotebook.call('ping', 1).then(() => 'resolved', e => e.name));
    assert(before === 'VMExitedError', 'before the kernel: ' + before);
    await page.evaluate(() => PharoConsole.call('eval', "Smalltalk at: #ChannelSpecWhere put: 'console'. 1"));
    await page.click('#tab-notebook');
    const r = await page.evaluate(async () => {
      const t0 = performance.now();
      while (!PharoNotebook.channel && performance.now() - t0 < 60000) await new Promise(r => setTimeout(r, 50));
      await PharoNotebook.channel.whenOpen(180000);
      return { open: Math.round(performance.now() - t0), ping: await PharoNotebook.call('ping', { nb: true }),
               where: await PharoNotebook.call('eval', "Smalltalk at: #ChannelSpecWhere ifAbsent: [ 'kernel' ]"),
               console: await PharoConsole.call('eval', "Smalltalk at: #ChannelSpecWhere ifAbsent: [ 'kernel' ]"),
               fork: await PharoNotebook.call('ping-fork', 'f') };
    });
    console.log(`#   notebook tab: the kernel's channel open ${r.open} ms after the click`);
    assert(JSON.stringify(r.ping) === '{"nb":true}' && r.where === 'kernel' && r.console === 'console' && r.fork === 'f', JSON.stringify(r));
    await page.click('#tab-console');
  });

  await check('the Console worker driven by channel-client.js (as page.js would)', async () => {
    const r = await page.evaluate(async ([N, quick]) => {
      const w = new Worker('vm-worker.js');
      const out = { text: '' };
      const ch = PharoChannel.overWorker((m, transfer) => w.postMessage(m, transfer || []));
      const raw = new Map();            // the replies of the calls posted by hand
      w.onmessage = e => {
        const m = e.data;
        if (m.type === 'reply' && typeof m.id === 'string') { raw.set(m.id, m); return; }
        if (ch.handle(m)) return;
        if (m.type === 'output') { out.text += m.text || ''; w.postMessage({ type: 'ack', chars: (m.text || '').length }); }
      };
      w.postMessage({ type: 'init', manifestUrl: 'manifest.json', mode: 'console', persist: false });
      const t0 = performance.now();
      out.first = await ch.call('ping', 1, { timeoutMs: 120000 });
      out.open = Math.round(performance.now() - t0);
      out.isOpen = ch.isOpen;
      // payloads that are not bytes: a reply (TypeError), not an uncaught
      // RangeError of the worker (agy's M5: new Uint8Array(1e12))
      w.postMessage({ type: 'call', id: 'number', payload: 1e12, timeoutMs: 0 });
      w.postMessage({ type: 'call', id: 'object', payload: { op: 'ping' }, timeoutMs: 0 });
      w.postMessage({ type: 'call', id: 'string', payload: '{"op":"ping","args":"s"}', timeoutMs: 0 });
      const t1 = performance.now();
      while (raw.size < 3 && performance.now() - t1 < 10000) await new Promise(r => setTimeout(r, 20));
      out.raw = ['number', 'object', 'string'].map(id => raw.has(id) ? (raw.get(id).error ? raw.get(id).error.name : raw.get(id).status) : 'none');
      const xs = [];
      for (let i = 0; i < N; i++) { const t = performance.now(); await ch.call('ping', i); xs.push(performance.now() - t); }
      xs.sort((a, b) => a - b);
      out.ping = `median=${xs[xs.length >> 1].toFixed(2)} p90=${xs[Math.floor(0.9 * xs.length)].toFixed(2)} max=${xs[xs.length - 1].toFixed(2)} ms`;
      let t = performance.now();
      const total = quick ? 500 : 3000;
      await Promise.all(Array.from({ length: total }, (_, i) => ch.call('ping', i)));
      out.burst = Math.round(total / ((performance.now() - t) / 1000));
      // the REPL next to the calls
      w.postMessage({ type: 'input', text: '6 * 7\n' });
      const forks = await Promise.all(Array.from({ length: 50 }, (_, i) => ch.call('ping-fork', i)));
      out.forks = forks.length;
      t = performance.now();
      while (!/42\n/.test(out.text) && performance.now() - t < 20000) await new Promise(r => setTimeout(r, 20));
      out.repl = /42\n/.test(out.text);
      w.terminate();
      ch.fail('terminated');
      return out;
    }, [N, quick]);
    console.log(`#   console worker: open+first call ${r.open} ms; ping ${r.ping}; ${r.burst} calls/s all in flight`);
    assert(r.first === 1 && r.forks === 50 && r.repl && r.isOpen === true, JSON.stringify(r));
    assert(JSON.stringify(r.raw) === '["TypeError","TypeError",0]', 'payloads ' + JSON.stringify(r.raw));
  });

  // a worker of mode, booting the upload of the files at urls (or the
  // site's image): the version of Pharo, a ping and a #fork call, and the
  // output of the boot
  const inWorker = (mode, urls) => page.evaluate(async ([mode, urls]) => {
    const w = new Worker('vm-worker.js');
    const out = { text: '' };
    const ch = PharoChannel.overWorker(m => w.postMessage(m));
    w.onmessage = e => {
      const m = e.data;
      if (ch.handle(m)) return;
      if (m.type === 'output') { out.text += m.text || ''; w.postMessage({ type: 'ack', chars: (m.text || '').length }); }
      if (m.type === 'crash' || m.type === 'exit') out.ended = m.type + ' ' + (m.message || m.code);
    };
    const init = { type: 'init', manifestUrl: 'manifest.json', mode, persist: false };
    if (urls) {
      const blob = async url => (await fetch(url)).blob();
      init.upload = { name: 'spec', image: await blob(urls.image), changes: await blob(urls.changes),
                      sources: { name: urls.sourcesName, data: new Uint8Array(await (await blob(urls.sources)).arrayBuffer()) } };
    }
    w.postMessage(init);
    const t0 = performance.now();
    try {
      out.version = await ch.call('eval', 'SystemVersion current major', { timeoutMs: 180000 });
      out.open = Math.round(performance.now() - t0);
      out.ping = await ch.call('ping', 'p', { timeoutMs: 10000 });
      out.fork = await ch.call('ping-fork', 'f', { timeoutMs: 10000 });
    } catch (e) { out.error = e.name + ': ' + e.message; }
    w.terminate();
    ch.fail('terminated');
    out.text = out.text.slice(-300);
    return out;
  }, [mode, urls]);

  await check('the notebook worker opens the channel too', async () => {
    const r = await inWorker('notebook', null);
    console.log(`#   notebook worker: Pharo ${r.version}, open+first call ${r.open} ms`);
    assert(r.ping === 'p' && r.fork === 'f' && !r.error, JSON.stringify(r));
  });

  // the files of the images, from a server of their own, which the page
  // reaches through routes of its origin (the site's CSP allows no other;
  // a fulfill of a route carries no 80 MB image)
  const dirs = (process.env.CHANNEL_SPEC_IMAGES || '').split(':').filter(Boolean);
  const files = new Map();
  const side = http.createServer((req, res) => {
    const f = files.get(new URL(req.url, 'http://x').pathname);
    if (!f) { res.writeHead(404); res.end(); return; }
    res.writeHead(200, { 'Content-Type': 'application/octet-stream', 'Content-Length': fs.statSync(f).size });
    fs.createReadStream(f).pipe(res);
  });
  if (dirs.length) await new Promise(r => side.listen(0, '127.0.0.1', r));
  for (const dir of dirs) {
    const one = ext => {
      const names = fs.readdirSync(dir).filter(f => f.endsWith(ext));
      if (names.length !== 1) throw new Error(`expected one ${ext} in ${dir}: ${names}`);
      return names[0];
    };
    const image = one('.image'), sources = one('.sources'), changes = image.replace(/\.image$/, '.changes');
    const urls = { sourcesName: sources };
    for (const [k, f] of [['image', image], ['changes', changes], ['sources', sources]]) {
      urls[k] = '/__channel_spec__/' + (files.size + 1) + '/' + encodeURIComponent(f);
      files.set(urls[k], path.join(dir, f));
      const to = `http://127.0.0.1:${side.address().port}${urls[k]}`;
      await page.route('**' + urls[k], route => route.continue({ url: to }));
    }
    // (the console: the notebook kernel boots no upload, only slots)
    await check(`${path.basename(dir)} (${image}) opened in a Console worker: the channel answers`, async () => {
      const r = await inWorker('console', urls);
      console.log(`#   ${path.basename(dir)}: Pharo ${r.version}, open+first call ${r.open} ms`);
      assert(r.ping === 'p' && r.fork === 'f' && !r.error, JSON.stringify(r));
    });
  }
  if (dirs.length) side.close();
});
