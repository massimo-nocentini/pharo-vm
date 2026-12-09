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

check('deferred claimReply frees unclaimed handles on next invoke, custom global refuses OP_EVAL, OP_VALUE, detached listener cleanup, GC pressure & droppedEvents', () => {
  const signals = [];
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
  const svc = W.create({ global: g, maxHandles: 12, maxEvents: 2, signal: idx => { signals.push(idx); return true; } });
  const ep = svc.open(7);

  // 1. Deferred claimReply: copyReply(buf, true) without claimReply() frees handles on next invoke()
  const n1 = svc.invoke(req(W.OP_CALL_METHOD, ep, 0, strTlv('makeObj'), u32le(0)));
  assert.equal(svc.handleCount, 1);
  assert.equal(svc.copyReply(new Uint8Array(n1), true), n1);
  assert.equal(svc.handleCount, 1, 'handle still pending until claim or next invoke');
  // Next invoke drops unclaimed reply handle before running
  decodeReply(call(svc, req(W.OP_GET, ep, 0, strTlv('inp'))));
  assert.equal(svc.handleCount, 1, 'unclaimed handle from prior reply was freed');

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

  // 4. Detached node listener cleanup emits EVENT_FLAG_GONE record on release
  const btnH = decodeReply(call(svc, req(W.OP_CALL_METHOD, ep, 0, strTlv('makeBtn'), u32le(0)))).value.$handle;
  decodeReply(call(svc, req(W.OP_ADD_LISTENER, ep, btnH, u32le(55), new Uint8Array([0]), strTlv('click'))));
  assert.equal(svc.listenerCount, 1);
  assert.equal(svc.release(btnH, ep), 1);
  assert.equal(svc.listenerCount, 0, 'detached button listener unregistered on release');
  const goneBuf = new Uint8Array(W.EVENT_RECORD_SIZE);
  assert.equal(svc.nextEventSize(true), W.EVENT_RECORD_SIZE);
  assert.equal(svc.nextEvent(goneBuf, true), W.EVENT_RECORD_SIZE);
  const dv = new DataView(goneBuf.buffer);
  assert.equal(dv.getUint32(0, true), 55);
  assert.equal(dv.getUint32(4, true), 0);
  assert.equal(goneBuf[12], W.EVENT_FLAG_GONE);

  // 4b. Releasing a detached ancestor container cleans up descendant listeners whose own handles are already released
  const parentBox = new Node('div');
  const childBtn = new Node('button');
  parentBox.appendChild(childBtn);
  body.appendChild(parentBox);
  g.parentBox = parentBox;
  g.childBtn = childBtn;
  const pBoxH = decodeReply(call(svc, req(W.OP_GET, ep, 0, strTlv('parentBox')))).value.$handle;
  const cBtnH = decodeReply(call(svc, req(W.OP_GET, ep, 0, strTlv('childBtn')))).value.$handle;
  decodeReply(call(svc, req(W.OP_ADD_LISTENER, ep, cBtnH, u32le(58), new Uint8Array([0]), strTlv('click'))));
  assert.equal(svc.release(cBtnH, ep), 1);
  assert.equal(svc.listenerCount, 1, 'connected child listener stays alive after child handle release');
  parentBox.remove();
  assert.equal(svc.release(pBoxH, ep), 1);
  assert.equal(svc.listenerCount, 0, 'detached ancestor release cleaned up descendant listener');
  assert.equal(svc.nextEvent(goneBuf, true), W.EVENT_RECORD_SIZE);
  assert.equal(dv.getUint32(0, true), 58);
  assert.equal(goneBuf[12], W.EVENT_FLAG_GONE);

  // 5. Dropped events counted in OP_STATS and GC pressure emitted near 75% of maxHandles
  const liveBtn = new Node('button');
  body.appendChild(liveBtn);
  g.liveBtn = liveBtn;
  const lbH = decodeReply(call(svc, req(W.OP_GET, ep, 0, strTlv('liveBtn')))).value.$handle;
  decodeReply(call(svc, req(W.OP_ADD_LISTENER, ep, lbH, u32le(56), new Uint8Array([0]), strTlv('click'))));
  for (let i = 0; i < 5; i++) liveBtn.fire({ type: 'click', i });
  assert.equal(svc.droppedEventCount, 3, '5 events with maxEvents=2 dropped 3');
  const stats = decodeReply(call(svc, req(W.OP_STATS, ep, 0))).value;
  assert.equal(stats[6], 3, 'OP_STATS element 7 reports droppedEvents');

  // Push handles over 75% of maxHandles (9 of 12) -> controlOnly nextEvent yields FLAG_GC
  const hs = [];
  for (let i = 0; i < 6; i++) hs.push(decodeReply(call(svc, req(W.OP_CALL_METHOD, ep, 0, strTlv('makeObj'), u32le(0)))).value.$handle);
  const gcBuf = new Uint8Array(W.EVENT_RECORD_SIZE);
  assert.equal(svc.nextEventSize(true), W.EVENT_RECORD_SIZE);
  assert.equal(svc.nextEvent(gcBuf, true), W.EVENT_RECORD_SIZE);
  assert.ok((gcBuf[12] & (W.EVENT_FLAG_GC | W.EVENT_FLAG_FULL_GC)) !== 0, 'GC pressure flag emitted: ' + gcBuf[12]);

  // OP_REMOVE_TARGET_LISTENERS (subtree)
  for (const h of hs) svc.release(h, ep);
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
