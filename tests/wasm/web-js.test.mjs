// web-js.test.mjs - standalone unit tests of packaging/emscripten/host/web-js.js
//
// usage: node tests/wasm/web-js.test.mjs
//
// Evaluates host/web-js.js in a fresh vm context (as web-channel.test.mjs does
// for host/web-channel.js) and drives open/invoke/copyReply/dropReply/release/
// nextEvent/shutdown as WebJSPlugin.c would.

import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import vm from 'node:vm';

const srcdir = path.resolve(path.dirname(new URL(import.meta.url).pathname), '../..');
const code = fs.readFileSync(path.join(srcdir, 'packaging/emscripten/host/web-js.js'), 'utf8');
const sandbox = {
  TextEncoder, TextDecoder, DataView, Uint8Array, Uint32Array, ArrayBuffer,
  BigInt, Map, Set, WeakMap, WeakRef, FinalizationRegistry, Proxy, Reflect,
  Object, Error, TypeError, Number, String, Array, Math, crypto,
  Promise, setTimeout, clearTimeout,
};
vm.runInNewContext(code, sandbox);
const W = sandbox.PharoWebJS;
assert.ok(W && typeof W.create === 'function', 'PharoWebJS.create exported');

const enc = new TextEncoder();
const dec = new TextDecoder();

function u32le(n) {
  const b = new Uint8Array(4);
  new DataView(b.buffer).setUint32(0, n >>> 0, true);
  return b;
}
function i32le(n) {
  const b = new Uint8Array(4);
  new DataView(b.buffer).setInt32(0, n | 0, true);
  return b;
}
function strTlv(s) {
  const b = enc.encode(s);
  return concat([new Uint8Array([W.TAG_STRING]), u32le(b.length), b]);
}
function concat(parts) {
  const out = new Uint8Array(parts.reduce((n, p) => n + p.length, 0));
  let at = 0;
  for (const p of parts) { out.set(p, at); at += p.length; }
  return out;
}
function req(op, epoch, target, ...parts) {
  return concat([new Uint8Array([op]), u32le(epoch), u32le(target), ...parts]);
}
function call(svc, bytes) {
  const n = svc.invoke(bytes);
  assert.ok(n > 0, 'invoke returned ' + n);
  const out = new Uint8Array(n);
  assert.equal(svc.copyReply(out), n);
  return out;
}
function decodeReply(buf) {
  const status = buf[0];
  const view = new DataView(buf.buffer, buf.byteOffset, buf.byteLength);
  let pos = 1;
  function readVal() {
    const tag = buf[pos++];
    if (tag === W.TAG_NULL) return null;
    if (tag === W.TAG_UNDEFINED) return undefined;
    if (tag === W.TAG_FALSE) return false;
    if (tag === W.TAG_TRUE) return true;
    if (tag === W.TAG_INT32) { const v = view.getInt32(pos, true); pos += 4; return v; }
    if (tag === W.TAG_FLOAT64) { const v = view.getFloat64(pos, true); pos += 8; return v; }
    if (tag === W.TAG_INT64) { const v = Number(view.getBigInt64(pos, true)); pos += 8; return v; }
    if (tag === W.TAG_STRING) { const len = view.getUint32(pos, true); pos += 4; const s = dec.decode(buf.subarray(pos, pos + len)); pos += len; return s; }
    if (tag === W.TAG_HANDLE) { const id = view.getUint32(pos, true); const ep = view.getUint32(pos + 4, true); pos += 8; return { $handle: id, $epoch: ep }; }
    if (tag === W.TAG_ARRAY) { const n = view.getUint32(pos, true); pos += 4; const a = []; for (let i = 0; i < n; i++) a.push(readVal()); return a; }
    if (tag === W.TAG_BYTES) { const len = view.getUint32(pos, true); pos += 4; const s = buf.subarray(pos, pos + len).slice(); pos += len; return s; }
    throw new Error('unknown tag ' + tag);
  }
  if (status === W.STATUS_OK) return { ok: true, value: readVal() };
  return { ok: false, status, name: readVal(), message: readVal() };
}

let passed = 0, failed = 0;
function check(name, fn) {
  try { fn(); passed++; console.log('ok - ' + name); }
  catch (e) { failed++; console.error('not ok - ' + name); console.error('  ' + ((e && e.stack) || e)); }
}

check('disabled by default unless Module.enableWebJS is set', () => {
  const s1 = { ...sandbox, Module: { pharoHost: { signal() { return true; }, add() {} } } };
  vm.runInNewContext(code, s1);
  assert.equal(s1.Module.webJS, undefined);

  const s2 = { ...sandbox, Module: { enableWebJS: true, pharoHost: { signal() { return true; }, add() {} } } };
  vm.runInNewContext(code, s2);
  assert.ok(s2.Module.webJS && s2.Module.webJS.isAvailable);
});

check('primitives, objects, methods, new, handles, release, and dropReply on OOM', () => {
  const fakeGlobal = {
    num: 42,
    big: 1700000000000,
    flt: 3.5,
    str: 'hello \u2603',
    arr: [1, 'two', true, null, { x: 9 }],
    Maker: class Maker { constructor(v) { this.v = v; } double() { return this.v * 2; } },
    fail() { throw new TypeError('bad input'); },
  };
  const svc = W.create({ global: fakeGlobal });
  const epoch = svc.open(5);
  assert.ok(epoch > 0);

  // Get primitives
  assert.deepEqual(decodeReply(call(svc, req(W.OP_GET, epoch, 0, strTlv('num')))), { ok: true, value: 42 });
  assert.deepEqual(decodeReply(call(svc, req(W.OP_GET, epoch, 0, strTlv('big')))), { ok: true, value: 1700000000000 });
  assert.deepEqual(decodeReply(call(svc, req(W.OP_GET, epoch, 0, strTlv('flt')))), { ok: true, value: 3.5 });
  assert.deepEqual(decodeReply(call(svc, req(W.OP_GET, epoch, 0, strTlv('str')))), { ok: true, value: 'hello \u2603' });

  // Array with nested object handle
  const arrRes = decodeReply(call(svc, req(W.OP_GET, epoch, 0, strTlv('arr'))));
  assert.equal(arrRes.ok, true);
  assert.equal(arrRes.value[0], 1);
  assert.equal(arrRes.value[1], 'two');
  assert.equal(arrRes.value[2], true);
  assert.equal(arrRes.value[3], null);
  assert.ok(arrRes.value[4].$handle > 0);
  const nestedHandle = arrRes.value[4].$handle;
  assert.equal(svc.handleCount, 1);
  assert.equal(decodeReply(call(svc, req(W.OP_GET, epoch, nestedHandle, strTlv('x')))).value, 9);

  // Release handle -> handleCount back to 0, subsequent access errors
  assert.equal(svc.release(nestedHandle, epoch), 1);
  assert.equal(svc.release(nestedHandle, epoch), 0);
  assert.equal(svc.handleCount, 0);
  const stale = decodeReply(call(svc, req(W.OP_GET, epoch, nestedHandle, strTlv('x'))));
  assert.equal(stale.ok, false);
  assert.equal(stale.status, W.STATUS_BRIDGE_ERROR);
  assert.equal(stale.name, 'WebJSHandleError');

  // new Maker(21) -> call double() -> 42
  const ctorH = decodeReply(call(svc, req(W.OP_GET, epoch, 0, strTlv('Maker')))).value.$handle;
  const instH = decodeReply(call(svc, req(W.OP_NEW, epoch, ctorH, u32le(1), new Uint8Array([W.TAG_INT32]), i32le(21)))).value.$handle;
  assert.equal(decodeReply(call(svc, req(W.OP_CALL_METHOD, epoch, instH, strTlv('double'), u32le(0)))).value, 42);

  // JS exception -> STATUS_JS_ERROR
  const ex = decodeReply(call(svc, req(W.OP_CALL_METHOD, epoch, 0, strTlv('fail'), u32le(0))));
  assert.equal(ex.ok, false);
  assert.equal(ex.status, W.STATUS_JS_ERROR);
  assert.equal(ex.name, 'TypeError');
  assert.equal(ex.message, 'bad input');

  // dropReply releases minted handles cleanly on C OOM
  const before = svc.handleCount;
  const len = svc.invoke(req(W.OP_NEW, epoch, ctorH, u32le(1), new Uint8Array([W.TAG_INT32]), i32le(7)));
  assert.ok(len > 0);
  assert.equal(svc.handleCount, before + 1);
  svc.dropReply();
  assert.equal(svc.handleCount, before);

  svc.shutdown();
  assert.equal(svc.isAvailable, false);
  assert.equal(svc.handleCount, 0);
});

check('DOM events: addEventListener, preventDefault, stopPropagation, once, queue, signal, shutdown cleanup', () => {
  const signals = [];
  const registered = [];
  const removed = [];
  const target = {
    addEventListener(type, fn, opts) { registered.push({ type, fn, opts }); },
    removeEventListener(type, fn, cap) { removed.push({ type, fn, cap }); },
  };
  const svc = W.create({ global: { btn: target }, signal: idx => { signals.push(idx); return true; } });
  const epoch = svc.open(9);
  const btnH = decodeReply(call(svc, req(W.OP_GET, epoch, 0, strTlv('btn')))).value.$handle;

  // Register listener id=1 with preventDefault(2) | stopPropagation(4) | once(8) = 14
  const addRes = decodeReply(call(svc, req(W.OP_ADD_LISTENER, epoch, btnH, u32le(1), new Uint8Array([14]), strTlv('click'))));
  assert.deepEqual(addRes, { ok: true, value: true });
  assert.equal(svc.listenerCount, 1);
  assert.equal(registered.length, 1);

  // Fire event
  let prevented = false, stopped = false;
  const fakeEvent = { type: 'click', preventDefault() { prevented = true; }, stopPropagation() { stopped = true; } };
  registered[0].fn(fakeEvent);
  assert.equal(prevented, true);
  assert.equal(stopped, true);
  assert.deepEqual(signals, [9]);
  assert.equal(svc.listenerCount, 0); // once auto-unregistered
  assert.equal(svc.queuedEventCount, 1);

  // Pop event record
  assert.equal(svc.nextEventSize(), W.EVENT_RECORD_SIZE);
  const rec = new Uint8Array(W.EVENT_RECORD_SIZE);
  assert.equal(svc.nextEvent(rec), W.EVENT_RECORD_SIZE);
  const dv = new DataView(rec.buffer);
  assert.equal(dv.getUint32(0, true), 1);       // listenerId
  const evHandle = dv.getUint32(4, true);
  assert.ok(evHandle > 0);
  assert.equal(dv.getUint32(8, true), epoch);
  assert.equal(rec[12], 1);                     // onceFired
  assert.equal(svc.nextEventSize(), -1);        // drained

  // Read event.type through evHandle
  assert.equal(decodeReply(call(svc, req(W.OP_GET, epoch, evHandle, strTlv('type')))).value, 'click');

  // Add another listener and verify shutdown removes it
  decodeReply(call(svc, req(W.OP_ADD_LISTENER, epoch, btnH, u32le(2), new Uint8Array([0]), strTlv('keydown'))));
  assert.equal(svc.listenerCount, 1);
  svc.shutdown();
  assert.equal(svc.listenerCount, 0);
  assert.equal(removed.length, 1);
  assert.equal(removed[0].type, 'keydown');
});

check('cyclic array falls back to handle without crashing', () => {
  const cyc = [1];
  cyc.push(cyc);
  const svc = W.create({ global: { cyc } });
  const epoch = svc.open(3);
  const res = decodeReply(call(svc, req(W.OP_GET, epoch, 0, strTlv('cyc'))));
  assert.equal(res.ok, true);
  assert.equal(res.value[0], 1);
  assert.ok(res.value[1].$handle > 0, 'cyclic inner ref became a handle');
});

check('stale epoch rejects calls and releases nothing', () => {
  const svc = W.create({ global: { obj: { a: 1 } } });
  const ep1 = svc.open(3);
  const h1 = decodeReply(call(svc, req(W.OP_GET, ep1, 0, strTlv('obj')))).value.$handle;
  const ep2 = svc.open(3);
  assert.notEqual(ep1, ep2);
  assert.equal(svc.handleCount, 0);
  assert.equal(svc.totalAllocated, svc.totalReleased);
  const res = decodeReply(call(svc, req(W.OP_GET, ep1, h1, strTlv('a'))));
  assert.equal(res.ok, false);
  assert.equal(res.name, 'WebJSHandleError');
  assert.equal(svc.release(h1, ep1), 0);
});

check('exotic throws (null-proto, throwing getters, Symbol, null) and __proto__ dict key are handled safely', () => {
  const g = {
    throwNullProto() { throw Object.create(null); },
    throwBadGetter() { throw { get name() { throw new Error('n'); }, get message() { throw new Error('m'); } }; },
    throwSym() { throw Symbol('secret'); },
    throwNull() { throw null; },
    frozen: Object.freeze({ x: 1 }),
    checkProto(obj) { return Object.getPrototypeOf(obj) !== null && Object.prototype.hasOwnProperty.call(obj, '__proto__') && obj.__proto__ === 7; },
  };
  const svc = W.create({ global: g });
  const ep = svc.open(3);

  for (const fn of ['throwNullProto', 'throwBadGetter', 'throwSym', 'throwNull']) {
    const res = decodeReply(call(svc, req(W.OP_CALL_METHOD, ep, 0, strTlv(fn), u32le(0))));
    assert.equal(res.ok, false, fn + ' returned error');
    assert.equal(res.status, W.STATUS_JS_ERROR, fn + ' status');
    assert.equal(res.name, 'Error', fn + ' name');
  }

  // Strict mode: writing frozen property raises TypeError
  const frozenH = decodeReply(call(svc, req(W.OP_GET, ep, 0, strTlv('frozen')))).value.$handle;
  const setFrozen = decodeReply(call(svc, req(W.OP_SET, ep, frozenH, strTlv('x'), new Uint8Array([W.TAG_INT32]), i32le(2))));
  assert.equal(setFrozen.ok, false);
  assert.equal(setFrozen.name, 'TypeError');

  // TAG_DICT with __proto__ defines own property without prototype mutation
  const dictVal = concat([new Uint8Array([W.TAG_DICT]), u32le(1), strTlv('__proto__'), new Uint8Array([W.TAG_INT32]), i32le(7)]);
  const protoRes = decodeReply(call(svc, req(W.OP_CALL_METHOD, ep, 0, strTlv('checkProto'), u32le(1), dictVal)));
  assert.deepEqual(protoRes, { ok: true, value: true });
});

check('reply encoder budget, shared sub-arrays, and live-getter arrays (no DoS or TLV desync)', () => {
  const row = new Array(10000).fill(7);
  const square10k = new Array(10000).fill(row);
  let dag = [1];
  for (let i = 0; i < 26; i++) dag = [dag, dag];
  const bigStrings = new Array(500).fill('x'.repeat(20000)); // 10 MB > 4 MiB reply budget
  const shrinking = () => {
    const inner = [0, 'b', 'c'];
    Object.defineProperty(inner, 0, { get() { inner.length = 1; return 'a'; }, configurable: true, enumerable: true });
    return [inner, 'x', 'y'];
  };
  const growing = () => {
    const inner = ['a'];
    Object.defineProperty(inner, 0, { get() { inner.length = 1; inner.push('INJECTED'); return 'a'; }, configurable: true, enumerable: true });
    return [inner, 'z'];
  };
  const lenProxy = () => {
    let n = 0;
    return new Proxy([1, 2, 3], { get(t, k) { if (k === 'length') return (n++ === 0) ? 3 : 1; return Reflect.get(t, k); } });
  };
  const revoked = () => { const r = Proxy.revocable([], {}); r.revoke(); return r.proxy; };

  const svc = W.create({ global: { square10k, dag, bigStrings, shrinking, growing, lenProxy, revoked } });
  const ep = svc.open(3);

  const t0 = Date.now();
  const sq = decodeReply(call(svc, req(W.OP_GET, ep, 0, strTlv('square10k'))));
  assert.ok(Date.now() - t0 < 500, 'square10k fast');
  assert.equal(sq.ok, true);
  assert.ok(sq.value.$handle > 0, 'square10k fell back to a single handle');
  assert.equal(svc.handleCount, 1, 'no leaked handles from rollback');
  svc.release(sq.value.$handle, ep);

  const bs = decodeReply(call(svc, req(W.OP_GET, ep, 0, strTlv('bigStrings'))));
  assert.equal(bs.ok, true);
  assert.ok(bs.value.$handle > 0, 'over-byte-budget array fell back to handle');
  svc.release(bs.value.$handle, ep);

  const dg = decodeReply(call(svc, req(W.OP_GET, ep, 0, strTlv('dag'))));
  assert.equal(dg.ok, true);
  assert.ok(Array.isArray(dg.value) && dg.value.length === 2 && dg.value[1].$handle > 0, 'dag shared branch became handle');

  assert.deepEqual(decodeReply(call(svc, req(W.OP_CALL_METHOD, ep, 0, strTlv('shrinking'), u32le(0)))),
    { ok: true, value: [['a', undefined, undefined], 'x', 'y'] });
  assert.deepEqual(decodeReply(call(svc, req(W.OP_CALL_METHOD, ep, 0, strTlv('growing'), u32le(0)))),
    { ok: true, value: [['a'], 'z'] });
  assert.deepEqual(decodeReply(call(svc, req(W.OP_CALL_METHOD, ep, 0, strTlv('lenProxy'), u32le(0)))),
    { ok: true, value: [1, 2, 3] });
  const rev = decodeReply(call(svc, req(W.OP_CALL_METHOD, ep, 0, strTlv('revoked'), u32le(0))));
  assert.equal(rev.ok, true);
  assert.ok(rev.value.$handle > 0, 'revoked proxy encoded as handle without throwing');
  svc.shutdown();
});

check('token-keyed replies, custom global OP_EVAL refusal, OP_VALUE, weak detached listener preservation, per-listener pause, GC throttling & cumulative encoder work budget', () => {
  const signals = [];
  let fakeNow = 1000;
  class Node {
    constructor(tag) { this.tag = tag; this.parentNode = null; this.children = []; this._l = []; }
    appendChild(c) { c.parentNode = this; this.children.push(c); return c; }
    remove() { if (this.parentNode) { this.parentNode.children = this.parentNode.children.filter(x => x !== this); this.parentNode = null; } }
    addEventListener(type, fn, opts) { this._l.push({ type, fn, capture: typeof opts === 'boolean' ? opts : !!(opts && opts.capture) }); }
    removeEventListener(type, fn, cap) { this._l = this._l.filter(l => !(l.type === type && l.fn === fn && l.capture === cap)); }
    fire(ev) { for (const l of this._l.slice()) l.fn(ev); }
  }
  const body = new Node('body');
  const g = {
    document: { body },
    makeObj: () => ({ x: 1 }),
    makeBtn: () => new Node('button'),
    inp: { value: 'hello' },
    fn: x => (x === undefined ? 'noarg' : 'arg:' + x),
  };
  const svc = W.create({ global: g, maxHandles: 12, maxEvents: 4, now: () => fakeNow, signal: idx => { signals.push(idx); return true; } });
  const ep = svc.open(7);

  // 1. Token-keyed replies: two overlapping invokes never clobber each other
  const r1 = svc.invokeToken(req(W.OP_CALL_METHOD, ep, 0, strTlv('makeObj'), u32le(0)));
  const r2 = svc.invokeToken(req(W.OP_CALL_METHOD, ep, 0, strTlv('makeObj'), u32le(0)));
  assert.notEqual(r1.token, r2.token);
  assert.equal(r1.hasHandles, true);
  assert.equal(svc.pendingReplyCount, 2);
  assert.equal(svc.handleCount, 2);
  // Copy r1 with deferClaim=true, then drop r1 -> only r1's handle is freed; r2 stays intact
  assert.equal(svc.copyReplyToken(new Uint8Array(r1.size), r1.token, true), r1.size);
  assert.equal(svc.dropReplyToken(r1.token), true);
  assert.equal(svc.dropReplyToken(r1.token), false, 'dropping already-dropped token returns false');
  assert.equal(svc.handleCount, 1, 'only r1 handle was freed');
  const buf2 = new Uint8Array(r2.size);
  assert.equal(svc.copyReplyToken(buf2, r2.token, true), r2.size);
  assert.equal(svc.claimReplyToken(r2.token), true);
  assert.equal(svc.dropReplyToken(r2.token), false, 'dropping claimed token returns false');
  assert.equal(svc.pendingReplyCount, 0);
  const h2 = decodeReply(buf2).value.$handle;
  assert.equal(svc.release(h2, ep), 1);
  assert.equal(svc.handleCount, 0);

  // 2. OP_EVAL refuses any custom global (even one with its own eval property)
  const evErr = decodeReply(call(svc, req(W.OP_EVAL, ep, 0, strTlv('1 + 1'))));
  assert.equal(evErr.ok, false);
  assert.equal(evErr.status, W.STATUS_BRIDGE_ERROR);
  assert.equal(evErr.name, 'WebJSSecurityError');
  const svcWithEval = W.create({ global: { eval: () => 999 } });
  const epEv = svcWithEval.open(8);
  const evErr2 = decodeReply(call(svcWithEval, req(W.OP_EVAL, epEv, 0, strTlv('1 + 1'))));
  assert.equal(evErr2.ok, false);
  assert.equal(evErr2.status, W.STATUS_BRIDGE_ERROR);
  assert.equal(evErr2.name, 'WebJSSecurityError');
  svcWithEval.shutdown();

  // 3. OP_VALUE gets/sets property on non-function and calls function
  const inpH = decodeReply(call(svc, req(W.OP_GET, ep, 0, strTlv('inp')))).value.$handle;
  assert.equal(decodeReply(call(svc, req(W.OP_VALUE, ep, inpH, new Uint8Array([0])))).value, 'hello');
  assert.equal(decodeReply(call(svc, req(W.OP_VALUE, ep, inpH, new Uint8Array([1]), strTlv('world')))).value, 'world');
  assert.equal(g.inp.value, 'world');
  const fnH = decodeReply(call(svc, req(W.OP_GET, ep, 0, strTlv('fn')))).value.$handle;
  assert.equal(decodeReply(call(svc, req(W.OP_VALUE, ep, fnH, new Uint8Array([0])))).value, 'noarg');
  assert.equal(decodeReply(call(svc, req(W.OP_VALUE, ep, fnH, new Uint8Array([1]), strTlv('42')))).value, 'arg:42');
  svc.release(inpH, ep);
  svc.release(fnH, ep);

  // 4. Releasing a handle of a detached-but-reachable node does NOT unregister its listener (Item 5)
  const offscreenBtn = new Node('button');
  g.offscreenBtn = offscreenBtn;
  const btnH = decodeReply(call(svc, req(W.OP_GET, ep, 0, strTlv('offscreenBtn')))).value.$handle;
  decodeReply(call(svc, req(W.OP_ADD_LISTENER, ep, btnH, u32le(55), new Uint8Array([0]), strTlv('click'))));
  assert.equal(svc.listenerCount, 1);
  assert.equal(svc.release(btnH, ep), 1);
  assert.equal(svc.listenerCount, 1, 'detached-but-reachable node keeps its listener after handle release');
  assert.equal(offscreenBtn._l.length, 1);
  decodeReply(call(svc, req(W.OP_REMOVE_LISTENER, ep, 0, u32le(55))));
  assert.equal(svc.listenerCount, 0);

  // 5. Per-listener pause/unpause: paused listener A does not starve active listener B (Item 4)
  const btnA = new Node('button'), btnB = new Node('button');
  body.appendChild(btnA); body.appendChild(btnB);
  g.btnA = btnA; g.btnB = btnB;
  const aH = decodeReply(call(svc, req(W.OP_GET, ep, 0, strTlv('btnA')))).value.$handle;
  const bH = decodeReply(call(svc, req(W.OP_GET, ep, 0, strTlv('btnB')))).value.$handle;
  decodeReply(call(svc, req(W.OP_ADD_LISTENER, ep, aH, u32le(61), new Uint8Array([0]), strTlv('click'))));
  decodeReply(call(svc, req(W.OP_ADD_LISTENER, ep, bH, u32le(62), new Uint8Array([0]), strTlv('click'))));
  svc.setListenerPaused(61, true);
  // Flood A up to maxEvents=4, then fire B: B must evict one of A's paused events and deliver immediately
  for (let i = 0; i < 4; i++) btnA.fire({ type: 'click', who: 'A', i });
  assert.equal(svc.nextEventSize(false), -1, 'only paused events queued -> not deliverable');
  btnB.fire({ type: 'click', who: 'B' });
  assert.equal(svc.nextEventSize(false), W.EVENT_RECORD_SIZE, 'active listener B is deliverable immediately');
  const evBuf = new Uint8Array(W.EVENT_RECORD_SIZE);
  const dv = new DataView(evBuf.buffer);
  assert.equal(svc.nextEvent(evBuf, false), W.EVENT_RECORD_SIZE);
  assert.equal(dv.getUint32(0, true), 62, 'B event popped while A stayed paused');
  svc.release(dv.getUint32(4, true), ep);
  assert.equal(svc.nextEventSize(false), -1, 'remaining events are still paused A');
  // Unpause A -> remaining 3 A events drain in FIFO order
  svc.setListenerPaused(61, false);
  let aDrained = 0;
  while (svc.nextEvent(evBuf, false) === W.EVENT_RECORD_SIZE) {
    assert.equal(dv.getUint32(0, true), 61);
    svc.release(dv.getUint32(4, true), ep);
    aDrained++;
  }
  assert.equal(aDrained, 3);
  svc.release(aH, ep); svc.release(bH, ep);
  decodeReply(call(svc, req(W.OP_REMOVE_LISTENER, ep, 0, u32le(61))));
  decodeReply(call(svc, req(W.OP_REMOVE_LISTENER, ep, 0, u32le(62))));

  // 6. GC pressure: time-limited, exponential backoff when ineffective, ignores queued events (Item 6)
  const gcSvc = W.create({ global: g, maxHandles: 100, maxEvents: 100, now: () => fakeNow, signal: idx => { signals.push(idx); return true; } });
  const gcEp = gcSvc.open(9);
  const qBtn = new Node('button'); body.appendChild(qBtn); g.qBtn = qBtn;
  const qH = decodeReply(call(gcSvc, req(W.OP_GET, gcEp, 0, strTlv('qBtn')))).value.$handle;
  decodeReply(call(gcSvc, req(W.OP_ADD_LISTENER, gcEp, qH, u32le(70), new Uint8Array([0]), strTlv('click'))));
  for (let i = 0; i < 95; i++) qBtn.fire({ type: 'click', i });
  assert.equal(gcSvc.nextEventSize(true), -1, '95 queued event handles must NOT trigger Spur GC');
  gcSvc.open(9); // reset for image-held handles test
  const held = [];
  for (let i = 0; i < 92; i++) held.push(decodeReply(call(gcSvc, req(W.OP_CALL_METHOD, gcSvc.epoch, 0, strTlv('makeObj'), u32le(0)))).value.$handle);
  const gcBuf = new Uint8Array(W.EVENT_RECORD_SIZE);
  assert.equal(gcSvc.nextEvent(gcBuf, true), W.CONTROL_RECORD_SIZE);
  assert.equal(gcBuf[12], W.EVENT_FLAG_FULL_GC, 'first crossing of 90% emits FULL_GC');
  // Immediate second alloc at same timestamp must be throttled
  const extra1 = decodeReply(call(gcSvc, req(W.OP_CALL_METHOD, gcSvc.epoch, 0, strTlv('makeObj'), u32le(0)))).value.$handle;
  gcSvc.release(extra1, gcSvc.epoch);
  assert.equal(gcSvc.nextEventSize(true), -1, 'throttled within 1000 ms cooldown');
  // Advance 1000 ms with handles still at 92 -> emits FULL_GC and doubles backoff to 2000 ms
  fakeNow += 1000;
  const extra2 = decodeReply(call(gcSvc, req(W.OP_CALL_METHOD, gcSvc.epoch, 0, strTlv('makeObj'), u32le(0)))).value.$handle;
  gcSvc.release(extra2, gcSvc.epoch);
  assert.equal(gcSvc.nextEvent(gcBuf, true), W.CONTROL_RECORD_SIZE);
  assert.equal(gcBuf[12], W.EVENT_FLAG_FULL_GC);
  // Advance 1500 ms (< 2000 ms backed-off interval) -> still throttled!
  fakeNow += 1500;
  const extra3 = decodeReply(call(gcSvc, req(W.OP_CALL_METHOD, gcSvc.epoch, 0, strTlv('makeObj'), u32le(0)))).value.$handle;
  gcSvc.release(extra3, gcSvc.epoch);
  assert.equal(gcSvc.nextEventSize(true), -1, 'exponential backoff blocks FULL_GC at 1500 ms');
  // Advance another 600 ms (total 2100 ms >= 2000 ms) -> allowed again
  fakeNow += 600;
  const extra4 = decodeReply(call(gcSvc, req(W.OP_CALL_METHOD, gcSvc.epoch, 0, strTlv('makeObj'), u32le(0)))).value.$handle;
  gcSvc.release(extra4, gcSvc.epoch);
  assert.equal(gcSvc.nextEvent(gcBuf, true), W.CONTROL_RECORD_SIZE);
  // Release all held handles -> backoff must reset to gcMinFullIntervalMs (1000 ms), not stay stuck at 4000 ms
  while (held.length) gcSvc.release(held.pop(), gcSvc.epoch);
  fakeNow += 1200;
  for (let i = 0; i < 92; i++) held.push(decodeReply(call(gcSvc, req(W.OP_CALL_METHOD, gcSvc.epoch, 0, strTlv('makeObj'), u32le(0)))).value.$handle);
  assert.equal(gcSvc.nextEvent(gcBuf, true), W.CONTROL_RECORD_SIZE, 'GC backoff resets once handles drop below threshold');
  assert.equal(gcBuf[12], W.EVENT_FLAG_FULL_GC);
  // Clock starting at t=0 must still enforce cooldown on subsequent allocations
  let zeroClock = 0;
  const gcZero = W.create({ global: g, maxHandles: 100, now: () => zeroClock, signal: () => true });
  const zEp = gcZero.open(10);
  let zFull = 0;
  for (let i = 0; i < 95; i++) {
    decodeReply(call(gcZero, req(W.OP_CALL_METHOD, zEp, 0, strTlv('makeObj'), u32le(0))));
    if (gcZero.nextEventSize(true) > 0) {
      gcZero.nextEvent(gcBuf, true);
      if (gcBuf[12] === W.EVENT_FLAG_FULL_GC) zFull++;
    }
  }
  assert.equal(zFull, 1, 'clock=0 must throttle after the first FULL_GC');
  gcZero.shutdown();
  gcSvc.shutdown();

  // 7. Cumulative encoder work budget bounds repeated rollback work (Item 7)
  const big = 'x'.repeat(3 * 1024 * 1024);
  const encGlobal = { nested: Array.from({ length: 5 }, () => Array.from({ length: 1100 }, () => [big, big])) };
  const encSvc = W.create({ global: encGlobal });
  const encEp = encSvc.open(10);
  const t0 = Date.now();
  const encReply = decodeReply(call(encSvc, req(W.OP_GET, encEp, 0, strTlv('nested'))));
  const encElapsed = Date.now() - t0;
  assert.equal(encReply.ok, true);
  assert.ok(encReply.value.$handle > 0, 'over-budget rollback array returned as single handle');
  assert.ok(encElapsed < 500, 'cumulative work budget bounded encode time to ' + encElapsed + ' ms');
  encSvc.shutdown();

  // 8. OP_REMOVE_TARGET_LISTENERS (subtree)
  const box = new Node('div');
  const child = new Node('button');
  box.appendChild(child);
  body.appendChild(box);
  g.box = box; g.child = child;
  const boxH = decodeReply(call(svc, req(W.OP_GET, ep, 0, strTlv('box')))).value.$handle;
  const childH = decodeReply(call(svc, req(W.OP_GET, ep, 0, strTlv('child')))).value.$handle;
  decodeReply(call(svc, req(W.OP_ADD_LISTENER, ep, childH, u32le(77), new Uint8Array([0]), strTlv('click'))));
  const remIds = decodeReply(call(svc, req(W.OP_REMOVE_TARGET_LISTENERS, ep, boxH, new Uint8Array([1])))).value;
  assert.deepEqual(remIds, [77]);
  assert.equal(child._l.length, 0);

  svc.shutdown();
});

await check('Round 3: overflow stash on full table, spoofed BridgeError, imageReleased-delta GC backoff, snapshotted currentTarget/eventPhase, pending reply eviction & buildId', () => {
  // 1. Overflow stash on full table: object-returning call executes ONCE and stashes via WebJSHandleOverflow,
  // and a JS-thrown object with { isBridgeError: true, name: 'WebJSHandleOverflow' } must encode STATUS_JS_ERROR (1), not STATUS_BRIDGE_ERROR (2)
  let sideEffects = 0;
  const g1 = {
    addRow: () => ({ id: ++sideEffects }),
    spoofBridgeErr: () => { throw { isBridgeError: true, name: 'WebJSHandleOverflow', message: '1:spoofed' }; },
  };
  const s1 = W.create({ global: g1, maxHandles: 5, signal: () => true });
  const ep1 = s1.open(1);
  const spoofRaw = call(s1, req(W.OP_CALL_METHOD, ep1, 0, strTlv('spoofBridgeErr'), u32le(0)));
  assert.equal(spoofRaw[0], W.STATUS_JS_ERROR, 'spoofed isBridgeError must encode STATUS_JS_ERROR (1), not STATUS_BRIDGE_ERROR (2)');
  for (let i = 0; i < 5; i++) {
    const r = decodeReply(call(s1, req(W.OP_CALL_METHOD, ep1, 0, strTlv('addRow'), u32le(0))));
    assert.equal(r.ok, true);
  }
  assert.equal(sideEffects, 5);
  const fullReply = decodeReply(call(s1, req(W.OP_CALL_METHOD, ep1, 0, strTlv('addRow'), u32le(0))));
  assert.equal(fullReply.ok, false);
  assert.equal(fullReply.name, 'WebJSHandleOverflow');
  assert.equal(sideEffects, 6, 'side effect ran once and stashed result for GC finish');
  const fullTok = Number(fullReply.message.split(':')[0]);
  const fullFinal = decodeReply(call(s1, req(W.OP_FINISH_OVERFLOW, ep1, 0, u32le(fullTok), new Uint8Array([1]))));
  assert.equal(fullFinal.ok, false);
  assert.equal(fullFinal.name, 'WebJSHandleError');
  assert.equal(sideEffects, 6, 'OP_FINISH_OVERFLOW did NOT re-execute addRow');
  assert.equal(s1.pendingOverflowCount, 0, 'final overflow attempt deleted stash entry');
  // Non-handle-minting ops (OP_STATS, OP_TYPEOF) still work when full
  const statsFull = decodeReply(call(s1, req(W.OP_STATS, ep1, 0)));
  assert.equal(statsFull.ok, true);
  assert.equal(statsFull.value[0], 5);
  s1.shutdown();

  // 2. imageReleased-delta GC backoff: LIVE=80% releasing garbage keeps 1000 ms cadence (no false 16 s backoff)
  let tNow = 0;
  const s2 = W.create({ global: { mk: () => ({}) }, maxHandles: 100, now: () => tNow, signal: () => true });
  const ep2 = s2.open(2);
  const live = [];
  for (let i = 0; i < 80; i++) live.push(decodeReply(call(s2, req(W.OP_CALL_METHOD, ep2, 0, strTlv('mk'), u32le(0)))).value.$handle);
  let garbage = [];
  const fullTimes = [];
  const cBuf = new Uint8Array(W.CONTROL_RECORD_SIZE);
  for (tNow = 0; tNow < 10000; tNow += 10) {
    const r = decodeReply(call(s2, req(W.OP_CALL_METHOD, ep2, 0, strTlv('mk'), u32le(0))));
    if (r.ok && r.value.$handle) garbage.push(r.value.$handle);
    while (s2.nextEventSize(true) > 0) {
      assert.equal(s2.nextEvent(cBuf, true), W.CONTROL_RECORD_SIZE);
      if (cBuf[12] === W.EVENT_FLAG_FULL_GC) {
        fullTimes.push(tNow);
        for (const h of garbage) s2.release(h, ep2);
        garbage = [];
      }
    }
  }
  assert.ok(fullTimes.length >= 9, 'LIVE=80% effective GCs did not falsely back off: ' + JSON.stringify(fullTimes));
  for (let i = 1; i < fullTimes.length; i++) {
    assert.equal(fullTimes[i] - fullTimes[i - 1], 1000, 'steady 1000 ms gap when GC frees handles');
  }
  s2.shutdown();

  // 3. Snapshotted currentTarget & eventPhase in 17-byte event record AND via OP_GET after reset
  const row = { id: 'row-1', _l: [], addEventListener(t, fn) { this._l.push({ t, fn }); }, removeEventListener() {} };
  const s3 = W.create({ global: { row }, signal: () => true });
  const ep3 = s3.open(3);
  const rowH = decodeReply(call(s3, req(W.OP_GET, ep3, 0, strTlv('row')))).value.$handle;
  decodeReply(call(s3, req(W.OP_ADD_LISTENER, ep3, rowH, u32le(9), new Uint8Array([0]), strTlv('click'))));
  const evObj = { type: 'click', currentTarget: row, eventPhase: 3 };
  row._l[0].fn(evObj);
  // Simulate browser resetting currentTarget & eventPhase right after synchronous dispatch
  evObj.currentTarget = null;
  evObj.eventPhase = 0;
  assert.equal(s3.nextEventSize(false), W.EVENT_RECORD_SIZE);
  const eBuf = new Uint8Array(W.EVENT_RECORD_SIZE);
  assert.equal(s3.nextEvent(eBuf, false), W.EVENT_RECORD_SIZE);
  const edv = new DataView(eBuf.buffer);
  const evH = edv.getUint32(4, true);
  const targetH = edv.getUint32(13, true);
  assert.ok(targetH > 0, 'targetHandle present in 17-byte event record');
  assert.equal(decodeReply(call(s3, req(W.OP_SAME, ep3, targetH, u32le(rowH)))).value, true, 'targetHandle === row');
  const ctReply = decodeReply(call(s3, req(W.OP_GET, ep3, evH, strTlv('currentTarget'))));
  assert.equal(decodeReply(call(s3, req(W.OP_SAME, ep3, ctReply.value.$handle, u32le(rowH)))).value, true, 'OP_GET currentTarget returns snapshotted row');
  assert.equal(decodeReply(call(s3, req(W.OP_GET, ep3, evH, strTlv('eventPhase')))).value, 3, 'OP_GET eventPhase returns snapshotted 3');
  s3.shutdown();

  // 4. Pending reply cap FIFO eviction frees handles and fails late copyReplyToken with -3
  const s4 = W.create({ global: { mk: () => ({}) }, maxPendingReplies: 4, signal: () => true });
  const ep4 = s4.open(4);
  const tokens = [];
  for (let i = 0; i < 6; i++) {
    const meta = s4.invokeToken(req(W.OP_CALL_METHOD, ep4, 0, strTlv('mk'), u32le(0)));
    assert.equal(typeof meta, 'object');
    tokens.push(meta.token);
  }
  assert.equal(s4.pendingReplyCount, 4, 'pending replies capped at maxPendingReplies');
  assert.equal(s4.handleCount, 4, 'evicted pending replies released their handles');
  assert.equal(s4.copyReplyToken(new Uint8Array(64), tokens[0], true), -3, 'evicted token copy returns -3 (not found)');
  assert.equal(s4.claimReplyToken(tokens[1]), false, 'evicted token claim returns false');
  // Newest token still copies and claims cleanly
  const lastBuf = new Uint8Array(64);
  assert.ok(s4.copyReplyToken(lastBuf, tokens[5], true) > 0, 'newest token still valid');
  assert.equal(s4.claimReplyToken(tokens[5]), true);
  s4.shutdown();

  // 5. buildId exposed for multi-build coexistence
  assert.equal(typeof W.buildId, 'string');
});

await check('Round 4 & 6: primitive calls & reads succeed on full table, overflow stash finishes without re-exec & deletes on non-handle error, OP_DNU0 unary dispatch, and LISTENER_FLAG_NO_TARGET', () => {
  // 1. Full handle table: primitive reads/keys/setters/calls all succeed; object replies stash via WebJSHandleOverflow.
  let effects = 0;
  const g1 = {
    tagName: 'DIV',
    title: 'old',
    value: 'val0',
    nested: { a: 1 },
    getAttr: k => 'attr-' + k,
    ping: () => { effects++; return 'pong'; },
    addRow: () => ({ id: ++effects }),
    addRows: n => { effects++; return Array.from({ length: n }, (_, i) => ({ i })); },
  };
  const s1 = W.create({ global: g1, maxHandles: 5, signal: () => true });
  const ep1 = s1.open(1);
  const held = [];
  for (let i = 0; i < 5; i++) {
    const r = decodeReply(call(s1, req(W.OP_CALL_METHOD, ep1, 0, strTlv('addRow'), u32le(0))));
    assert.equal(r.ok, true);
    held.push(r.value.$handle);
  }
  assert.equal(s1.handleCount, 5);
  assert.equal(effects, 5);

  // Primitive OP_GET, OP_KEYS, OP_DNU1 setter, OP_VALUE getter/setter, AND primitive-returning calls all succeed when full
  assert.deepEqual(decodeReply(call(s1, req(W.OP_GET, ep1, 0, strTlv('tagName')))), { ok: true, value: 'DIV' });
  const keysRes = decodeReply(call(s1, req(W.OP_KEYS, ep1, 0)));
  assert.equal(keysRes.ok, true);
  assert.ok(Array.isArray(keysRes.value) && keysRes.value.includes('tagName'));
  assert.deepEqual(decodeReply(call(s1, req(W.OP_DNU1, ep1, 0, strTlv('title'), strTlv('new')))), { ok: true, value: 'new' });
  assert.equal(g1.title, 'new');
  assert.deepEqual(decodeReply(call(s1, req(W.OP_VALUE, ep1, 0, new Uint8Array([0])))), { ok: true, value: 'val0' });
  assert.deepEqual(decodeReply(call(s1, req(W.OP_VALUE, ep1, 0, new Uint8Array([1]), strTlv('val1')))), { ok: true, value: 'val1' });
  assert.equal(g1.value, 'val1');
  // Item B: primitive-returning calls succeed on a full handle table!
  assert.deepEqual(decodeReply(call(s1, req(W.OP_CALL_METHOD, ep1, 0, strTlv('getAttr'), u32le(1), strTlv('id')))), { ok: true, value: 'attr-id' });
  assert.deepEqual(decodeReply(call(s1, req(W.OP_DNU0, ep1, 0, strTlv('ping')))), { ok: true, value: 'pong' });
  assert.equal(effects, 6, 'primitive-returning unary call executed on full table');
  // Calling non-existent method throws TypeError (not WebJSHandleError)
  const missingRes = decodeReply(call(s1, req(W.OP_CALL_METHOD, ep1, 0, strTlv('hasChildNodes'), u32le(0))));
  assert.equal(missingRes.ok, false);
  assert.equal(missingRes.status, W.STATUS_JS_ERROR);
  assert.equal(missingRes.name, 'TypeError');
  // Object-returning OP_GET stashes via WebJSHandleOverflow
  const objGet = decodeReply(call(s1, req(W.OP_GET, ep1, 0, strTlv('nested'))));
  assert.equal(objGet.ok, false);
  assert.equal(objGet.status, W.STATUS_BRIDGE_ERROR);
  assert.equal(objGet.name, 'WebJSHandleOverflow');
  const getTok = Number(objGet.message.split(':')[0]);
  decodeReply(call(s1, req(W.OP_DROP_OVERFLOW, ep1, 0, u32le(getTok))));
  assert.equal(s1.pendingOverflowCount, 0);
  // Object-returning call executes once, stashes via WebJSHandleOverflow, and finishes with WebJSHandleError on final attempt
  const callFull = decodeReply(call(s1, req(W.OP_CALL_METHOD, ep1, 0, strTlv('addRow'), u32le(0))));
  assert.equal(callFull.ok, false);
  assert.equal(callFull.name, 'WebJSHandleOverflow');
  assert.equal(effects, 7, 'object-returning call ran once and stashed result');
  const callTok = Number(callFull.message.split(':')[0]);
  const callFail = decodeReply(call(s1, req(W.OP_FINISH_OVERFLOW, ep1, 0, u32le(callTok), new Uint8Array([1]))));
  assert.equal(callFail.ok, false);
  assert.equal(callFail.name, 'WebJSHandleError');
  assert.equal(effects, 7, 'final finish did not re-execute addRow');
  assert.equal(s1.pendingOverflowCount, 0);

  // Item B stash leak fix: if OP_FINISH_OVERFLOW throws a non-handle error during encoding, stash entry MUST be deleted
  let throwOnSecondRead = false;
  const flakyArr = ['ok'];
  Object.defineProperty(flakyArr, 1, {
    enumerable: true,
    get() {
      if (throwOnSecondRead) throw new RangeError('getter blew up on retry');
      return {};
    },
  });
  g1.getFlaky = () => flakyArr;
  const flakyOv = decodeReply(call(s1, req(W.OP_CALL_METHOD, ep1, 0, strTlv('getFlaky'), u32le(0))));
  assert.equal(flakyOv.name, 'WebJSHandleOverflow');
  assert.equal(s1.pendingOverflowCount, 1);
  const flakyTok = Number(flakyOv.message.split(':')[0]);
  throwOnSecondRead = true;
  const flakyErr = decodeReply(call(s1, req(W.OP_FINISH_OVERFLOW, ep1, 0, u32le(flakyTok), new Uint8Array([0]))));
  assert.equal(flakyErr.ok, false);
  assert.equal(flakyErr.status, W.STATUS_JS_ERROR);
  assert.equal(flakyErr.name, 'RangeError');
  assert.equal(s1.pendingOverflowCount, 0, 'non-handle error during OP_FINISH_OVERFLOW must delete stash entry (no leak)');

  // 2. Item 6b: Array reply near full table stashes overflow (no silent JSObject), finishes after release without re-running JS, or fails cleanly on final attempt
  s1.release(held.pop(), ep1);
  s1.release(held.pop(), ep1); // now 3/5 handles used, 2 slots free
  assert.equal(s1.handleCount, 3);
  const effectsBeforeMulti = effects;
  const arrOv = decodeReply(call(s1, req(W.OP_CALL_METHOD, ep1, 0, strTlv('addRows'), u32le(1), new Uint8Array([W.TAG_INT32]), i32le(4))));
  assert.equal(arrOv.ok, false, '4-object array with only 2 free slots must not silently return a single JSObject');
  assert.equal(arrOv.status, W.STATUS_BRIDGE_ERROR);
  assert.equal(arrOv.name, 'WebJSHandleOverflow');
  assert.equal(s1.handleCount, 3, 'partial array handles rolled back cleanly');
  const ovTok = Number(arrOv.message.split(':')[0]);
  assert.ok(ovTok > 0);
  // Retrying without freeing handles (final=1) drops stash and returns WebJSHandleError
  const arrFail = decodeReply(call(s1, req(W.OP_FINISH_OVERFLOW, ep1, 0, u32le(ovTok), new Uint8Array([1]))));
  assert.equal(arrFail.ok, false);
  assert.equal(arrFail.name, 'WebJSHandleError');
  assert.equal(effects, effectsBeforeMulti + 1, 'addRows executed once');
  // Now overflow again, free 2 handles, and finish overflow WITHOUT re-executing addRows
  const arrOv2 = decodeReply(call(s1, req(W.OP_CALL_METHOD, ep1, 0, strTlv('addRows'), u32le(1), new Uint8Array([W.TAG_INT32]), i32le(4))));
  assert.equal(arrOv2.name, 'WebJSHandleOverflow');
  const ovTok2 = Number(arrOv2.message.split(':')[0]);
  s1.release(held.pop(), ep1);
  s1.release(held.pop(), ep1); // now 1/5 handles used, 4 slots free
  const arrOk = decodeReply(call(s1, req(W.OP_FINISH_OVERFLOW, ep1, 0, u32le(ovTok2), new Uint8Array([1]))));
  assert.equal(arrOk.ok, true);
  assert.ok(Array.isArray(arrOk.value) && arrOk.value.length === 4, 'OP_FINISH_OVERFLOW returned all 4 elements as Array');
  assert.equal(effects, effectsBeforeMulti + 2, 'OP_FINISH_OVERFLOW did NOT re-execute addRows');
  s1.shutdown();

  // 3. Item 4b: LISTENER_FLAG_NO_TARGET (16) skips minting targetHandle while keeping lazy currentTarget snapshot
  const row = { id: 'lazy-row', _l: [], addEventListener(t, fn) { this._l.push({ t, fn }); }, removeEventListener() {} };
  const s2 = W.create({ global: { row }, signal: () => true });
  const ep2 = s2.open(2);
  const rowH = decodeReply(call(s2, req(W.OP_GET, ep2, 0, strTlv('row')))).value.$handle;
  assert.equal(s2.handleCount, 1);
  decodeReply(call(s2, req(W.OP_ADD_LISTENER, ep2, rowH, u32le(11), new Uint8Array([W.LISTENER_FLAG_NO_TARGET]), strTlv('click'))));
  const evObj = { type: 'click', currentTarget: row, eventPhase: 3 };
  row._l[0].fn(evObj);
  evObj.currentTarget = null;
  evObj.eventPhase = 0;
  assert.equal(s2.handleCount, 2, 'only 1 handle minted for event (targetHandle skipped)');
  const eBuf = new Uint8Array(W.EVENT_RECORD_SIZE);
  assert.equal(s2.nextEvent(eBuf, false), W.EVENT_RECORD_SIZE);
  const edv = new DataView(eBuf.buffer);
  const evH = edv.getUint32(4, true);
  const targetH = edv.getUint32(13, true);
  assert.equal(targetH, 0, 'targetHandle is 0 when LISTENER_FLAG_NO_TARGET is set');
  // Lazy OP_GET and OP_DNU0 currentTarget still return snapshotted row
  const ctReply = decodeReply(call(s2, req(W.OP_GET, ep2, evH, strTlv('currentTarget'))));
  assert.equal(decodeReply(call(s2, req(W.OP_SAME, ep2, ctReply.value.$handle, u32le(rowH)))).value, true, 'lazy OP_GET currentTarget returns snapshotted row');
  assert.equal(decodeReply(call(s2, req(W.OP_GET, ep2, evH, strTlv('eventPhase')))).value, 3, 'lazy OP_GET eventPhase returns snapshotted 3');
  const ctDnu0 = decodeReply(call(s2, req(W.OP_DNU0, ep2, evH, strTlv('currentTarget'))));
  assert.equal(decodeReply(call(s2, req(W.OP_SAME, ep2, ctDnu0.value.$handle, u32le(rowH)))).value, true, 'OP_DNU0 currentTarget returns snapshotted row');
  assert.equal(decodeReply(call(s2, req(W.OP_DNU0, ep2, evH, strTlv('eventPhase')))).value, 3, 'OP_DNU0 eventPhase returns snapshotted 3');
  s2.shutdown();

  // 4. Item A2: OP_DNU0 invokes 0-arg functions (including getters returning functions), gets non-functions, throws on class constructors & errors, OP_VALUE invokes function-valued .value
  let getterRuns = 0;
  class Widget {}
  const g3 = {
    label: 'hello',
    count: 41,
    inc() { return ++this.count; },
    get lazyFn() { getterRuns++; return function () { return this.label + ':' + getterRuns; }; },
    Widget,
    boom() { throw new RangeError('unary boom'); },
    fnHolder: { value() { return 'from-value-fn'; } },
  };
  const s3 = W.create({ global: g3, signal: () => true });
  const ep3 = s3.open(3);
  assert.deepEqual(decodeReply(call(s3, req(W.OP_DNU0, ep3, 0, strTlv('label')))), { ok: true, value: 'hello' });
  assert.deepEqual(decodeReply(call(s3, req(W.OP_DNU0, ep3, 0, strTlv('inc')))), { ok: true, value: 42 });
  assert.deepEqual(decodeReply(call(s3, req(W.OP_DNU0, ep3, 0, strTlv('lazyFn')))), { ok: true, value: 'hello:1' });
  assert.equal(getterRuns, 1, 'getter evaluated once by OP_DNU0');
  const clsErr = decodeReply(call(s3, req(W.OP_DNU0, ep3, 0, strTlv('Widget'))));
  assert.equal(clsErr.ok, false);
  assert.equal(clsErr.status, W.STATUS_JS_ERROR);
  assert.equal(clsErr.name, 'TypeError');
  const boomErr = decodeReply(call(s3, req(W.OP_DNU0, ep3, 0, strTlv('boom'))));
  assert.equal(boomErr.ok, false);
  assert.equal(boomErr.name, 'RangeError');
  assert.match(boomErr.message, /unary boom/);
  // Explicit OP_GET fetches constructor & function handles without calling them
  const clsH = decodeReply(call(s3, req(W.OP_GET, ep3, 0, strTlv('Widget')))).value.$handle;
  assert.ok(clsH > 0);
  const instH = decodeReply(call(s3, req(W.OP_NEW, ep3, clsH, u32le(0)))).value.$handle;
  assert.equal(decodeReply(call(s3, req(W.OP_INSTANCEOF, ep3, instH, u32le(clsH)))).value, true);
  // OP_VALUE with !hasArg calls function-valued .value property
  const fh = decodeReply(call(s3, req(W.OP_GET, ep3, 0, strTlv('fnHolder')))).value.$handle;
  assert.deepEqual(decodeReply(call(s3, req(W.OP_VALUE, ep3, fh, new Uint8Array([0])))), { ok: true, value: 'from-value-fn' });
  s3.shutdown();
});

await (async () => {
  try {
    const svc = W.create({ global: {} });
    const p = svc.whenOpen(5000);
    const ep = svc.open(4);
    assert.equal(await p, ep);
    assert.equal(await svc.whenOpen(5000), ep);

    const svc2 = W.create({ global: {} });
    const p2 = svc2.whenOpen(5000);
    svc2.shutdown();
    await assert.rejects(() => p2, { name: 'VMExitedError' });
    await assert.rejects(() => svc2.whenOpen(5000), { name: 'VMExitedError' });
    passed++;
    console.log('ok - whenOpen resolves on open() and rejects with VMExitedError on shutdown()');
  } catch (e) {
    failed++;
    console.error('not ok - whenOpen resolves on open() and rejects with VMExitedError on shutdown()');
    console.error('  ' + ((e && e.stack) || e));
  }
})();

console.log(`# ${passed} passed, ${failed} failed`);
process.exit(failed ? 1 : 0);
