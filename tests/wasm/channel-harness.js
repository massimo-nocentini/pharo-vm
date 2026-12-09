// channel-harness.js - the command channel in node (SPIKE, Phase 4 item 1)
//
// usage: node channel-harness.js WEB_DIR IMAGE_DIR [--quick]
//
// Boots IMAGE_DIR's image as the Console page does (web-repl.st, and
// web-channel.st filed in first, quietly: vm-driver.js's option channel),
// through vm-driver.js and pharo-web.js in node, then
// calls into it with channel-client.js: the semantics (values, errors,
// timeouts, cancels, back pressure, the REPL next to the calls, the exit) and
// the measures (round trip, throughput, the latency while the user's code
// loops at 40, the idle CPU with and without the dispatcher).  Prints every
// case and the numbers as "# " lines; exits 1 if a case fails.

'use strict';
const fs = require('fs');
const path = require('path');

const webDir = path.resolve(process.argv[2] || 'build-wasm/web');
const imageDir = path.resolve(process.argv[3] || path.join(webDir, '..', 'image', 'stock'));
const quick = process.argv.includes('--quick');
const srcDir = path.join(__dirname, '..', '..');
const MODULE = process.env.PHARO_WEB_MODULE || 'pharo-web';
const createPharoVM = require(path.join(webDir, MODULE + '.js'));
const Driver = require(path.join(srcDir, 'packaging', 'emscripten', 'web', 'vm-driver.js'));
const Channel = require(path.join(srcDir, 'packaging', 'emscripten', 'web', 'channel-client.js'));
const { WAITING, SLEEPING } = Driver;
const wasmModule = new WebAssembly.Module(fs.readFileSync(path.join(webDir, MODULE + '.wasm')));
const st = name => fs.readFileSync(path.join(srcDir, 'packaging', 'emscripten', 'st', name));

const only = (dir, ext) => {
  const names = fs.readdirSync(dir).filter(f => f.endsWith(ext));
  if (names.length !== 1) throw new Error(`expected one ${ext} in ${dir}, found ${names.length}`);
  return names[0];
};
const imageName = only(imageDir, '.image');
const sourcesName = only(imageDir, '.sources');
const stock = {
  image: fs.readFileSync(path.join(imageDir, imageName)),
  changes: fs.readFileSync(path.join(imageDir, imageName.replace(/\.image$/, '.changes'))),
};
const files = (withChannel, image = stock) => [
  { path: '/pharo/Pharo.image', data: image.image },
  { path: '/pharo/Pharo.changes', data: image.changes },
  { path: '/pharo/' + sourcesName, data: fs.readFileSync(path.join(imageDir, sourcesName)) },
  { path: '/pharo/st/web-repl.st', data: st('web-repl.st') },
].concat(withChannel ? [{ path: '/pharo/st/web-channel.st', data: st('web-channel.st') }] : []);

const now = () => performance.now();
const sleep = ms => new Promise(r => setTimeout(r, ms));
let failures = 0, passes = 0;
function assert(c, msg) { if (!c) throw new Error('assertion failed: ' + msg); }
async function check(name, f) {
  try { await f(); passes++; console.log('ok - ' + name); }
  catch (e) { failures++; console.log('not ok - ' + name + '\n  ' + String((e && e.stack) || e)); }
}
async function rejects(p, name) {
  try { await p; } catch (e) { assert(e.name === name, `rejected with ${e.name} (${e.message}), not ${name}`); return e; }
  throw new Error('resolved, but should have rejected with ' + name);
}
function stats(xs) {
  const s = [...xs].sort((a, b) => a - b), q = p => s[Math.min(s.length - 1, Math.floor(p * s.length))];
  return `n=${s.length} median=${q(0.5).toFixed(3)} p90=${q(0.9).toFixed(3)} p99=${q(0.99).toFixed(3)} max=${s[s.length - 1].toFixed(3)} ms`;
}

// withChannel: stage st/web-channel.st; option: the driver's option channel
// (it loads the file only when it is staged); image: {image, changes}
async function boot(withChannel, option = true, image = stock) {
  const s = { out: '', err: '', exit: null, crash: null, states: 0, hosts: 0 };
  const dec = new TextDecoder();
  s.drv = await Driver.start(createPharoVM, {
    args: Driver.vmArgs('console'),
    channel: option,
    files: files(withChannel, image),
    wasmModule,
    schedule: f => setImmediate(f),
    onOutput: (fd, bytes) => { const t = dec.decode(bytes, { stream: true }); s.out += t; if (fd === 2) s.err += t; },
    onHost: () => { s.hosts++; },
    onState: st => { s.states++; s.state = st; },
    onExit: code => { s.exit = code; },
    onCrash: m => { s.crash = m; },
    onDiag: t => { s.diag = (s.diag || '') + t; },
  });
  s.drv.begin();
  s.waitOut = async (re, ms = 60000) => {
    const t0 = now();
    while (!re.test(s.out)) {
      if (s.exit !== null || s.crash) throw new Error('the VM ended: ' + (s.crash || s.exit) + '\n' + s.out.slice(-500));
      if (now() - t0 > ms) throw new Error('timed out waiting for ' + re + ': ' + JSON.stringify(s.out.slice(-300)));
      await sleep(2);
    }
  };
  return s;
}

(async () => {
  const t0 = now();
  const S = await boot(true);
  const ch = Channel.overDriver(S.drv);
  let opened;

  await check('1 the image opens the channel at boot, quietly (the .changes does not grow)', async () => {
    await ch.whenOpen(60000);
    opened = now() - t0;
    await S.waitOut(/st> $/);
    const grown = S.drv.FS.stat('/pharo/Pharo.changes').size - fs.statSync(path.join(imageDir, imageName.replace(/\.image$/, '.changes'))).size;
    console.log(`#   channel open ${opened.toFixed(0)} ms after the start, prompt at ${(now() - t0).toFixed(0)} ms; .changes grew ${grown} bytes`);
    assert(grown < 1024, 'the .changes grew by ' + grown);
    assert(!S.err, 'stderr: ' + S.err);
  });

  await check('1b loading: the loader of the file first in the st command; staged without the option, or the option without the file: no channel, the REPL as before', async () => {
    const args = S.drv.args;
    const at = args.indexOf('st');
    assert(JSON.stringify(args.slice(at)) === JSON.stringify(['st', '--no-source', '/pharo/st/web-channel-boot.st', '/pharo/st/web-repl.st']),
           'args ' + JSON.stringify(args));
    assert(new TextDecoder().decode(S.drv.FS.readFile('/pharo/st/web-channel-boot.st')) === Driver.channelLoader('/pharo/st/web-channel.st'), 'the loader');
    for (const [staged, option] of [[true, false], [false, true]]) {
      const B = await boot(staged, option);
      try {
        assert(JSON.stringify(B.drv.args) === JSON.stringify(Driver.vmArgs('console')), 'args ' + JSON.stringify(B.drv.args));
        await B.waitOut(/st> $/);
        await rejects(Channel.overDriver(B.drv).whenOpen(1500), 'NoChannelError');
        assert(!B.err, 'stderr: ' + B.err);
      } finally {
        B.drv.feed('Smalltalk snapshot: false andQuit: true\n');
        await sleep(200);
      }
    }
  });

  await check('1c review F1: the boot of an image that has the channel compiles nothing: its time to the prompt is within 10 % (+ 30 ms) of a boot without the channel', async () => {
    // an image saved with the channel (as the site's images, which
    // prepare-web-image.st prepares with it, and the images users save)
    const A = await boot(true);
    let saved;
    try {
      await A.waitOut(/st> $/);
      await Channel.overDriver(A.drv).whenOpen(15000);
      A.drv.feed('Smalltalk snapshot: true andQuit: false\n');
      const t = now();
      while (!A.hosts) { if (now() - t > 30000) throw new Error('not saved'); await sleep(5); }
      saved = { image: A.drv.FS.readFile('/pharo/Pharo.image').slice(), changes: A.drv.FS.readFile('/pharo/Pharo.changes').slice() };
    } finally {
      A.drv.feed('Smalltalk snapshot: false andQuit: true\n');
      await sleep(200);
    }
    const times = { with: [], without: [] };
    for (let r = 0; r < (quick ? 3 : 5); r++) {
      for (const k of (r % 2 ? ['without', 'with'] : ['with', 'without'])) {
        const t = now();
        const B = await boot(k === 'with', true, saved);
        try {
          await B.waitOut(/st> $/);
          if (k === 'with') await Channel.overDriver(B.drv).whenOpen(15000);
          times[k].push(now() - t);
          if (k === 'with') assert(B.drv.channel.isOpen && !B.err, 'stderr: ' + B.err);
        } finally {
          B.drv.feed('Smalltalk snapshot: false andQuit: true\n');
          await sleep(200);
        }
      }
    }
    const med = a => [...a].sort((x, y) => x - y)[a.length >> 1];
    console.log(`#   time to the prompt of a saved image: with the channel ${times.with.map(x => x.toFixed(0)).join(' ')} (median ${med(times.with).toFixed(0)} ms), without ${times.without.map(x => x.toFixed(0)).join(' ')} (median ${med(times.without).toFixed(0)} ms)`);
    assert(med(times.with) <= med(times.without) * 1.10 + 30, 'the channel costs the boot ' + (med(times.with) - med(times.without)).toFixed(0) + ' ms');
  });

  await check('2 values: ping in the three modes, eval, JSON round trip', async () => {
    assert(await ch.call('ping', 42) === 42, 'ping 42');
    const obj = { a: [1, 2.5, true, null, 'xé中'], b: { c: 'd' } };
    assert(JSON.stringify(await ch.call('ping', obj)) === JSON.stringify(obj), 'ping object');
    assert(await ch.call('ping-fork', 'f') === 'f', 'ping-fork');
    assert(await ch.call('eval', '3 + 4') === 7, 'eval');
    // not JSON: eval (only eval) answers the printString
    assert(await ch.call('eval', 'Object new') === 'an Object', 'eval printString');
    // #ui in a headless image: as #fork
    const t = now();
    const ui = await Promise.race([ch.call('ping-ui', 'u'), sleep(5000).then(() => 'timeout')]);
    console.log(`#   ping-ui in the headless Console: ${JSON.stringify(ui)} after ${(now() - t).toFixed(1)} ms`);
  });

  await check('3 errors are rejections: handler error, no handler, bad request', async () => {
    const e = await rejects(ch.call('eval', '1/0'), 'ZeroDivide');
    assert(e.detail && e.detail.error === 'ZeroDivide', JSON.stringify(e.detail));
    await rejects(ch.call('eval', 'nil foo'), 'MessageNotUnderstood');
    await rejects(ch.call('nope', 1), 'NoHandler');
    const raw = S.drv.channel.call(new TextEncoder().encode('{not json')).then(r => Channel.decode(r.status, r.bytes));
    await rejects(raw, 'BadRequest');
    // the compiler's error class differs between Pharo versions: any rejection will do
    await ch.call('eval', '1 +').then(() => { throw new Error('a syntax error resolved'); },
                                       e => console.log('#   a syntax error rejects as ' + e.name));
  });

  await check('4 timeouts and cancels terminate the call in the image', async () => {
    await rejects(ch.call('sleep', 3000, { timeoutMs: 100 }), 'TimeoutError');
    const ac = new AbortController();
    const p = ch.call('sleep', 3000, { signal: ac.signal });
    await sleep(50);
    ac.abort();
    await rejects(p, 'AbortError');
    await sleep(50);
    const st = await ch.call('stats');
    assert(st.running === 0, 'still running: ' + JSON.stringify(st));
    // a call aborted before the image took it never reaches it
    const ac2 = new AbortController(); ac2.abort();
    await rejects(ch.call('ping', 1, { signal: ac2.signal }), 'AbortError');
  });

  await check('5 the REPL works next to the calls (stdin is untouched)', async () => {
    const before = S.out.length;
    const many = [];
    for (let i = 0; i < 200; i++) many.push(ch.call('ping-fork', i));
    S.drv.feed('6 * 7\n');
    const got = await Promise.all(many);
    assert(got.every((v, i) => v === i), 'pings');
    await S.waitOut(/42\nst> $/);
    assert(S.out.slice(before).includes('42\n'), 'REPL output');
  });

  await check('6 back pressure: 200 sleeps of 100 ms run at most 64 at once, the others wait in the image; stats (#now) answers meanwhile', async () => {
    const t = now();
    const all = [];
    for (let i = 0; i < 200; i++) all.push(ch.call('sleep', 100));
    await sleep(30);
    const mid = await ch.call('stats');
    const statsMs = now() - t;
    await Promise.all(all);
    const ms = now() - t;
    console.log(`#   200 x sleep(100): ${ms.toFixed(0)} ms, at ${statsMs.toFixed(0)} ms running ${mid.running}, waiting ${mid.waiting}`);
    assert(mid.running === 64 && mid.waiting === 136, 'stats ' + JSON.stringify(mid));
    assert(statsMs < 100, 'stats answered after ' + statsMs + ' ms');
    assert(ms >= 300 && ms < 3000, 'took ' + ms);
  });

  await check('7 order: #now calls answer in the order of the calls', async () => {
    const order = [];
    await Promise.all(Array.from({ length: 300 }, (_, i) => ch.call('ping', i).then(v => order.push(v))));
    assert(order.every((v, i) => v === i), 'out of order');
  });

  // ---- measures
  const N = quick ? 300 : 2000;
  await check('8 round trip of a trivial call, idle image (sequential)', async () => {
    for (const op of ['ping', 'ping-fork']) {
      for (let i = 0; i < 50; i++) await ch.call(op, i);   // warm up
      const xs = [];
      for (let i = 0; i < N; i++) { const t = now(); await ch.call(op, i); xs.push(now() - t); }
      console.log(`#   ${op} sequential: ${stats(xs)}`);
    }
  });

  await check('9 throughput with many calls in flight', async () => {
    for (const [op, inflight] of [['ping', 1], ['ping', 16], ['ping', 256], ['ping-fork', 16], ['ping-fork', 256]]) {
      const total = quick ? 1000 : 10000;
      let sent = 0, done = 0;
      const t = now();
      await new Promise((resolve, reject) => {
        const more = () => {
          while (sent < total && sent - done < inflight) {
            sent++;
            ch.call(op, sent).then(() => { done++; if (done === total) resolve(); else more(); }, reject);
          }
        };
        more();
      });
      const s = (now() - t) / 1000;
      console.log(`#   ${op} ${inflight} in flight: ${(total / s).toFixed(0)} calls/s`);
    }
    // larger payloads: #fork (the dispatcher reads at most 64 KiB itself)
    for (const [what, big] of [['an ASCII', 'x'.repeat(1 << 20)], ['a non-ASCII', '\u00e9'.repeat(1 << 19)]]) {
      const t = now();
      const back = await ch.call('ping-fork', big);
      console.log(`#   ping-fork of ${what} 1 MiB string: ${(now() - t).toFixed(1)} ms`);
      assert(back === big, '1 MiB echo');
    }
    await rejects(ch.call('ping', 'x'.repeat(65536)), 'TooLargeError');
  });

  await check('10 latency while the user\'s code loops at 40 (a REPL evaluation)', async () => {
    S.drv.feed('[ | t | t := Time millisecondClockValue. [ Time millisecondClockValue - t < 4000 ] whileTrue ] value. #looped\n');
    await sleep(300);
    const xs = [], ys = [];
    for (let i = 0; i < 30; i++) { const t = now(); await ch.call('ping', i); xs.push(now() - t); }
    console.log(`#   ping (#now, priority 41) during the loop: ${stats(xs)}`);
    for (let i = 0; i < 10; i++) {
      const t = now();
      const v = await Promise.race([ch.call('ping-fork', i), sleep(6000).then(() => 'late')]);
      ys.push(now() - t);
      if (v === 'late') break;
    }
    console.log(`#   ping-fork (#fork, priority 40) during the loop: ${stats(ys)}`);
    const procs = await ch.call('processes');
    console.log(`#   processes seen by a #now call: ${procs.length}`);
    assert(Array.isArray(procs) && procs.some(p => p[0] === 'WebChannel dispatcher'), 'processes ' + JSON.stringify(procs).slice(0, 200));
    await S.waitOut(/#looped\nst> $/, 20000);
  });

  await check('11 idle CPU: the dispatcher wakes once per call, never by itself (5 s idle); slices in 5 s with and without it', async () => {
    const count = async drv => {
      const before = drv.module._vm_stats();
      await sleep(5000);
      return drv.module._vm_stats() - before;
    };
    await sleep(500);
    // the wakes of the dispatcher (its semaphore): the second stats call is
    // the one wake of the 5 s (a poll of even 1 Hz would add 5)
    const wakes = (await ch.call('stats')).wakes;
    const withIt = await count(S.drv);
    const woke = (await ch.call('stats')).wakes - wakes;
    console.log(`#   wakes of the dispatcher in 5 s idle: ${woke} (the call that asks included)`);
    assert(woke === 1, 'the dispatcher woke ' + woke + ' times');
    const B = await boot(false);
    await B.waitOut(/st> $/);
    await sleep(500);
    const without = await count(B.drv);
    console.log(`#   slices in 5 s idle: ${withIt} with the channel, ${without} without`);
    assert(withIt <= without + 10, 'the dispatcher costs slices');
    B.drv.feed('Smalltalk snapshot: false andQuit: true\n');
    await sleep(500);
  });

  await check('12 measure (printed, not asserted): the same loop with and without the dispatcher', async () => {
    // a channel-less VM and this one, alternately
    const B = await boot(false);
    await B.waitOut(/st> $/);
    const bench = '[ 30 benchFib ] timeToRun asMilliSeconds';
    const runs = { with: [], without: [] };
    for (let r = 0; r < (quick ? 2 : 5); r++) {
      for (const [k, s] of [['with', S], ['without', B]]) {
        const at = s.out.length;
        s.drv.feed(bench + '\n');
        const t0 = now();
        while (!/\d+\nst> $/.test(s.out.slice(at))) { await sleep(5); if (now() - t0 > 60000) throw new Error('bench'); }
        runs[k].push(Number(s.out.slice(at).match(/(\d+)\nst> $/)[1]));
      }
    }
    const med = a => [...a].sort((x, y) => x - y)[a.length >> 1];
    console.log(`#   30 benchFib ms: with ${runs.with.join(' ')} (median ${med(runs.with)}), without ${runs.without.join(' ')} (median ${med(runs.without)})`);
    B.drv.feed('Smalltalk snapshot: false andQuit: true\n');
    await sleep(300);
  });

  await check('13 the VM exits: pending calls are rejected, new ones too', async () => {
    const p = ch.call('sleep', 10000);
    await sleep(50);
    S.drv.feed('Smalltalk snapshot: false andQuit: true\n');
    await rejects(p, 'VMExitedError');
    await rejects(ch.call('ping', 1), 'VMExitedError');
  });

  await check('14 the notebook kernel opens the channel too, next to its own protocol', async () => {
    const out = { ev: '' };
    const dec = new TextDecoder();
    const drv = await Driver.start(createPharoVM, {
      args: Driver.vmArgs('notebook'), channel: true, events: true, wasmModule, schedule: f => setImmediate(f),
      files: files(true).concat([{ path: '/pharo/st/web-notebook.st', data: st('web-notebook.st') }]),
      onOutput: (fd, bytes) => { if (fd === 3) out.ev += dec.decode(bytes, { stream: true }); },
      onDiag: () => {},
    });
    drv.begin();
    const nb = Channel.overDriver(drv);
    await nb.whenOpen(60000);
    drv.feed(JSON.stringify({ op: 'run', rid: 1, name: 'In[1]', code: '(Delay forMilliseconds: 300) wait. 6 * 7' }) + '\n');
    const t = now();
    assert(await nb.call('ping', 'nb') === 'nb', 'ping');
    const during = now() - t;
    const t1 = now();
    while (!/"ev":"done"/.test(out.ev) && now() - t1 < 20000) await sleep(5);
    console.log(`#   notebook: ping answered in ${during.toFixed(1)} ms while a cell ran; the cell's events: ${/"ev":"done"/.test(out.ev)}`);
    assert(/"ev":"done"/.test(out.ev) && /42/.test(out.ev), 'the cell: ' + out.ev.slice(0, 300));
    drv.eof();
  });

  console.log(`# ${passes} passed, ${failures} failed, ${((now() - t0) / 1000).toFixed(1)} s`);
  process.exit(failures ? 1 : 0);
})();
