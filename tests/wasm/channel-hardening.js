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
// Then agy's adversarial review of the hardened channel (review ...), and its
// round 2 (agy round 2 ...): the dispatcher reads at most 4 KiB of a call
// whose op comes first (M1); cancelled calls drop their arguments and Waiting
// stays compact (M2); numbers, surrogates and keys twice (M3); the processes
// that cancel calls are the channel's for Stop, which never reads the calls
// (M4); a broken web-channel.st, or a ! in its path, never stops the boot
// (m1).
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
// ONLY=regex runs the checks whose name matches (and the setup)
const onlyChecks = process.env.ONLY ? new RegExp(process.env.ONLY) : null;
async function check(name, f) {
  if (onlyChecks && !/^setup/.test(name) && !onlyChecks.test(name)) return;
  try { await f(); passes++; console.log('ok - ' + name); }
  catch (e) { failures++; console.log('not ok - ' + name + '\n  ' + String((e && e.stack) || e)); }
}
// the name of the rejection, or 'ok:' and the value
const outcome = p => p.then(v => 'ok:' + JSON.stringify(v), e => e.name);
async function rejects(p, name) {
  try { await p; } catch (e) { assert(e.name === name, `rejected with ${e.name} (${e.message}), not ${name}`); return e; }
  throw new Error('resolved, but should have rejected with ' + name);
}

// channel: the path of the channel's file (channelBytes, else web-channel.st);
// open: wait until the image opened the channel
async function boot({ image = stock.image, changes = stock.changes, ms = 60000, sliceMs,
                      channel = Driver.CHANNEL_FILE, channelBytes = st('web-channel.st'), open = true } = {}) {
  const s = { out: '', err: '', exit: null, crash: null, hosts: [] };
  const dec = new TextDecoder();
  s.drv = await Driver.start(createPharoVM, {
    args: Driver.vmArgs('console'),
    channel,
    files: [
      { path: '/pharo/Pharo.image', data: image },
      { path: '/pharo/Pharo.changes', data: changes },
      { path: '/pharo/' + sourcesName, data: sources },
      { path: '/pharo/st/web-repl.st', data: st('web-repl.st') },
      { path: channel, data: channelBytes },
    ],
    wasmModule,
    sliceMs,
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
  await s.waitOut(/st> $/, ms);
  if (open) await s.ch.whenOpen(15000);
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

  // ---- agy's adversarial review of the hardened channel (each a repro that
  // failed before its fix)

  await check('review F1: a cancelled #fork call whose cleanup blocks: its ensure: runs at 40, not in the dispatcher; #now, #fork and the REPL go on', async () => {
    assert(await ch().call('eval', `WebChannel at: 'stuck-cleanup' put: [ :a | [ (Delay forSeconds: 30) wait ] ensure: [
        Smalltalk at: #WebChannelTestCleanup put: { Processor activeProcess name asString. Processor activeProcess priority }.
        Semaphore new wait ] ]. true`, T) === true, 'registered');
    await rejects(ch().call('stuck-cleanup', null, { timeoutMs: 200 }), 'TimeoutError');
    await sleep(100);
    assert(await outcome(ch().call('ping', 1, { timeoutMs: 2000 })) === 'ok:1', 'ping (#now) after');
    assert(await outcome(ch().call('ping-fork', 2, { timeoutMs: 2000 })) === 'ok:2', 'ping-fork after');
    assert((await S.repl('3 + 4', 5000)).trim() === '7', 'the REPL');
    const [name, priority] = await ch().call('eval', 'Smalltalk at: #WebChannelTestCleanup', T);
    assert(/^WebChannel call/.test(name) && priority === 40, `the cleanup ran in ${name} at ${priority}`);
  });

  await check('review F5: a value whose serialization signals a Warning or an Exception is a SerializationError, never a call left pending', async () => {
    assert(await ch().call('eval', `| c |
      c := (Object << #WebChannelTestWarning) package: 'WebChannelTest'; install.
      c compile: 'stonOn: aWriter  Warning signal: ''careful''. ^ aWriter writeNull'.
      c compile: 'printOn: aStream  aStream nextPutAll: ''a warning'''.
      c := (Object << #WebChannelTestException) package: 'WebChannelTest'; install.
      c compile: 'stonOn: aWriter  Exception new signal: ''x''. ^ aWriter writeNull'.
      WebChannel at: 'warn-value' put: [ :a | (Smalltalk at: #WebChannelTestWarning) new ].
      WebChannel at: 'warn-value-now' mode: #now put: [ :a | (Smalltalk at: #WebChannelTestWarning) new ].
      WebChannel at: 'exc-value' put: [ :a | (Smalltalk at: #WebChannelTestException) new ].
      true`, T) === true, 'registered');
    for (const op of ['warn-value', 'warn-value-now', 'exc-value'])
      assert(await outcome(ch().call(op, null, { timeoutMs: 3000 })) === 'SerializationError', op);
    assert(S.drv.channel.pendingCount === 0, 'pending ' + S.drv.channel.pendingCount);
  });

  await check('review SEM-2: answers and errors with a lone surrogate are answered (SerializationError, a sanitized text), in #fork, #now and eval', async () => {
    assert(await ch().call('eval', `WebChannel at: 'lone' put: [ :a | String with: (Character value: 16rD800) ].
      WebChannel at: 'lone-now' mode: #now put: [ :a | String with: (Character value: 16rD800) ].
      WebChannel at: 'lone-err' put: [ :a | self error: 'bad ' , (String with: (Character value: 16rDC00)) ].
      true`, T) === true, 'registered');
    const t3 = { timeoutMs: 3000 };
    assert(await outcome(ch().call('lone', null, t3)) === 'SerializationError', 'lone');
    assert(await outcome(ch().call('lone-now', null, t3)) === 'SerializationError', 'lone-now');
    const e = await rejects(ch().call('lone-err', null, t3), 'Error');
    assert(e.message === 'bad ?', 'the text ' + JSON.stringify(e.message));
    const v = await ch().call('eval', 'String with: (Character value: 16rD800)', t3);
    assert(typeof v === 'string', 'eval ' + JSON.stringify(v));
    assert(S.drv.channel.pendingCount === 0, 'pending ' + S.drv.channel.pendingCount);
  });

  // a call as raw bytes: its value, or the name of its rejection
  const raw = (text, o = {}) => S.drv.channel.call(typeof text === 'string' ? new TextEncoder().encode(text) : text, Object.assign({ timeoutMs: 10000 }, o))
    .then(r => Channel.decode(r.status, r.bytes)).then(v => 'ok:' + JSON.stringify(v), e => e.name);

  await check('review SEC-1: a call is strict JSON: no STON class tags, symbols, references, single quotes, nil, trailing bytes; nothing is instantiated', async () => {
    assert(await ch().call('eval', `| c |
      c := (Object << #WebChannelTestGadget) package: 'WebChannelTest'; install.
      c class compile: 'count ^ (Smalltalk at: #WebChannelTestCount ifAbsent: [ 0 ])'.
      c compile: 'initialize  Smalltalk at: #WebChannelTestCount put: self class count + 1'.
      c count`, T) === 0, 'registered');
    for (const [body, o] of [
      ['{"op":"ping-fork","args":FileReference{#path:"/etc"}}'],
      ['{"op":"ping","args":#sym}'],
      ['{"op":"ping-fork","args":"3+4"} trailing garbage'],
      ['{"op":"ping","args":4} x'],
      ["{'op':'ping','args':'sq'}"],
      ['{"op":"ping","args":nil}'],
      ['{"op":"ping-fork","args":[1,@1]}'],
      ['{"op":"ping-fork","args":[WebChannelTestGadget{#x:1},WebChannelTestGadget{#x:2}]}'],
      ['{"args":[WebChannelTestGadget{#x:1}],"op":"ping"}'],
      ['{"op":"ping-fork","args":[WebChannelTestGadget{#x:1}]}', { origin: 'vm' }],
      ['{"op":"ping-fork","args":"\u0001"}'],
      ['{"op":"ping-fork","args":01}'],
      ['{"op":"ping-fork","args":[1,]}'],
      ['{"op":"ping-fork","args":1,"op":"eval"}'],
    ]) assert(await raw(body, o) === 'BadRequest', 'not BadRequest: ' + body);
    assert(await raw('{"op":"no-such-op","args":[WebChannelTestGadget{#x:1}]}', { origin: 'vm' }) === 'NoHandler', 'no-such-op');
    assert(await ch().call('eval', '(Smalltalk at: #WebChannelTestGadget) count', T) === 0, 'a gadget was instantiated');
    // what is JSON goes through, whatever the order of the keys
    const value = { a: [1, 2.5, -300, 1e-7, true, false, null, 'café 😀 "q" \\ \n'], b: {} };
    assert(await raw(JSON.stringify({ op: 'ping-fork', args: value })) === 'ok:' + JSON.stringify(value), 'ping-fork');
    assert(await raw(JSON.stringify({ args: value, op: 'ping' })) === 'ok:' + JSON.stringify(value), 'args first');
    assert(await raw(' { "op" : "ping" , "args" : [ 1 , { "x" : "\\u00e9\\ud83d\\ude00" } ] , "extra" : { "y" : [ ] } } ') === 'ok:[1,{"x":"é😀"}]', 'spaces, escapes, extra keys');
    assert(await raw('{"op":"ping"}') === 'ok:null', 'no args');
  });

  await check('review SEC-2: a request nested 1,000,000 deep is refused (BadRequest, TooLargeError for #now), and the VM lives on', async () => {
    const deep = (op, d) => `{"op":"${op}","args":` + '['.repeat(d) + ']'.repeat(d) + '}';
    assert(await raw(deep('no-such-op', 1000000)) === 'NoHandler', 'no-such-op');
    assert(await raw(deep('ping-fork', 1000000)) === 'BadRequest', 'ping-fork');
    assert(await raw(deep('ping', 1000000)) === 'TooLargeError', 'ping (#now)');
    assert(await raw(deep('ping', 600)) === 'BadRequest', 'ping, 600 deep');
    assert(await raw(deep('ping-fork', 500)) === 'ok:' + '['.repeat(500) + ']'.repeat(500), 'ping-fork, 500 deep');
    assert(!S.drv.dead && await ch().call('ping', 8, T) === 8, 'ping after');
  });

  await check('review SEM-1/F3: a #now ping answers in under 150 ms while an 8 MiB call is read and an 8 MiB answer written', async () => {
    assert(await ch().call('eval', `WebChannel at: 'big-answer' put: [ :n | String new: n withAll: $x ]. true`, T) === true, 'registered');
    const big = 'x'.repeat(8 * 1024 * 1024);
    for (const [what, start] of [
      ['an 8 MiB call', () => ch().call('ping-fork', big, { timeoutMs: 60000 }).then(v => v.length)],
      ['an 8 MiB answer', () => ch().call('big-answer', 8 * 1024 * 1024, { timeoutMs: 60000 }).then(v => v.length)],
    ]) {
      const p = start();
      await sleep(30);
      const t = now();
      assert(await ch().call('ping', 9, { timeoutMs: 5000 }) === 9, 'ping');
      const ms = now() - t;
      const n = await p;
      console.log(`#   a #now ping while ${what} is in flight: ${ms.toFixed(1)} ms`);
      assert(n === 8 * 1024 * 1024, what + ': ' + n);
      assert(ms < 150, `the ping waited ${ms.toFixed(0)} ms behind ${what}`);
    }
  });

  await check('review F7: the built-in handlers never go missing while registerDefaults runs (no NoHandler meanwhile)', async () => {
    const busy = ch().call('eval', '1 to: 2000 do: [ :i | WebChannel registerDefaults ]. #done', { timeoutMs: 120000 });
    let stop = false; const got = {};
    busy.finally(() => { stop = true; });
    await Promise.all(Array.from({ length: 8 }, async () => {
      while (!stop) {
        const r = await outcome(ch().call('ping', 1, T));
        got[r] = (got[r] || 0) + 1;
        await new Promise(r => setImmediate(r));
      }
    }));
    console.log(`#   pings while registerDefaults ran 2000 times: ${JSON.stringify(got)}`);
    assert(await busy === 'done', 'registerDefaults');
    assert(Object.keys(got).join() === 'ok:1', 'pings ' + JSON.stringify(got));
  });

  // ---- agy's round 2 (each a repro that failed before its fix)

  await check('agy round 2 M1: the dispatcher reads at most 4 KiB of a call whose op comes first: an 8 MiB op, 8 MiB of spaces around a call, long ops, from a VM too, are refused at once, and a #now ping answers meanwhile', async () => {
    const big = 8 * 1024 * 1024;
    for (const [what, body, name, origin] of [
      ['an 8 MiB op', '{"op":"' + 'a'.repeat(big) + '","args":1}', 'BadRequest', 'vm'],
      ['8 MiB of spaces before the call', ' '.repeat(big) + '{"op":"ping","args":1}', 'TooLargeError', 'vm'],
      ['8 MiB of spaces after the call', '{"op":"ping"}' + ' '.repeat(big), 'TooLargeError', 'page'],
      ['an op of 600 characters', '{"op":"' + 'a'.repeat(600) + '","args":1}', 'BadRequest', 'page'],
      ['an op of 600 characters after args', '{"args":1,"op":"' + 'a'.repeat(600) + '"}', 'BadRequest', 'page'],
    ]) {
      // (a full GC first: the image's GC of the 8 MiB records of before is
      // not what is measured)
      await ch().call('eval', 'Smalltalk garbageCollect. true', T);
      const t = now();
      const p = raw(body, { origin }).then(v => [v, now() - t]);
      const pingMs = await ch().call('ping', 1, T).then(() => now() - t);
      const [got, ms] = await p;
      console.log(`#   ${what} (${origin}): ${got} in ${ms.toFixed(1)} ms, a #now ping meanwhile in ${pingMs.toFixed(1)} ms`);
      assert(got === name, what + ': ' + got);
      assert(ms < 150 && pingMs < 150, `${what}: ${ms.toFixed(0)} ms, the ping ${pingMs.toFixed(0)} ms`);
    }
    // the text of NoHandler names the op, cut short
    const e = await S.drv.channel.call(new TextEncoder().encode('{"op":"' + 'b'.repeat(500) + '","args":1}'), T)
      .then(r => Channel.decode(r.status, r.bytes)).then(() => null, e => e);
    assert(e && e.name === 'NoHandler' && e.message.length < 200, 'NoHandler: ' + (e && e.message.length));
    assert(await ch().call('ping', 2, T) === 2, 'ping after');
  });

  await check('agy round 2 M2: calls cancelled while they wait drop their arguments, Waiting stays compact, the stats true (3000 cancelled 4 KiB calls while 64 run)', async () => {
    assert(await ch().call('eval', `WebChannel at: 'waiting-info' mode: #now put: [ :a | | w |
        w := WebChannel classVarNamed: #Waiting.
        { w size. (w count: [ :c | (c instVarNamed: #record) notNil or: [ (c instVarNamed: #args) notNil ] ]) } ]. true`, T) === true, 'registered');
    const sleeps = Array.from({ length: 64 }, () => ch().call('sleep', 4000, { timeoutMs: 30000 }));
    await sleep(50);
    const ac = new AbortController();
    const chunk = 'x'.repeat(4096);
    const waiting = Array.from({ length: 3000 }, () => outcome(ch().call('ping-fork', chunk, { signal: ac.signal, timeoutMs: 30000 })));
    let stats;
    for (let i = 0; i < 300; i++) {
      stats = await ch().call('stats', null, T);
      if (stats.waiting === 3000) break;
      await sleep(10);
    }
    assert(stats.waiting === 3000 && stats.running === 64, 'before ' + JSON.stringify(stats));
    const [held] = await ch().call('waiting-info', null, T);
    ac.abort();
    const got = await Promise.all(waiting);
    assert(got.every(x => x === 'AbortError'), 'aborted ' + [...new Set(got)].join());
    let info;
    for (let i = 0; i < 300; i++) {
      stats = await ch().call('stats', null, T);
      info = await ch().call('waiting-info', null, T);
      if (stats.waiting === 0) break;
      await sleep(10);
    }
    console.log(`#   Waiting: ${held} calls, then ${info[0]} once 3000 were cancelled, ${info[1]} holding arguments; ${JSON.stringify(stats)}`);
    assert(stats.waiting === 0 && stats.running === 64, 'after ' + JSON.stringify(stats));
    assert(info[0] <= 1024 && info[1] === 0, 'Waiting ' + JSON.stringify(info));
    assert((await Promise.all(sleeps)).every(v => v === 4000), 'the sleeps');
    stats = await ch().call('stats', null, T);
    assert(stats.running === 0 && stats.waiting === 0, 'at the end ' + JSON.stringify(stats));
  });

  await check('agy round 2 M3: a number is the nearest Float whatever its digits, beyond the largest one BadRequest, its exponent may have leading zeros; lone surrogates and keys twice are BadRequest', async () => {
    const z = n => '0'.repeat(n);
    for (const [args, want] of [
      ['1.5' + z(400), 'ok:1.5'], ['1' + z(401) + 'e-401', 'ok:1'], ['0.' + z(400) + '15e401', 'ok:1.5'],
      ['1e0000', 'ok:1'], ['-2.5E+0001', 'ok:-25'], ['1e-400', 'ok:0'], ['5e-324', 'ok:5e-324'],
      ['1.7976931348623157e308', 'ok:1.7976931348623157e+308'], ['9007199254740993.0', 'ok:9007199254740992'],
      ['1e309', 'BadRequest'], ['-1e309', 'BadRequest'], ['1e99999999', 'BadRequest'], ['1.7976931348623159e308', 'BadRequest'],
      ['"\\ud800"', 'BadRequest'], ['"\\udc00x"', 'BadRequest'], ['"\\ud83dx"', 'BadRequest'], ['"\\ud83d\\u0041"', 'BadRequest'],
      ['"\\ud83d\\ude00"', 'ok:"\u{1F600}"'],
      ['{"a":1,"a":2}', 'BadRequest'], ['[{"b":{"c":1,"c":1}}]', 'BadRequest'], ['{"a":1,"b":2}', 'ok:{"a":1,"b":2}'],
    ]) for (const op of ['ping-fork', 'ping']) {
      const got = await raw(`{"op":"${op}","args":${args}}`);
      assert(got === want, `${op} ${args.slice(0, 40)}: ${got}, not ${want}`);
    }
    assert(await raw('{"args":1,"op":"ping","op":"ping-fork"}') === 'BadRequest', 'op twice, args first');
    assert(await raw('{"op":"ping","args":1,"op":"ping-fork"}') === 'BadRequest', 'op twice, op first');
  });

  await check('agy round 2 M4: the process that cancels a call (WebChannel cancel) is the channel\'s for Stop, as the calls\' and the dispatcher; ownsProcess: never reads the calls; nothing stays owned, nor alive (weakly owned: a cleanup that hangs forever is garbage)', async () => {
    assert(await ch().call('eval', `WebChannel at: 'slow-cleanup' put: [ :a | [ (Delay forSeconds: 30) wait ] ensure: [ | t |
        t := Time millisecondClockValue. [ Time millisecondClockValue - t < 1500 ] whileTrue ] ].
      WebChannel at: 'owned' mode: #now put: [ :a |
        (Process allSubInstances select: [ :p | p isTerminated not and: [ p name asString beginsWith: 'WebChannel' ] ]) asArray
          collect: [ :p | { p name asString. WebChannel ownsProcess: p } ] ].
      WebChannel at: 'owned-without-calls' mode: #now put: [ :a | | calls answer |
        calls := WebChannel classVarNamed: #Calls.
        WebChannel classVarNamed: #Calls put: Object new.
        answer := [ (Process allSubInstances select: [ :p | p isTerminated not and: [ p name asString beginsWith: 'WebChannel call' ] ]) asArray
            collect: [ :p | WebChannel ownsProcess: p ] ]
          on: Error do: [ :e | e return: e class name asString ].
        WebChannel classVarNamed: #Calls put: calls.
        answer ].
      WebChannel at: 'owned-size' mode: #now put: [ :a | Smalltalk garbageCollect. ((WebChannel classVarNamed: #Owned) ifNil: [ #() ]) count: [ :p | p notNil ] ].
      true`, T) === true, 'registered');
    const sleeping = ch().call('sleep', 1000, T);
    await rejects(ch().call('slow-cleanup', null, { timeoutMs: 200 }), 'TimeoutError');
    await sleep(100);
    const owned = await ch().call('owned', null, T);
    const names = owned.map(([n]) => n.replace(/ \d+$/, ' N'));
    console.log(`#   while a cleanup runs: ${JSON.stringify(owned)}`);
    assert(names.includes('WebChannel cancel') && names.includes('WebChannel call N') && names.includes('WebChannel dispatcher'), 'processes ' + JSON.stringify(owned));
    assert(owned.every(([, mine]) => mine === true), 'not owned: ' + JSON.stringify(owned));
    const without = await ch().call('owned-without-calls', null, T);
    assert(Array.isArray(without) && without.length >= 1 && without.every(x => x === true), 'without the calls: ' + JSON.stringify(without));
    assert(await sleeping === 1000, 'the sleep');
    let size;
    for (let i = 0; i < 100; i++) {
      size = await ch().call('owned-size', null, T);
      if (size === 0) break;
      await sleep(50);
    }
    assert(size === 0, 'still owned: ' + size);
    const left = (await ch().call('owned', null, T)).filter(([n]) => n !== 'WebChannel dispatcher');
    assert(left.length === 0, 'left ' + JSON.stringify(left));
  });

  await check('review API-1: a call to a channel that the image closed rejects at once (ChannelClosedError); it answers again once the image opens it', async () => {
    await S.repl('WebChannel stop');
    assert(!S.drv.channel.isOpen, 'open');
    const t = now();
    const got = await Promise.race([outcome(ch().call('ping', 1)), sleep(2000).then(() => 'pending after 2 s')]);
    assert(got === 'ChannelClosedError', 'a call while closed: ' + got);
    assert(now() - t < 1000, 'it waited');
    await S.repl('WebChannel start');
    assert(await ch().call('ping', 2, T) === 2, 'ping once open again');
    assert(await ch().call('eval', HANDLERS, T) === true, 'registered again');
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
  await check('C1: an image saved while a call runs: the first call of the next VM finds its process terminated, and its stale answer never resolves a call', async () => {
    const stale = outcome(ch().call('eval', '(Delay forSeconds: 30) wait. \'STALE_FROM_SESSION_1\'', { timeoutMs: 60000 }));
    await sleep(100);
    S.drv.feed('Smalltalk snapshot: true andQuit: false\n');
    saved = await S.save();
    await S.waitOut(/st> $/);
    await S.quit();
    assert(await stale === 'VMExitedError', 'session 1 ' + (await stale));
    S = await boot(saved);
    // the first calls of the next VM: the startUp: of its session terminates
    // the stale process (from a process of its own, at once)
    let calls;
    for (let i = 0; i < 10; i++) {
      calls = (await ch().call('processes', null, T)).filter(p => /^WebChannel call/.test(p[0]));
      if (!calls.length) break;
      await sleep(100);
    }
    assert(calls.length === 0, 'stale processes ' + JSON.stringify(calls));
    const first = await outcome(ch().call('eval', '(Delay forMilliseconds: 1500) wait. 1500', { timeoutMs: 8000 }));
    assert(first === 'ok:1500', 'a call of the next VM: ' + first);
    assert(S.drv.channel.opened === 1, 'opened ' + S.drv.channel.opened + ' times');
  });

  await check('C1 + review SEM-3: an image saved by a call: the call does not answer the next VM; the user\'s handlers stay, under built-in names too, a built-in removed stays removed, the built-ins of before go', async () => {
    assert(await ch().call('eval', `WebChannel at: 'mine' put: [ :a | 'mine' ].
      WebChannel at: 'sleep' put: [ :ms | 'my own sleep' ].
      WebChannel at: 'old-builtin' put: [ :a | 'old' ].
      (WebChannel classVarNamed: #Builtins) add: 'old-builtin'.
      WebChannel removeHandler: 'stats'.
      true`, T) === true, 'registered');
    const saver = outcome(ch().call('eval', 'Smalltalk snapshot: true andQuit: false. #saved', { timeoutMs: 10000 }));
    const files = await S.save();
    assert(await saver === 'ok:"saved"', 'the saving call ' + (await saver));
    await S.quit();
    S = await boot(files);
    const first = await outcome(ch().call('eval', '(Delay forMilliseconds: 1000) wait. #first', { timeoutMs: 8000 }));
    assert(first === 'ok:"first"', 'the first call of the next VM: ' + first);
    assert(S.drv.channel.opened === 1, 'opened ' + S.drv.channel.opened + ' times');
    assert(await ch().call('mine', null, T) === 'mine', 'the user\'s handler');
    assert(await ch().call('sleep', 1, T) === 'my own sleep', 'the user\'s sleep');
    await rejects(ch().call('stats', null, T), 'NoHandler');
    await rejects(ch().call('old-builtin', null, T), 'NoHandler');
    assert(await ch().call('ping-fork', 3, T) === 3, 'a built-in');
  });

  await check('review F2: a #now handler that saves the image: the next VM boots it, answers, runs the REPL, with one dispatcher', async () => {
    assert(await ch().call('eval', `WebChannel at: 'save-now' mode: #now put: [ :a | Smalltalk snapshot: true andQuit: false. #saved ]. true`, T) === true, 'registered');
    const saver = outcome(ch().call('save-now', null, { timeoutMs: 15000 }));
    const files = await S.save();
    assert(await saver === 'ok:"saved"', 'the saving call ' + (await saver));
    assert(await ch().call('ping', 1, T) === 1, 'ping in the session that saved');
    await S.quit();
    S = await boot(Object.assign({ ms: 20000 }, files));
    assert(await ch().call('ping', 2, T) === 2, 'ping');
    assert(await ch().call('eval', '3 + 4', T) === 7, 'eval');
    assert((await S.repl('1 + 1')).trim() === '2', 'the REPL');
    let dispatchers;
    for (let i = 0; i < 10; i++) {
      dispatchers = (await ch().call('processes', null, T)).filter(p => p[0] === 'WebChannel dispatcher');
      if (dispatchers.length === 1) break;
      await sleep(100);
    }
    assert(dispatchers.length === 1, 'dispatchers ' + JSON.stringify(dispatchers));
    await S.quit();
  });

  await check('agy round 2 m1: a web-channel.st that does not compile leaves the boot alone (the REPL answers, the channel is absent, stderr says why); a ! in the path of the file is no end of chunk', async () => {
    S = await boot({ channelBytes: new TextEncoder().encode('1 + !\n'), open: false });
    assert((await S.repl('3 + 4')).trim() === '7', 'the REPL');
    assert(/WebChannel: the command channel was not loaded/.test(S.err), 'stderr ' + JSON.stringify(S.err.slice(-300)));
    await rejects(S.ch.whenOpen(500), 'NoChannelError');
    assert(!S.drv.dead && S.exit === null, 'the VM ended');
    await S.quit();
    S = await boot({ channel: '/pharo/st/my!channel.st' });
    assert(await S.ch.call('ping', 'bang', T) === 'bang', 'ping');
    assert((await S.repl('1 + 1')).trim() === '2', 'the REPL');
    await S.quit();
  });

  console.log(`# ${passes} passed, ${failures} failed, ${((now() - t0) / 1000).toFixed(1)} s`);
  process.exit(failures ? 1 : 0);
})();
