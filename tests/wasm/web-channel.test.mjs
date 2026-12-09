// web-channel.test.mjs - unit tests of packaging/emscripten/host/web-channel.js
// (and of the decoding of web/channel-client.js)
//
// usage: node tests/wasm/web-channel.test.mjs
//
// Evaluates web-channel.js alone in a fresh context (no Module) and drives
// PharoWebChannel.create() as the primitives of the WebHostPlugin would:
// the signals (one per drain), the records and the header that the host
// writes (kind, format, origin, id), the cancels first, timeouts and aborts
// before and after the image took a call, the epochs (an answer of another
// opening reaches nobody), closing and opening again, the image that cannot
// allocate a record, BusyError, TooLargeError, whenOpen and the shutdown.
// Several checks are the repros of agy's counter-review of the spike (U1 the
// PrimErrNoMemory deadlock, U2 timeoutMs Infinity, U5 the O(N^2) abort of
// 10,000 calls, U6 a close that left calls pending, U7 an answer that is not
// JSON); they failed on the spike.  watch() tells vm-worker.js when the image
// opens or closes the channel (M5: whenOpen and isOpen over a worker).

import fs from 'node:fs';
import path from 'node:path';
import vm from 'node:vm';
import { fileURLToPath } from 'node:url';

const here = path.dirname(fileURLToPath(import.meta.url));
const src = fs.readFileSync(path.join(here, '..', '..', 'packaging', 'emscripten', 'host', 'web-channel.js'), 'utf8');
const ctx = vm.createContext({ setTimeout, clearTimeout, Promise, Uint8Array, Uint32Array, ArrayBuffer, Error, Map, Set, Math, Number });
vm.runInContext(src + '\n;globalThis.PharoWebChannel = PharoWebChannel;', ctx);
const { PharoWebChannel } = ctx;
const PharoChannel = (await import(path.join(here, '..', '..', 'packaging', 'emscripten', 'web', 'channel-client.js'))).default;

let failures = 0, passes = 0;
async function check(name, f) {
  try { await f(); passes++; console.log('ok - ' + name); }
  catch (e) { failures++; console.log('not ok - ' + name + '\n  ' + ((e && e.stack) || e)); }
}
function assert(c, msg) { if (!c) throw new Error('assertion failed: ' + msg); }
const sleep = ms => new Promise(r => setTimeout(r, ms));
const bytes = s => new TextEncoder().encode(s);
async function rejects(p, name) {
  try { await p; } catch (e) { assert(e.name === name, `${e.name}: ${e.message}, not ${name}`); return e; }
  throw new Error('resolved, not ' + name);
}
const settled = (p, ms = 30) => Promise.race([p.then(v => ({ v }), e => ({ e: e.name })), sleep(ms).then(() => 'pending')]);
function fresh(o = {}) {
  const signals = [];
  const ch = PharoWebChannel.create(Object.assign({ signal: i => { signals.push(i); return true; } }, o));
  // what the image does: take every record there is
  ch.take = () => {
    const out = [];
    for (;;) {
      const n = ch.nextSize();
      if (n < 0) return out;
      const d = new Uint8Array(n);
      assert(ch.next(d) === n, 'next size');
      out.push({ kind: d[0], format: d[1], origin: d[2], zero: d[3], id: d[4] | d[5] << 8 | d[6] << 16 | d[7] << 24,
                 text: new TextDecoder().decode(d.subarray(8)) });
    }
  };
  return { ch, signals };
}

await check('calls wait until the image opens; one signal per drain; the header', async () => {
  const { ch, signals } = fresh();
  const a = ch.call(bytes('a')), b = ch.call(bytes('b'));
  assert(signals.length === 0, 'signalled before open');
  const epoch = ch.open(7);
  assert(epoch > 0 && epoch === ch.epoch, 'epoch ' + epoch);
  assert(signals.join() === '7', 'one signal at open: ' + signals);
  ch.call(bytes('c'), { origin: 'vm' });
  assert(signals.length === 1, 'no second signal while not drained');
  const got = ch.take();
  assert(got.map(m => m.text).join() === 'a,b,c' && got.every(m => m.kind === 1 && m.format === 0 && m.zero === 0), JSON.stringify(got));
  assert(got.map(m => m.origin).join() === '1,1,2', 'origins ' + got.map(m => m.origin));
  ch.call(bytes('d'));
  assert(signals.length === 2, 'a signal after the drain');
  assert(ch.reply(got[0].id, epoch, 0, bytes('A')) === 1, 'reply');
  const r = await a;
  assert(r.status === 0 && new TextDecoder().decode(r.bytes) === 'A', 'answer');
  assert(ch.reply(got[0].id, epoch, 0, bytes('again')) === 0, 'a second reply is nobody\'s');
  assert(ch.reply(got[1].id, epoch + 1, 0, bytes('B')) === 0, 'a reply of another epoch is nobody\'s');
  assert(await settled(b) === 'pending', 'b settled by an answer of another epoch');
  assert(ch.reply(got[1].id, epoch, 0, bytes('B')) === 1, 'the reply of its epoch');
  await rejects(ch.call(bytes('o'), { origin: 'page2' }), 'TypeError');
});

await check('C1: the epochs of two VMs differ; opening again rejects the calls taken (ChannelClosedError), keeps the others', async () => {
  const e1 = fresh().ch.open(3), e2 = fresh().ch.open(3);
  assert(e1 !== e2, 'two VMs, one epoch ' + e1);
  const { ch } = fresh();
  const first = ch.open(3);
  const taken = ch.call(bytes('t'));
  const [m] = ch.take();
  const queued = ch.call(bytes('q'));
  const second = ch.open(4);
  assert(second !== first && second > 0, 'a new epoch');
  await rejects(taken, 'ChannelClosedError');
  assert(ch.reply(m.id, first, 0, bytes('late')) === 0, 'the late answer of the first epoch');
  const [q] = ch.take();
  assert(q.text === 'q', 'the call not taken goes on');
  ch.reply(q.id, second, 0, bytes('Q'));
  assert(new TextDecoder().decode((await queued).bytes) === 'Q', 'its answer');
});

await check('U6 + review API-1: closing rejects every call (ChannelClosedError), and the calls made while closed at once; after the next opening they go through; before the first one they wait', async () => {
  const { ch } = fresh();
  ch.open(5);
  const taken = ch.call(bytes('t'));
  ch.take();
  const queued = ch.call(bytes('q'));
  ch.open(0);
  assert(!ch.isOpen && ch.epoch === 0, 'closed');
  await rejects(taken, 'ChannelClosedError');
  await rejects(queued, 'ChannelClosedError');
  assert(ch.pendingCount === 0, 'pending ' + ch.pendingCount);
  assert(ch.isClosed, 'isClosed');
  await rejects(ch.call(bytes('while closed')), 'ChannelClosedError');
  assert(ch.nextSize() === -1 && ch.pendingCount === 0, 'nothing queued while closed');
  const e = ch.open(6);
  assert(!ch.isClosed, 'isClosed once open again');
  const later = ch.call(bytes('later'));
  const [m] = ch.take();
  ch.reply(m.id, e, 0, bytes('ok'));
  assert((await later).status === 0, 'answered after the opening');
  // never opened: a call waits for the first opening
  const { ch: fresh2 } = fresh();
  const early = fresh2.call(bytes('early'));
  assert(!fresh2.isClosed && await settled(early) === 'pending', 'a call before the first opening');
  fresh2.open(0);
  assert(!fresh2.isClosed && await settled(early) === 'pending', 'a close before any opening closes nothing');
  const e2 = fresh2.open(7);
  const [m2] = fresh2.take();
  fresh2.reply(m2.id, e2, 0, bytes('ok'));
  assert((await early).status === 0, 'answered after the first opening');
});

await check('timeouts and aborts: before the take nothing reaches the image, after it a cancel does, first', async () => {
  const { ch } = fresh();
  const e = ch.open(3);
  const early = ch.call(bytes('early'), { timeoutMs: 20 });
  await rejects(early, 'TimeoutError');
  assert(ch.take().length === 0, 'a timed out call was taken');
  const late = ch.call(bytes('late'), { timeoutMs: 20 });
  const [m] = ch.take();
  ch.call(bytes('other'));
  await rejects(late, 'TimeoutError');
  const next = ch.take();
  assert(next.length === 2 && next[0].kind === 2 && next[0].id === m.id && next[1].text === 'other', 'the cancel first: ' + JSON.stringify(next));
  assert(ch.reply(m.id, e, 0, bytes('x')) === 0, 'the reply of a cancelled call');
  const ac = new AbortController();
  const p = ch.call(bytes('ab'), { signal: ac.signal });
  ac.abort();
  await rejects(p, 'AbortError');
  assert(ch.take().length === 0, 'an aborted call was taken');
});

await check('U2 + minor: timeoutMs Infinity, NaN, negative mean none; beyond 2^31 - 1 it is clamped', async () => {
  const timers = [];
  const { ch } = fresh({ setTimer: (f, ms) => { timers.push(ms); return 1; }, clearTimer: () => {} });
  ch.open(1);
  for (const t of [Infinity, NaN, -5, 0, undefined, '12']) ch.call(bytes('x'), { timeoutMs: t });
  ch.call(bytes('y'), { timeoutMs: 2 ** 40 });
  assert(JSON.stringify(timers) === JSON.stringify([12, 0x7fffffff]), 'timers ' + JSON.stringify(timers));
  const real = fresh().ch;
  real.open(1);
  const inf = real.call(bytes('inf'), { timeoutMs: Infinity });
  assert(await settled(inf, 50) === 'pending', 'Infinity timed out');
  real.shutdown();
  await rejects(inf, 'VMExitedError');
});

await check('U1/C3: the image cannot allocate a record: dropNext rejects its call (NoMemoryError), the next call signals again', async () => {
  const { ch, signals } = fresh();
  const e = ch.open(5);
  const huge = ch.call(bytes('huge'));
  const small = ch.call(bytes('small'));
  const size = ch.nextSize();
  assert(size === 8 + 4, 'size ' + size);
  // primitiveChannelNext: no memory (after a garbage collection): drop it, and go on
  assert(ch.dropNext(size) === 1, 'dropNext');
  await rejects(huge, 'NoMemoryError');
  const [m] = ch.take();
  assert(m.text === 'small', 'the next call: ' + m.text);
  ch.reply(m.id, e, 0, bytes('S'));
  await small;
  const before = signals.length;
  const after = ch.call(bytes('after'));
  assert(signals.length === before + 1, 'not signalled after the drop: STUCK');
  const [a] = ch.take();
  ch.reply(a.id, e, 0, bytes('A'));
  await after;
  // the image gave too small a buffer: the call is rejected, never retried for ever
  const bad = ch.call(bytes('bad'));
  ch.nextSize();
  assert(ch.next(new Uint8Array(3)) === -1, 'next into 3 bytes');
  await rejects(bad, 'ChannelError');
  assert(ch.nextSize() === -1, 'the drain ends');
});

await check('requests: bytes only, at most maxRequestBytes (TooLargeError); BusyError beyond MAX_QUEUED', async () => {
  const { ch } = fresh({ maxRequestBytes: 10 });
  await rejects(ch.call(42), 'TypeError');
  await rejects(ch.call('text'), 'TypeError');
  await rejects(ch.call(new Uint8Array(11)), 'TooLargeError');
  const ok = ch.call(new Uint8Array(10).buffer);
  const view = ch.call(new DataView(new ArrayBuffer(4)));
  const e = ch.open(1);
  const got = ch.take();
  assert(got.length === 2 && got[0].text.length === 10 && got[1].text.length === 4, 'taken ' + got.length);
  got.forEach(m => ch.reply(m.id, e, 0, bytes('')));
  await ok; await view;
  const big = fresh().ch;
  const all = [];
  for (let i = 0; i < PharoWebChannel.MAX_QUEUED; i++) all.push(big.call(bytes('x')).catch(e => e.name));
  await rejects(big.call(bytes('y')), 'BusyError');
  big.shutdown();
  assert((await Promise.all(all)).every(n => n === 'VMExitedError'), 'pending');
});

await check('U5: aborting 10,000 queued calls is linear; the queue skips them', async () => {
  const { ch } = fresh();
  const ac = new AbortController();
  const ps = [];
  for (let i = 0; i < PharoWebChannel.MAX_QUEUED - 1; i++) ps.push(ch.call(bytes('x'), { signal: ac.signal }).catch(e => e.name));
  const keep = ch.call(bytes('keep'));
  const t = performance.now();
  ac.abort();
  const ms = performance.now() - t;
  console.log(`#   aborting ${ps.length} queued calls: ${ms.toFixed(1)} ms (the spike: 357 ms)`);
  assert(ms < 150, 'took ' + ms);
  assert((await Promise.all(ps)).every(n => n === 'AbortError'), 'aborted');
  assert(ch.queuedCount === 1, 'queued ' + ch.queuedCount);
  // calls that time out while the image takes none do not pile up
  for (let i = 0; i < 3 * PharoWebChannel.MAX_QUEUED; i++) {
    const c = new AbortController();
    const p = ch.call(bytes('t'), { signal: c.signal }).catch(() => {});
    c.abort();
    await p;
  }
  assert(ch.queuedCount === 1, 'queued after ' + ch.queuedCount);
  const e = ch.open(2);
  const got = ch.take();
  assert(got.length === 1 && got[0].text === 'keep', 'taken ' + JSON.stringify(got.map(m => m.text)));
  ch.reply(got[0].id, e, 0, bytes('k'));
  await keep;
});

await check('whenOpen; shutdown rejects everything', async () => {
  const { ch } = fresh();
  await rejects(ch.whenOpen(10), 'NoChannelError');
  const w = ch.whenOpen(0), w2 = ch.whenOpen(Infinity);
  ch.open(1);
  await w; await w2;
  const p = ch.call(bytes('x'));
  ch.shutdown();
  await rejects(p, 'VMExitedError');
  await rejects(ch.call(bytes('z')), 'VMExitedError');
  await rejects(ch.whenOpen(10), 'VMExitedError');
  assert(ch.open(2) === 0 && ch.nextSize() === -1, 'dead');
});

await check('M5: watch() tells after the primitive (never inside it) every opening, closing and the shutdown; it can be forgotten', async () => {
  const { ch } = fresh();
  const seen = [];
  const forget = ch.watch(() => seen.push([ch.isOpen, ch.epoch > 0, ch.gone]));
  ch.watch(() => { throw new Error('a watcher that fails'); });
  ch.open(5);
  assert(seen.length === 0, 'inside the primitive: ' + JSON.stringify(seen));
  await sleep(0);
  ch.open(0);
  ch.open(0);                           // (already closed: no news)
  await sleep(0);
  ch.open(6);
  await sleep(0);
  ch.shutdown();
  await sleep(0);
  assert(JSON.stringify(seen) === JSON.stringify([[true, true, false], [false, false, false], [true, true, false], [false, false, true]]),
         'seen ' + JSON.stringify(seen));
  forget();
  const { ch: other } = fresh();
  let n = 0;
  const f = other.watch(() => n++);
  f();
  other.open(5);
  await sleep(0);
  assert(n === 0, 'forgotten');
});

await check('U7 + minor: the client rejects an answer that is not JSON, and names an error whose text is empty', async () => {
  const enc = s => new TextEncoder().encode(s);
  assert(PharoChannel.decode(0, enc('[1,2]')).length === 2, 'value');
  let e = null;
  try { PharoChannel.decode(0, enc('NaN')); } catch (x) { e = x; }
  assert(e && e.name === 'SerializationError', 'NaN: ' + (e && e.name));
  for (const [status, body, name, message] of [
    [1, '{"error":"ZeroDivide","message":"divided by zero"}', 'ZeroDivide', 'divided by zero'],
    [1, '{"error":"Error","message":""}', 'Error', 'Error'],
    [4, '{"error":"SerializationError","message":"the answer, an OrderedCollection(), is not JSON"}', 'SerializationError', null],
    [4, '{"error":"BusyError","message":"x"}', 'BusyError', 'x'],
    [2, '{"error":"BadRequest","message":"the op of a call is a string"}', 'BadRequest', null],
    [3, 'not json', 'NoHandler', 'NoHandler'],
    [9, '{}', 'ChannelError', 'ChannelError'],
  ]) {
    e = null;
    try { PharoChannel.decode(status, enc(body)); } catch (x) { e = x; }
    assert(e && e.name === name && (message === null || e.message === message), `${status} ${body}: ${e && e.name} ${e && e.message}`);
  }
});

await check('agy round 2 m2: an origin is page or vm, never a name that every object has (toString, __proto__, ...): TypeError, never a throw', async () => {
  const { ch } = fresh();
  ch.open(3);
  for (const origin of ['toString', '__proto__', 'constructor', 'hasOwnProperty', 'valueOf', 1, null, {}, Symbol('page')]) {
    let p;
    try { p = ch.call(bytes('{"op":"ping"}'), { origin }); } catch (e) { throw new Error('call threw for ' + String(origin) + ': ' + e.message); }
    const r = await settled(p);
    assert(r.e === 'TypeError', String(origin) + ': ' + JSON.stringify(r));
  }
  assert(ch.take().length === 0, 'something reached the image');
  ch.call(bytes('p'), { origin: 'page' });
  ch.call(bytes('v'), { origin: 'vm' });
  assert(ch.take().map(m => m.origin).join() === '1,2', 'page and vm');
});

await check('agy round 2 m2: cancelling 150,000 calls that the image took is linear (the cancels are a queue with a head index), in order', async () => {
  const { ch } = fresh();
  const epoch = ch.open(4);
  const ids = [];
  const all = [];
  for (let k = 0; k < 15; k++) {
    for (let i = 0; i < 10000; i++) all.push(ch.call(bytes('x'), { onId: id => ids.push(id) }).catch(e => e.name));
    assert(ch.take().length === 10000, 'taken');
  }
  for (const id of ids) ch.cancel(id);
  const t = performance.now();
  let n = 0, last = 0, ordered = true;
  for (;;) {
    const size = ch.nextSize();
    if (size < 0) break;
    const d = new Uint8Array(size);
    ch.next(d);
    const id = d[4] | d[5] << 8 | d[6] << 16 | d[7] << 24;
    if (d[0] !== 2 || id <= last) ordered = false;
    last = id;
    n++;
  }
  const ms = performance.now() - t;
  console.log(`#   150,000 cancels taken in ${ms.toFixed(1)} ms`);
  assert(n === 150000 && ordered, `cancels ${n}, in order ${ordered}`);
  assert(ms < 300, 'took ' + ms.toFixed(0) + ' ms');
  assert((await Promise.all(all)).every(x => x === 'AbortError'), 'rejected');
  assert(epoch === ch.epoch, 'epoch');
});

console.log(`# ${passes} passed, ${failures} failed`);
process.exit(failures ? 1 : 0);
