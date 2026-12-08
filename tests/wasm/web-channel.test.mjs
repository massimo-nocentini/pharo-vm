// web-channel.test.mjs - unit tests of packaging/emscripten/host/web-channel.js (SPIKE)
//
// usage: node tests/wasm/web-channel.test.mjs
//
// Evaluates web-channel.js alone in a fresh context (no Module) and drives
// PharoWebChannel.create() as the primitives of the WebHostPlugin would:
// the signals (one per drain), the records, the cancels first and alone when
// the image is full, timeouts and aborts before and after the image took a
// call, the replies nobody waits for, BusyError, whenOpen and the shutdown.

import fs from 'node:fs';
import path from 'node:path';
import vm from 'node:vm';
import { fileURLToPath } from 'node:url';

const here = path.dirname(fileURLToPath(import.meta.url));
const src = fs.readFileSync(path.join(here, '..', '..', 'packaging', 'emscripten', 'host', 'web-channel.js'), 'utf8');
const ctx = vm.createContext({ setTimeout, clearTimeout, Promise, Uint8Array, Error, Map });
vm.runInContext(src + '\n;globalThis.PharoWebChannel = PharoWebChannel;', ctx);
const { PharoWebChannel } = ctx;

let failures = 0, passes = 0;
async function check(name, f) {
  try { await f(); passes++; console.log('ok - ' + name); }
  catch (e) { failures++; console.log('not ok - ' + name + '\n  ' + ((e && e.stack) || e)); }
}
function assert(c, msg) { if (!c) throw new Error('assertion failed: ' + msg); }
const sleep = ms => new Promise(r => setTimeout(r, ms));
const bytes = s => new TextEncoder().encode(s);
async function rejects(p, name) {
  try { await p; } catch (e) { assert(e.name === name, `${e.name}: ${e.message}, not ${name}`); return; }
  throw new Error('resolved');
}
function fresh() {
  const signals = [];
  const ch = PharoWebChannel.create({ signal: i => { signals.push(i); return true; } });
  // what the image does: take every record there is
  ch.take = (callsToo = true) => {
    const out = [];
    for (;;) {
      const n = ch.nextSize(callsToo);
      if (n < 0) return out;
      const d = new Uint8Array(n);
      assert(ch.next(d, callsToo) === n, 'next size');
      out.push({ kind: d[0], id: d[1] | d[2] << 8 | d[3] << 16 | d[4] << 24, text: new TextDecoder().decode(d.subarray(5)) });
    }
  };
  return { ch, signals };
}

await check('calls wait until the image opens; one signal per drain', async () => {
  const { ch, signals } = fresh();
  const a = ch.call(bytes('a')), b = ch.call(bytes('b'));
  assert(signals.length === 0, 'signalled before open');
  ch.open(7);
  assert(signals.join() === '7', 'one signal at open: ' + signals);
  ch.call(bytes('c'));
  assert(signals.length === 1, 'no second signal while not drained');
  const got = ch.take();
  assert(got.map(m => m.text).join() === 'a,b,c' && got.every(m => m.kind === 1), JSON.stringify(got));
  ch.call(bytes('d'));
  assert(signals.length === 2, 'a signal after the drain');
  assert(ch.reply(got[0].id, 0, bytes('A')) === 1, 'reply');
  const r = await a;
  assert(r.status === 0 && new TextDecoder().decode(r.bytes) === 'A', 'answer');
  assert(ch.reply(got[0].id, 0, bytes('again')) === 0, 'a second reply is nobody\'s');
  void b;
});

await check('timeouts and aborts: before the take nothing reaches the image, after it a cancel does, first', async () => {
  const { ch } = fresh();
  ch.open(3);
  const early = ch.call(bytes('early'), { timeoutMs: 20 });
  await rejects(early, 'TimeoutError');
  assert(ch.take().length === 0, 'a timed out call was taken');
  const late = ch.call(bytes('late'), { timeoutMs: 20 });
  const [m] = ch.take();
  ch.call(bytes('other'));
  await rejects(late, 'TimeoutError');
  const next = ch.take(false);
  assert(next.length === 1 && next[0].kind === 2 && next[0].id === m.id, 'only the cancel when full: ' + JSON.stringify(next));
  assert(ch.take().map(x => x.text).join() === 'other', 'then the call');
  assert(ch.reply(m.id, 0, bytes('x')) === 0, 'the reply of a cancelled call');
  const ac = new AbortController();
  const p = ch.call(bytes('ab'), { signal: ac.signal });
  ac.abort();
  await rejects(p, 'AbortError');
});

await check('BusyError beyond MAX_QUEUED; whenOpen; shutdown rejects everything', async () => {
  const { ch } = fresh();
  const all = [];
  for (let i = 0; i < PharoWebChannel.MAX_QUEUED; i++) all.push(ch.call(bytes('x')).catch(e => e.name));
  await rejects(ch.call(bytes('y')), 'BusyError');
  await rejects(ch.whenOpen(10), 'NoChannelError');
  const w = ch.whenOpen(0);
  ch.open(1);
  await w;
  ch.shutdown();
  const names = await Promise.all(all);
  assert(names.every(n => n === 'VMExitedError'), 'pending: ' + names[0]);
  await rejects(ch.call(bytes('z')), 'VMExitedError');
  assert(ch.open(2) === 0 && ch.nextSize(true) === -1, 'dead');
});

console.log(`# ${passes} passed, ${failures} failed`);
process.exit(failures ? 1 : 0);
