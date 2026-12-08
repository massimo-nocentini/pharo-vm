// channel.spec.mjs - the command channel in the browser (SPIKE, Phase 4 item 1)
//
// usage: node channel.spec.mjs WEB_DIR
//
// A plain node script on tests/wasm/lib/pw.mjs, never a build dependency.
// 1. The world page with ?channel (world.js files st/web-channel.st into the
//    world once it shows): PharoWorld.call() answers; the round trip and the
//    throughput of #now, #fork and #ui calls in the idle world, in a world
//    that animates a morph, while the UI process loops for 3 s, while a
//    user process loops at 40 for 3 s; #ui handlers that fail leave the UI
//    process as it was (C2 of agy's counter-review); Stop leaves a call that
//    loops alone (the user's decision 2: OSWebDriver>>#processToInterrupt);
//    and the CPU of the browser's processes over 10 s of an idle world, with
//    and without ?channel.
// 2. The Console's worker (vm-worker.js, mode console) driven from the page
//    with channel-client.js, as page.js would: the round trip, the
//    throughput, and the REPL next to the calls.
// Prints the measures as '# ' lines; checks only that the calls answer.

import fs from 'node:fs';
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
    await page.goto(base + 'world.html?channel');
    await page.waitForFunction(() => window.PharoWorld && window.PharoWorld.stats.frames > 0, null, { timeout: 180000 });
    const v = await page.evaluate(() => PharoWorld.call('ping', 42, { timeoutMs: 120000 }));
    assert(v === 42, 'ping ' + v);
    console.log(`#   world: first answer ${Date.now() - t0} ms after the goto`);
    assert(await page.evaluate(() => PharoWorld.call('eval', '3 + 4')) === 7, 'eval');
    const e = await page.evaluate(() => PharoWorld.call('eval', '1/0').then(() => 'resolved', e => e.name));
    assert(e === 'ZeroDivide', 'rejection ' + e);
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

  await check('world: CPU of the browser over 10 s idle, with and without the dispatcher', async () => {
    const measure = async () => { await sleep(3000); const a = browserCpuMs(); await sleep(10000); return browserCpuMs() - a; };
    const withIt = await measure();
    await page.goto(base + 'world.html');
    await page.waitForFunction(() => window.PharoWorld && window.PharoWorld.stats.frames > 0, null, { timeout: 180000 });
    const without = await measure();
    console.log(`#   CPU of the browser in 10 s of an idle world: ${withIt} ms with ?channel, ${without} ms without`);
  });

  await check('the Console worker driven by channel-client.js (as page.js would)', async () => {
    const r = await page.evaluate(async ([N, quick]) => {
      const w = new Worker('vm-worker.js');
      const out = { text: '' };
      const ch = PharoChannel.overWorker(m => w.postMessage(m));
      w.onmessage = e => {
        const m = e.data;
        if (ch.handle(m)) return;
        if (m.type === 'output') { out.text += m.text || ''; w.postMessage({ type: 'ack', chars: (m.text || '').length }); }
      };
      w.postMessage({ type: 'init', manifestUrl: 'manifest.json', mode: 'console', persist: false });
      const t0 = performance.now();
      out.first = await ch.call('ping', 1, { timeoutMs: 120000 });
      out.open = Math.round(performance.now() - t0);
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
    assert(r.first === 1 && r.forks === 50 && r.repl, JSON.stringify(r));
  });
});
