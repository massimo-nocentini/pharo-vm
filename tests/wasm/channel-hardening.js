// channel-hardening.js - the command channel under abuse, in node
//
// usage: node channel-hardening.js WEB_DIR IMAGE_DIR
//
// Boots IMAGE_DIR's image as the Console page does (web-repl.st, after
// web-channel.st: vm-driver.js's option channel), through vm-driver.js and pharo-web.js in node, and
// checks what agy's counter-review of the spike found broken, each check a
// repro that failed on the spike:
//   C2  handlers that raise an Exception (not an Error), answer what cannot
//       be printed or serialized, or terminate their process (the dispatcher
//       too, for a #now one): every call is answered, nothing leaks, the
//       dispatcher lives on;
//   M1  #now calls answer while 64 slow calls run and more wait;
//   M2  #ui in a headless image runs as #fork, never in the dispatcher;
//   M3  values that are not JSON reject (SerializationError), the built-in
//       processes answers an Array; eval alone answers a printString;
//   m3  malformed calls are BadRequest; an error without text has one;
//   decision 1: the origin is the host's (a JSON field cannot choose it), eval
//       and the user's handlers serve the page only, eval runs in a process
//       of its own; limits (BusyError);
//   decision 2: Stop (vm_interrupt) leaves the calls alone in the Console;
//   C1  an image saved while calls ran, or saved by a call, boots again in a
//       new VM: no stale answer resolves a call of the new VM, the channel
//       opens once, the built-in handlers are the site's, the user's stay;
//       opening the channel again in one VM rejects the calls it took.
// Prints every check; exits 1 if one fails.

'use strict';
const fs = require('fs');
const path = require('path');

const webDir = path.resolve(process.argv[2] || 'build-wasm/web');
const imageDir = path.resolve(process.argv[3] || path.join(webDir, '..', 'image', 'stock'));
const srcDir = path.join(__dirname, '..', '..');
const MODULE = process.env.PHARO_WEB_MODULE || 'pharo-web';
const createPharoVM = require(path.join(webDir, MODULE + '.js'));
const Driver = require(path.join(srcDir, 'packaging', 'emscripten', 'web', 'vm-driver.js'));
const Channel = require(path.join(srcDir, 'packaging', 'emscripten', 'web', 'channel-client.js'));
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
const sources = fs.readFileSync(path.join(imageDir, sourcesName));

const now = () => performance.now();
const sleep = ms => new Promise(r => setTimeout(r, ms));
let failures = 0, passes = 0;
function assert(c, msg) { if (!c) throw new Error('assertion failed: ' + msg); }
async function check(name, f) {
  try { await f(); passes++; console.log('ok - ' + name); }
  catch (e) { failures++; console.log('not ok - ' + name + '\n  ' + String((e && e.stack) || e)); }
}
// the name of the rejection, or 'ok:' and the value
const outcome = p => p.then(v => 'ok:' + JSON.stringify(v), e => e.name);
async function rejects(p, name) {
  try { await p; } catch (e) { assert(e.name === name, `rejected with ${e.name} (${e.message}), not ${name}`); return e; }
  throw new Error('resolved, but should have rejected with ' + name);
}

async function boot({ image = stock.image, changes = stock.changes } = {}) {
  const s = { out: '', err: '', exit: null, crash: null, hosts: [] };
  const dec = new TextDecoder();
  s.drv = await Driver.start(createPharoVM, {
    args: Driver.vmArgs('console'),
    channel: true,
    files: [
      { path: '/pharo/Pharo.image', data: image },
      { path: '/pharo/Pharo.changes', data: changes },
      { path: '/pharo/' + sourcesName, data: sources },
      { path: '/pharo/st/web-repl.st', data: st('web-repl.st') },
      { path: '/pharo/st/web-channel.st', data: st('web-channel.st') },
    ],
    wasmModule,
    schedule: f => setImmediate(f),
    onOutput: (fd, bytes) => { const t = dec.decode(bytes, { stream: true }); s.out += t; if (fd === 2) s.err += t; },
    onHost: (kind, text) => s.hosts.push([kind, text]),
    onExit: code => { s.exit = code; },
    onCrash: m => { s.crash = m; },
    onDiag: () => {},
  });
  s.drv.begin();
  s.ch = Channel.overDriver(s.drv);
  s.waitOut = async (re, ms = 60000) => {
    const t0 = now();
    while (!re.test(s.out)) {
      if (s.exit !== null || s.crash) throw new Error('the VM ended: ' + (s.crash || s.exit) + '\n' + s.out.slice(-500));
      if (now() - t0 > ms) throw new Error('timed out waiting for ' + re + ': ' + JSON.stringify(s.out.slice(-300)));
      await sleep(2);
    }
  };
  // a line of the REPL, and what it printed
  s.repl = async (line, ms = 20000) => {
    const at = s.out.length;
    s.drv.feed(line + '\n');
    const t0 = now();
    while (!/\nst> $/.test(s.out.slice(at)) && !/^st> $/.test(s.out.slice(at))) {
      if (now() - t0 > ms) throw new Error('the REPL did not answer ' + line + ': ' + JSON.stringify(s.out.slice(at)));
      await sleep(2);
    }
    return s.out.slice(at).replace(/\n?st> $/, '');
  };
  // save the image, and answer its files
  s.save = async () => {
    const before = s.hosts.length;
    const t0 = now();
    while (s.hosts.length === before) {
      if (now() - t0 > 30000) throw new Error('the image was not saved');
      await sleep(5);
    }
    return { image: s.drv.FS.readFile('/pharo/Pharo.image').slice(), changes: s.drv.FS.readFile('/pharo/Pharo.changes').slice() };
  };
  s.quit = async () => {
    if (!s.drv.dead) { s.drv.feed('Smalltalk snapshot: false andQuit: true\n'); await sleep(200); }
  };
  await s.waitOut(/st> $/);
  await s.ch.whenOpen(15000);
  return s;
}

// handlers of the checks, registered through eval
const HANDLERS = `
WebChannel at: 'now-exception' mode: #now put: [ :a | Exception new signal: 'boom' ].
WebChannel at: 'now-proto' mode: #now put: [ :a | ProtoObject new ].
WebChannel at: 'now-terminate' mode: #now put: [ :a | Processor activeProcess terminate. 1 ].
WebChannel at: 'fork-proto' put: [ :a | ProtoObject new ].
WebChannel at: 'fork-exception' put: [ :a | Exception new signal ].
WebChannel at: 'fork-terminate' put: [ :a | Processor activeProcess terminate. 1 ].
WebChannel at: 'ui-info' mode: #ui put: [ :a | { Processor activeProcess priority. Processor activeProcess name asString } ].
WebChannel at: 'ui-sleep' mode: #ui put: [ :ms | (Delay forMilliseconds: ms) wait. ms ].
WebChannel at: 'collection' put: [ :a | OrderedCollection with: 1 with: 2 ].
WebChannel at: 'nan' put: [ :a | Float nan ].
WebChannel at: 'cycle' put: [ :a | | c | c := Array new: 1. c at: 1 put: c. c ].
WebChannel at: 'loop' put: [ :ms | | t | t := Time millisecondClockValue. [ Time millisecondClockValue - t < ms ] whileTrue. ms ].
WebChannel at: 'error-empty' put: [ :a | Error new signal ].
true`;

(async () => {
  const t0 = now();
  let S = await boot();
  const ch = () => S.ch;
  const T = { timeoutMs: 5000 };

  await check('setup: the handlers of the checks', async () => {
    assert(await ch().call('eval', HANDLERS, T) === true, 'registered');
  });

  await check('C2 #now: an Exception, an answer that cannot print, a terminated dispatcher: answered, and the dispatcher lives on', async () => {
    const e = await rejects(ch().call('now-exception', null, T), 'Exception');
    assert(e.message === 'boom', e.message);
    await rejects(ch().call('now-proto', null, T), 'SerializationError');
    await rejects(ch().call('now-terminate', null, T), 'ProcessTerminated');
    assert(await ch().call('ping', 1, T) === 1, 'ping after');
    const dispatchers = (await ch().call('processes', null, T)).filter(p => p[0] === 'WebChannel dispatcher');
    assert(dispatchers.length === 1 && dispatchers[0][1] === 41, 'dispatchers ' + JSON.stringify(dispatchers));
    assert(ch().isOpen, 'closed');
  });

  await check('C2 #fork: 64 calls of each failure are answered, none leaks a slot', async () => {
    for (const [op, name] of [['fork-proto', 'SerializationError'], ['fork-exception', 'Exception'], ['fork-terminate', 'ProcessTerminated']]) {
      const got = await Promise.all(Array.from({ length: 64 }, () => outcome(ch().call(op, null, T))));
      assert(got.every(g => g === name), `${op}: ${[...new Set(got)].join(', ')}`);
    }
    const stats = await ch().call('stats', null, T);
    assert(stats.running === 0 && stats.waiting === 0, 'stats ' + JSON.stringify(stats));
    assert(await ch().call('ping', 2, T) === 2, 'ping after');
  });

  await check('M1: #now calls answer while 64 slow calls run and 50 more wait', async () => {
    const sleeps = Array.from({ length: 114 }, () => ch().call('sleep', 600, { timeoutMs: 10000 }));
    await sleep(50);
    const t = now();
    assert(await ch().call('ping', 'urgent', { timeoutMs: 300 }) === 'urgent', 'ping');
    const stats = await ch().call('stats', null, { timeoutMs: 300 });
    const ms = now() - t;
    console.log(`#   ping + stats while 64 sleeps run: ${ms.toFixed(1)} ms, ${JSON.stringify(stats)}`);
    assert(stats.running === 64 && stats.waiting === 50, 'stats ' + JSON.stringify(stats));
    assert(ms < 200, 'took ' + ms);
    await Promise.all(sleeps);
  });

  await check('M2: #ui in a headless image runs as #fork at 40, a slow one blocks nothing and is cancelled', async () => {
    const [priority, name] = await ch().call('ui-info', null, T);
    assert(priority === 40 && /^WebChannel call/.test(name), `ran at ${priority} in ${name}`);
    const t = now();
    const slow = outcome(ch().call('ui-sleep', 400, { timeoutMs: 100 }));
    await sleep(20);
    assert(await ch().call('ping', 3, T) === 3, 'ping');
    const pingMs = now() - t;
    assert(await slow === 'TimeoutError', 'ui-sleep');
    console.log(`#   ping during a slow headless #ui call: ${pingMs.toFixed(1)} ms`);
    assert(pingMs < 100, 'ping waited ' + pingMs);
    await sleep(20);
    const stats = await ch().call('stats', null, T);
    assert(stats.running === 0, 'stats ' + JSON.stringify(stats));
  });

  await check('M3: what is not JSON rejects (SerializationError); processes answers an Array; eval answers a printString', async () => {
    for (const op of ['collection', 'nan', 'cycle']) await rejects(ch().call(op, null, T), 'SerializationError');
    const procs = await ch().call('processes', null, T);
    assert(Array.isArray(procs) && procs.length > 5 && procs.every(p => typeof p[0] === 'string' && typeof p[1] === 'number'), 'processes ' + JSON.stringify(procs).slice(0, 200));
    assert(await ch().call('eval', 'Float nan', T) === 'Float nan', 'eval nan');
    assert(await ch().call('eval', 'OrderedCollection with: 1', T) === 'an OrderedCollection(1)', 'eval collection');
    assert(await ch().call('eval', 'ProtoObject new', T) === 'an object that cannot print itself', 'eval proto');
    assert(JSON.stringify(await ch().call('eval', "{ 1. 2.5. true. nil. 'x' }", T)) === '[1,2.5,true,null,"x"]', 'eval array');
  });

  await check('m3: malformed calls are BadRequest; an error without text names itself', async () => {
    const raw = text => S.drv.channel.call(typeof text === 'string' ? new TextEncoder().encode(text) : text, T)
      .then(r => Channel.decode(r.status, r.bytes)).then(() => 'ok', e => e.name);
    for (const body of ['', '{not json', '[1,2]', 'null', '{}', '{"op":null}', '{"op":{}}', '{"op":7}', new Uint8Array([0xff, 0xfe])])
      assert(await raw(body) === 'BadRequest', 'not BadRequest: ' + JSON.stringify(String(body)));
    const e = await rejects(ch().call('error-empty', null, T), 'Error');
    assert(e.message === 'Error', 'message ' + JSON.stringify(e.message));
  });

  await check('decision 1: the host writes the origin; eval and the user\'s handlers serve the page only; eval runs in a process of its own', async () => {
    const forged = new TextEncoder().encode(JSON.stringify({ op: 'eval', args: '3 + 4', origin: 2, format: 1 }));
    const r = await S.drv.channel.call(forged, T);
    assert(Channel.decode(r.status, r.bytes) === 7, 'a JSON origin');
    const vm = (op, args) => S.drv.channel.call(new TextEncoder().encode(JSON.stringify({ op, args })), { timeoutMs: 5000, origin: 'vm' })
      .then(x => Channel.decode(x.status, x.bytes)).then(v => 'ok:' + JSON.stringify(v), e => e.name);
    assert(await vm('eval', '3 + 4') === 'NoHandler', 'eval from a VM');
    assert(await vm('fork-proto') === 'NoHandler', 'a user handler from a VM');
    assert(await vm('ping', 5) === 'ok:5', 'ping from a VM');
    await rejects(ch().call('eval-now', '1', T), 'NoHandler');
    const [priority, name] = await ch().call('eval', '{ Processor activeProcess priority. Processor activeProcess name asString }', T);
    assert(priority === 40 && /^WebChannel call/.test(name), `eval ran at ${priority} in ${name}`);
  });

  await check('limits: maxRunning, maxWaiting, then BusyError', async () => {
    await ch().call('eval', 'WebChannel maxRunning: 1; maxWaiting: 1. true', T);
    const calls = [0, 1, 2].map(() => outcome(ch().call('sleep', 200, T)));
    const got = await Promise.all(calls);
    await ch().call('eval', 'WebChannel maxRunning: 64; maxWaiting: 10000. true', T);
    assert(got.join() === 'ok:200,ok:200,BusyError', got.join());
  });

  await check('decision 2: Stop in the Console leaves the calls alone', async () => {
    const loop = outcome(ch().call('loop', 1500, { timeoutMs: 5000 }));
    await sleep(300);
    assert(S.drv.interrupt() === true, 'interrupt');
    await sleep(100);
    const stats = await ch().call('stats', null, T);
    assert(stats.running === 1, 'running ' + JSON.stringify(stats));
    assert(await loop === 'ok:1500', 'the call ' + (await loop));
    assert(await ch().call('ping', 6, T) === 6, 'ping');
  });

  await check('C1: opening the channel again in one VM rejects the calls it took (ChannelClosedError), and it goes on', async () => {
    const epoch = S.drv.channel.epoch;
    const taken = outcome(ch().call('sleep', 3000, { timeoutMs: 6000 }));
    await sleep(50);
    await S.repl('WebChannel start');
    assert(await taken === 'ChannelClosedError', 'the call taken: ' + (await taken));
    assert(S.drv.channel.epoch !== epoch, 'the same epoch');
    assert(await ch().call('ping', 7, T) === 7, 'ping');
    const stats = await ch().call('stats', null, T);
    assert(stats.running === 0, 'stats ' + JSON.stringify(stats));
    assert(await ch().call('eval', HANDLERS, T) === true, 'registered again');
  });

  let saved;
  await check('C1: an image saved while a call runs: its stale answer never resolves a call of the next VM', async () => {
    const stale = outcome(ch().call('eval', '(Delay forMilliseconds: 1500) wait. \'STALE_FROM_SESSION_1\'', { timeoutMs: 10000 }));
    await sleep(100);
    S.drv.feed('Smalltalk snapshot: true andQuit: false\n');
    saved = await S.save();
    await S.waitOut(/st> $/);
    assert(await stale === 'ok:"STALE_FROM_SESSION_1"', 'session 1 ' + (await stale));
    await S.quit();
    S = await boot(saved);
    const t = now();
    const first = await outcome(ch().call('sleep', 2500, { timeoutMs: 8000 }));
    console.log(`#   the first call of the next VM: ${first} after ${(now() - t).toFixed(0)} ms`);
    assert(first === 'ok:2500', 'the first call of the next VM: ' + first);
    assert(S.drv.channel.opened === 1, 'opened ' + S.drv.channel.opened + ' times');
    const calls = (await ch().call('processes', null, T)).filter(p => /^WebChannel call/.test(p[0]));
    assert(calls.length === 0, 'stale processes ' + JSON.stringify(calls));
  });

  await check('C1: an image saved by a call: the call does not answer the next VM; built-in handlers are the site\'s, the user\'s stay', async () => {
    assert(await ch().call('eval', `WebChannel at: 'mine' put: [ :a | 'mine' ].
      WebChannel at: 'old-builtin' put: [ :a | 'old' ].
      (WebChannel classVarNamed: #Builtins) add: 'old-builtin'.
      WebChannel removeHandler: 'stats'.
      true`, T) === true, 'registered');
    const saver = outcome(ch().call('eval', 'Smalltalk snapshot: true andQuit: false. #saved', { timeoutMs: 10000 }));
    const files = await S.save();
    assert(await saver === 'ok:"saved"', 'the saving call ' + (await saver));
    await S.quit();
    S = await boot(files);
    const first = await outcome(ch().call('sleep', 1000, { timeoutMs: 8000 }));
    assert(first === 'ok:1000', 'the first call of the next VM: ' + first);
    assert(S.drv.channel.opened === 1, 'opened ' + S.drv.channel.opened + ' times');
    assert(await ch().call('mine', null, T) === 'mine', 'the user\'s handler');
    await rejects(ch().call('old-builtin', null, T), 'NoHandler');
    assert((await ch().call('stats', null, T)).running === 0, 'stats, a built-in, back');
    await S.quit();
  });

  console.log(`# ${passes} passed, ${failures} failed, ${((now() - t0) / 1000).toFixed(1)} s`);
  process.exit(failures ? 1 : 0);
})();
