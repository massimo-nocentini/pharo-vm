// js-bridge-harness.js - end-to-end node tests of WebJSPlugin + host/web-js.js + st/web-js.st
//
// usage: node tests/wasm/js-bridge-harness.js [WEB_DIR] [EXTRA_IMAGE_DIR ...]
//
// Drives the real pharo-web module through PharoEmbed with a mock window/document
// global to test value marshaling, handles, calls, new, DNU, exceptions, GC
// finalization (no leaks), DOM events (including synchronous dispatch, options,
// error isolation, and shutdown cleanup), and disabled-bridge refusal on Pharo 12
// and any extra image directories (e.g. Pharo 15).

'use strict';

const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const zlib = require('node:zlib');

const srcdir = path.resolve(__dirname, '../..');
const webDir = path.resolve(process.argv[2] || path.join(srcdir, 'build-wasm/web'));
const extraDirs = process.argv.slice(3).filter(Boolean);

const PharoVMDriver = require(path.join(srcdir, 'packaging/emscripten/web/vm-driver.js'));
const PharoChannel = require(path.join(srcdir, 'packaging/emscripten/web/channel-client.js'));
const PharoCatalog = require(path.join(srcdir, 'packaging/emscripten/web/catalog.js'));
const PharoEmbed = require(path.join(srcdir, 'packaging/emscripten/web/pharo-embed.js'));
const createPharoVM = require(path.join(webDir, 'pharo-web.js'));

function makeMockDOM() {
  class MockNode {
    constructor(tag) {
      this.tagName = tag.toUpperCase();
      this.textContent = '';
      this.id = '';
      this.className = '';
      this.attrs = {};
      this.style = {};
      this.children = [];
      this.parentNode = null;
      this._listeners = [];
    }
    setAttribute(k, v) { this.attrs[k] = String(v); if (k === 'id') this.id = String(v); }
    getAttribute(k) { return Object.prototype.hasOwnProperty.call(this.attrs, k) ? this.attrs[k] : null; }
    appendChild(child) {
      if (child.parentNode) child.parentNode.removeChild(child);
      child.parentNode = this;
      this.children.push(child);
      return child;
    }
    removeChild(child) {
      const i = this.children.indexOf(child);
      if (i >= 0) { this.children.splice(i, 1); child.parentNode = null; }
      return child;
    }
    remove() { if (this.parentNode) this.parentNode.removeChild(this); }
    addEventListener(type, fn, opts) {
      const capture = typeof opts === 'boolean' ? opts : !!(opts && opts.capture);
      const once = !!(opts && typeof opts === 'object' && opts.once);
      this._listeners.push({ type, fn, capture, once });
    }
    removeEventListener(type, fn, opts) {
      const capture = typeof opts === 'boolean' ? opts : !!(opts && opts.capture);
      this._listeners = this._listeners.filter(l => !(l.type === type && l.fn === fn && l.capture === capture));
    }
    dispatchEvent(ev) {
      ev.target = this;
      const list = this._listeners.filter(l => l.type === ev.type).slice();
      for (const l of list) {
        if (l.once) this.removeEventListener(l.type, l.fn, l.capture);
        l.fn(ev);
      }
      return !ev.defaultPrevented;
    }
    click() {
      const ev = {
        type: 'click',
        detail: 1,
        defaultPrevented: false,
        propagationStopped: false,
        preventDefault() { this.defaultPrevented = true; },
        stopPropagation() { this.propagationStopped = true; },
      };
      this.dispatchEvent(ev);
      return ev;
    }
  }

  const body = new MockNode('body');
  const doc = {
    title: 'Mock Page',
    body,
    createElement(tag) { return new MockNode(tag); },
    getElementById(id) {
      const walk = n => {
        if (n.id === id) return n;
        for (const c of n.children) { const r = walk(c); if (r) return r; }
        return null;
      };
      return walk(body);
    },
  };
  class Counter {
    constructor(start) { this.n = start; }
    add(k) { this.n += k; return this.n; }
  }
  const win = {
    document: doc,
    Counter,
    Uint8Array,
    Array,
    Object,
    innerWidth: 1024,
    sum(a, b) { return a + b; },
    makeArray() { return [1, 'two', true, false, null, 3.25, 1700000000000, { nested: 99 }]; },
    echo(x) { return x; },
    echoBytes(u8) { return Array.from(u8); },
    makeBytes() { return new Uint8Array([10, 20, 30, 255]); },
    describeDict(d) { return Object.keys(d).sort().map(k => k + '=' + d[k]).join(','); },
    boom(msg) { throw new RangeError(msg || 'kaboom'); },
    throwNullProto() { throw Object.create(null); },
    throwBadGetter() { throw { get name() { throw new Error('name-boom'); }, get message() { throw new Error('msg-boom'); } }; },
    throwSymbol() { throw Symbol('sym'); },
    throwNull() { throw null; },
    getBigInt() { return 987654321098765432109876543210n; },
    getSymbol() { return Symbol('mySym'); },
    getNegZero() { return -0; },
    getNaN() { return NaN; },
    getInf() { return Infinity; },
    getNegInf() { return -Infinity; },
    getLoneSurrogate() { return 'a\uD800b'; },
    getDetachedAB() { const ab = new ArrayBuffer(8); ab.transfer(); return ab; },
    getDetachedU8() { const ab = new ArrayBuffer(8); const u8 = new Uint8Array(ab); ab.transfer(); return u8; },
    checkProto(obj) { return Object.getPrototypeOf(obj) === Object.prototype && Object.prototype.hasOwnProperty.call(obj, '__proto__'); },
    makeObjects(n) {
      const out = [];
      for (let i = 0; i < n; i++) out.push({ idx: i });
      return out;
    },
  };
  win.window = win;
  win.globalThis = win;
  return { win, doc, body, MockNode };
}

function loadImageDir(dir) {
  const names = fs.readdirSync(dir);
  const img = names.find(f => f.endsWith('.image'));
  const src = names.find(f => f.endsWith('.sources'));
  const chg = img.replace(/\.image$/, '.changes');
  return {
    label: path.basename(dir),
    image: new Uint8Array(fs.readFileSync(path.join(dir, img))),
    changes: new Uint8Array(fs.readFileSync(path.join(dir, chg))),
    sources: src ? { name: src, data: new Uint8Array(fs.readFileSync(path.join(dir, src))) } : undefined,
  };
}

function loadWebDirImage() {
  const manifest = JSON.parse(fs.readFileSync(path.join(webDir, 'manifest.json'), 'utf8'));
  const readGz = rel => {
    const raw = fs.readFileSync(path.join(webDir, rel));
    return raw[0] === 0x1f && raw[1] === 0x8b ? new Uint8Array(zlib.gunzipSync(raw)) : new Uint8Array(raw);
  };
  const imgMeta = manifest.files.find(f => f.path === 'Pharo.image');
  const chgMeta = manifest.files.find(f => f.path === 'Pharo.changes');
  const srcMeta = manifest.files.find(f => f.path.endsWith('.sources'));
  return {
    label: manifest.imageId || 'default',
    image: readGz(imgMeta.url),
    changes: readGz(chgMeta.url),
    sources: srcMeta ? { name: srcMeta.path, data: readGz(srcMeta.url) } : undefined,
  };
}

async function main() {
  const manifest = JSON.parse(fs.readFileSync(path.join(webDir, 'manifest.json'), 'utf8'));
  const wasmModule = await WebAssembly.compile(fs.readFileSync(path.join(webDir, 'pharo-web.wasm')));
  const stFiles = (manifest.st || []).map(rel => ({
    path: '/pharo/' + rel,
    data: new Uint8Array(fs.readFileSync(path.join(webDir, rel))),
  }));
  const libFiles = (manifest.libraries || []).map(name => ({
    path: '/pharo/' + name,
    data: new Uint8Array(0),
  }));

  const targets = [loadWebDirImage(), ...extraDirs.map(loadImageDir)];

  let passed = 0, failed = 0;
  async function check(name, fn) {
    try { await fn(); passed++; console.log('ok - ' + name); }
    catch (e) { failed++; console.error('not ok - ' + name); console.error('  ' + ((e && e.stack) || e)); }
  }

  for (const img of targets) {
    const tag = `[${img.label}] `;
    const mock = makeMockDOM();
    const vm = await PharoEmbed.start({
      image: img,
      files: [...libFiles, ...stFiles],
      createPharoVM,
      wasmModule,
      sliceMs: 6,
      yieldToFrame: false,
      bridge: { global: mock.win },
      PharoVMDriver,
      PharoChannel,
      PharoCatalog,
    });
    await vm.whenOpen(60000);

    try {
      await check(tag + 'bridge available, primitives, unicode, int64, arrays, bytes, dict round-trip', async () => {
        const res = await vm.call('eval', `
          | w arr nested bytes dict |
          w := JSObject window.
          arr := w call: 'makeArray'.
          nested := (arr at: 8) at: 'nested'.
          (arr at: 8) release.
          bytes := (w call: 'makeBytes') asByteArray asArray.
          dict := Dictionary new at: 'b' put: 2; at: 'a' put: 'hi'; yourself.
          {
            WebJS isAvailable.
            w at: 'innerWidth'.
            w call: 'sum' with: 17 with: 25.
            w call: 'echo' with: -123456.
            w call: 'echo' with: 1700000000000.
            w call: 'echo' with: 3.5.
            w call: 'echo' with: 'hello'.
            w call: 'echo' with: (String with: (Character value: 16r2603) with: (Character value: 16r1F600)).
            w call: 'echo' with: true.
            w call: 'echo' with: false.
            w call: 'echo' with: nil.
            arr first.
            arr second.
            arr third.
            arr fourth.
            arr fifth.
            arr sixth.
            (arr at: 7).
            nested.
            w call: 'echoBytes' with: #[1 2 254 255].
            bytes.
            w call: 'describeDict' with: dict
          }
        `);
        assert.deepEqual(res, [
          true, 1024, 42, -123456, 1700000000000, 3.5, 'hello', '\u2603\u{1F600}',
          true, false, null,
          1, 'two', true, false, null, 3.25, 1700000000000, 99,
          [1, 2, 254, 255], [10, 20, 30, 255], 'a=hi,b=2',
        ]);
      });

      await check(tag + 'property get/set/has/delete/keys, new, method calls, DNU, identity, DOM create/append/remove', async () => {
        const res = await vm.call('eval', `
          | doc body div btn ctr same keys hasBefore hasAfter |
          doc := JSObject document.
          body := doc body.
          div := doc createElement: 'div'.
          div setAttribute: 'id' with: 'box1'.
          div textContent: 'Hello from Pharo'.
          body appendChild: div.
          same := (doc getElementById: 'box1') = div.
          btn := doc createElement: 'button'.
          btn id: 'my-btn'.
          btn textContent: 'Click me'.
          div appendChild: btn.
          ctr := JSObject new: 'Counter' withArguments: #(10).
          ctr add: 5.
          ctr at: 'extra' put: 'ok'.
          hasBefore := ctr hasProperty: 'extra'.
          keys := ctr keys.
          ctr deleteProperty: 'extra'.
          hasAfter := ctr hasProperty: 'extra'.
          {
            doc title.
            div textContent.
            div call: 'getAttribute' with: 'id'.
            same.
            ctr at: 'n'.
            ctr isInstanceOf: (JSObject global at: 'Counter').
            ctr jsTypeOf.
            hasBefore.
            hasAfter.
            keys includes: 'n'.
            (doc getElementById: 'my-btn') textContent
          }
        `);
        assert.deepEqual(res, [
          'Mock Page', 'Hello from Pharo', 'box1', true,
          15, true, 'object', true, false, true, 'Click me',
        ]);
        assert.equal(mock.body.children.length, 1);
        assert.equal(mock.body.children[0].id, 'box1');
        assert.equal(mock.body.children[0].children[0].id, 'my-btn');
        // Remove the created div from Smalltalk
        await vm.call('eval', "(JSObject document getElementById: 'box1') call: 'remove'. true");
        assert.equal(mock.body.children.length, 0);
      });

      await check(tag + 'JS exceptions become WebJSError with jsName and message; released handle raises WebJSHandleError', async () => {
        const res = await vm.call('eval', `
          | err1 err2 h |
          err1 := [ JSObject window call: 'boom' with: 'bad value'. nil ]
            on: WebJSError do: [ :e | { e class name asString. e jsName. e messageText } ].
          h := JSObject new: 'Counter' withArguments: #(1).
          h release.
          err2 := [ h at: 'n'. nil ]
            on: WebJSHandleError do: [ :e | { e class name asString. h isReleased } ].
          { err1. err2 }
        `);
        assert.equal(res[0][0], 'WebJSError');
        assert.equal(res[0][1], 'RangeError');
        assert.match(res[0][2], /bad value/);
        assert.deepEqual(res[1], ['WebJSHandleError', true]);
      });

      await check(tag + 'JSObject =/hash contract in Set, exotic throws/values, detached ArrayBuffer, and __proto__ dict', async () => {
        const res = await vm.call('eval', `
          | w d1 d2 set setHasD2 hashBefore hashAfter e1 e2 e3 e4 bi sym nz nan inf ninf sur dab du8 protoOk |
          w := JSObject window.
          d1 := JSObject document.
          d2 := JSObject document.
          set := Set with: d1.
          setHasD2 := set includes: d2.
          hashBefore := d1 hash.
          d1 release.
          hashAfter := d1 hash.
          e1 := [ w call: 'throwNullProto' ] on: WebJSError do: [ :e | e jsName ].
          e2 := [ w call: 'throwBadGetter' ] on: WebJSError do: [ :e | e jsName ].
          e3 := [ w call: 'throwSymbol' ] on: WebJSError do: [ :e | e jsName ].
          e4 := [ w call: 'throwNull' ] on: WebJSError do: [ :e | e jsName ].
          bi := (w call: 'getBigInt') jsTypeOf.
          sym := (w call: 'getSymbol') jsTypeOf.
          nz := (w call: 'getNegZero') isFloat.
          nan := (w call: 'getNaN') isNaN.
          inf := (w call: 'getInf') isInfinite.
          ninf := (w call: 'getNegInf') isInfinite.
          sur := w call: 'getLoneSurrogate'.
          dab := [ (w call: 'getDetachedAB') asByteArray size ] on: WebJSError do: [ :e | e jsName ].
          du8 := [ (w call: 'getDetachedU8') asByteArray size ] on: WebJSError do: [ :e | e jsName ].
          protoOk := w call: 'checkProto' with: (Dictionary new at: '__proto__' put: 123; yourself).
          {
            d2 = (JSObject document).
            d2 hash = (JSObject document) hash.
            JSObject global = w.
            JSObject global hash = w hash.
            setHasD2.
            hashBefore = hashAfter.
            e1. e2. e3. e4. bi. sym. nz. nan. inf. ninf. sur. dab. du8. protoOk
          }
        `);
        assert.deepEqual(res, [
          true, true, true, true, true, true,
          'Error', 'Error', 'Error', 'Error',
          'bigint', 'symbol', true, true, true, true, 'a\uFFFDb', 'TypeError', 'TypeError', true,
        ]);
      });

      await check(tag + 'GC finalization releases JS handles with zero leaks', async () => {
        const res = await vm.call('eval', `
          | before during after |
          3 timesRepeat: [ Smalltalk garbageCollect. (Delay forMilliseconds: 30) wait ].
          before := WebJS handleCount.
          [ | arr |
            arr := JSObject window call: 'makeObjects' with: 400.
            during := WebJS handleCount.
            arr := nil ] value.
          5 timesRepeat: [ Smalltalk garbageCollect. (Delay forMilliseconds: 40) wait ].
          after := WebJS handleCount.
          { before. during. after }
        `);
        assert.ok(res[1] >= res[0] + 400, '400 handles allocated: ' + JSON.stringify(res));
        assert.ok(res[2] <= res[0] + 5, 'handles released by GC finalization: ' + JSON.stringify(res));
        console.log(`#   ${tag}finalization: before=${res[0]} during=${res[1]} after=${res[2]}`);
      });

      await check(tag + 'DOM events: addEventListener, options (preventDefault/stopPropagation/once), sync click, callback error isolation, removal', async () => {
        await vm.call('eval', `
          | doc btn log errs l1 l2 l3 |
          doc := JSObject document.
          btn := doc createElement: 'button'.
          btn id: 'ev-btn'.
          doc body appendChild: btn.
          log := OrderedCollection new.
          errs := OrderedCollection new.
          Smalltalk at: #BridgeTestLog put: log.
          Smalltalk at: #BridgeTestErrs put: errs.
          WebJS onCallbackError: [ :ex :listener | errs add: ex messageText ].
          l1 := btn on: 'click' do: [ :ev |
            log add: ('click:' , (ev at: 'type') , ':' , (ev at: 'detail') printString) ]
            options: (Dictionary new at: 'preventDefault' put: true; at: 'stopPropagation' put: true; yourself).
          l2 := btn on: 'click' do: [ :ev | log add: 'once-only' ]
            options: (Dictionary new at: 'once' put: true; yourself).
          l3 := btn on: 'click' do: [ :ev | self error: 'callback boom' ].
          Smalltalk at: #BridgeTestL1 put: l1.
          Smalltalk at: #BridgeTestL3 put: l3.
          true
        `);

        const btnNode = mock.doc.getElementById('ev-btn');
        assert.equal(btnNode._listeners.length, 3);

        // First click (from JS side)
        const ev1 = btnNode.click();
        assert.equal(ev1.defaultPrevented, true, 'preventDefault ran synchronously');
        assert.equal(ev1.propagationStopped, true, 'stopPropagation ran synchronously');

        // Wait for async semaphore delivery at next slice
        await new Promise(r => setTimeout(r, 80));

        // Second click (from Smalltalk synchronously via JS bridge: must NOT re-enter interpret!)
        await vm.call('eval', "(JSObject document getElementById: 'ev-btn') call: 'click'. (Delay forMilliseconds: 60) wait. true");

        // Remove l1 and l3, then click a third time
        await vm.call('eval', '(Smalltalk at: #BridgeTestL1) remove. (Smalltalk at: #BridgeTestL3) remove. true');
        assert.equal(btnNode._listeners.length, 0, 'all listeners removed from DOM node');
        btnNode.click();
        await new Promise(r => setTimeout(r, 60));

        const res = await vm.call('eval', `
          { (Smalltalk at: #BridgeTestLog) asArray.
            (Smalltalk at: #BridgeTestErrs) asArray.
            WebJS listenerCount }
        `);
        const clicks = res[0].filter(s => s === 'click:click:1');
        const onces = res[0].filter(s => s === 'once-only');
        assert.equal(clicks.length, 2, 'l1 fired twice, not on 3rd click: ' + JSON.stringify(res[0]));
        assert.equal(onces.length, 1, 'once listener fired exactly once: ' + JSON.stringify(res[0]));
        assert.equal(res[1].length, 2, 'both callback errors caught without crashing: ' + JSON.stringify(res[1]));
        assert.equal(res[2], 0, 'listenerCount is 0');
      });

      await check(tag + 'DOM event handles are finalized with zero leaks after firing 50 events', async () => {
        await vm.call('eval', `
          | btn count |
          count := 0.
          Smalltalk at: #BridgeEvCount put: 0.
          btn := JSObject document getElementById: 'ev-btn'.
          Smalltalk at: #BridgeEvL put: (btn on: 'click' do: [ :ev |
            ev at: 'type'.
            Smalltalk at: #BridgeEvCount put: (Smalltalk at: #BridgeEvCount) + 1 ]).
          true
        `);
        const baseHandles = await vm.call('eval', `
          3 timesRepeat: [ Smalltalk garbageCollect. (Delay forMilliseconds: 30) wait ].
          WebJS handleCount
        `);
        const btnNode = mock.doc.getElementById('ev-btn');
        for (let i = 0; i < 50; i++) btnNode.click();
        const t0 = Date.now();
        while (Date.now() - t0 < 5000) {
          const c = await vm.call('eval', 'Smalltalk at: #BridgeEvCount');
          if (c >= 50) break;
          await new Promise(r => setTimeout(r, 20));
        }
        const finalCount = await vm.call('eval', 'Smalltalk at: #BridgeEvCount');
        assert.equal(finalCount, 50, 'all 50 events delivered');
        const afterHandles = await vm.call('eval', `
          (Smalltalk at: #BridgeEvL) remove.
          Smalltalk globals removeKey: #BridgeEvL ifAbsent: [ nil ].
          5 timesRepeat: [ Smalltalk garbageCollect. (Delay forMilliseconds: 40) wait ].
          WebJS handleCount
        `);
        assert.ok(afterHandles <= baseHandles + 2, `event handles leaked: base=${baseHandles} after=${afterHandles}`);
        console.log(`#   ${tag}event handle finalization: base=${baseHandles} after50=${afterHandles}`);
      });

      await check(tag + 'trust boundary: #vm-origin channel calls cannot reach eval or WebJS (#fork and #now)', async () => {
        await vm.call('eval', `
          WebChannel at: 'read-title-fork' mode: #fork origins: #(#page #vm) put: [ :a | JSObject document title ].
          WebChannel at: 'read-title-now' mode: #now origins: #(#page #vm) put: [ :a | JSObject document title ].
          true
        `);
        // #page origin succeeds
        assert.equal(await vm.call('read-title-fork', null, { origin: 'page' }), 'Mock Page');
        assert.equal(await vm.call('read-title-now', null, { origin: 'page' }), 'Mock Page');
        // #vm origin: eval refused with NoHandler, custom handlers refused with WebJSSecurityError
        const evalVm = await vm.call('eval', 'JSObject document title', { origin: 'vm' }).then(() => 'resolved', e => e.name);
        const forkVm = await vm.call('read-title-fork', null, { origin: 'vm' }).then(() => 'resolved', e => e.name);
        const nowVm = await vm.call('read-title-now', null, { origin: 'vm' }).then(() => 'resolved', e => e.name);
        assert.equal(evalVm, 'NoHandler');
        assert.equal(forkVm, 'WebJSSecurityError');
        assert.equal(nowVm, 'WebJSSecurityError');
      });

      await check(tag + 'shutdown/dispose removes all remaining DOM listeners', async () => {
        await vm.call('eval', `
          | btn |
          btn := JSObject document getElementById: 'ev-btn'.
          btn on: 'click' do: [ :ev | ].
          btn on: 'keydown' do: [ :ev | ].
          true
        `);
        const btnNode = mock.doc.getElementById('ev-btn');
        assert.equal(btnNode._listeners.length, 2);
        vm.dispose();
        assert.equal(btnNode._listeners.length, 0, 'dispose cleaned up all DOM listeners');
        assert.equal(vm.bridge.handleCount, 0);
        assert.equal(vm.bridge.listenerCount, 0);
      });
    } finally {
      vm.dispose();
    }

    // Also test bridge: false (security opt-out / worker-like unavailability)
    await check(tag + 'bridge: false makes WebJS unavailable and fails raw primitives with unsupported operation', async () => {
      const vmOff = await PharoEmbed.start({
        image: img,
        files: [...libFiles, ...stFiles],
        createPharoVM,
        wasmModule,
        sliceMs: 6,
        yieldToFrame: false,
        bridge: false,
        PharoVMDriver,
        PharoChannel,
        PharoCatalog,
      });
      try {
        await vmOff.whenOpen(60000);
        assert.equal(vmOff.bridge, null);
        // Load web-js.st manually to test Smalltalk-side refusal when host has no bridge
        await vmOff.call('eval', "(CodeImporter fileNamed: '/pharo/st/web-js.st') logSource: false; parseChunks; evaluate. true");
        const res = await vmOff.call('eval', `
          {
            WebJS isAvailable.
            [ JSObject window. 'ok' ] on: WebJSUnavailableError do: [ :e | e class name asString ].
            [ WebJS primInvoke: #[1 1 0 0 0 0 0 0 0]. 'ok' ] on: WebJSUnavailableError do: [ :e | e class name asString ]
          }
        `);
        assert.deepEqual(res, [false, 'WebJSUnavailableError', 'WebJSUnavailableError']);
      } finally {
        vmOff.dispose();
      }
    });

    // Snapshot + reload: saved JSObject handles must NEVER alias new-session handles
    await check(tag + 'snapshot + reload rejects stale JSObject handles without aliasing new-session handles', async () => {
      const mock1 = makeMockDOM();
      const vm1 = await PharoEmbed.start({
        image: img,
        files: [...libFiles, ...stFiles],
        createPharoVM,
        wasmModule,
        sliceMs: 6,
        yieldToFrame: false,
        bridge: { global: mock1.win },
        PharoVMDriver,
        PharoChannel,
        PharoCatalog,
      });
      let savedImg, savedChg;
      try {
        await vm1.whenOpen(60000);
        await vm1.call('eval', `
          Smalltalk at: #SavedCounter put: (JSObject new: 'Counter' withArguments: #(111)).
          Smalltalk snapshot: true andQuit: false.
          true
        `);
        savedImg = vm1.FS.readFile('/pharo/Pharo.image').slice();
        savedChg = vm1.FS.readFile('/pharo/Pharo.changes').slice();
      } finally {
        vm1.dispose();
      }

      const mock2 = makeMockDOM();
      const vm2 = await PharoEmbed.start({
        image: { image: savedImg, changes: savedChg, sources: img.sources },
        files: [...libFiles, ...stFiles],
        createPharoVM,
        wasmModule,
        sliceMs: 6,
        yieldToFrame: false,
        bridge: { global: mock2.win },
        PharoVMDriver,
        PharoChannel,
        PharoCatalog,
      });
      try {
        await vm2.whenOpen(60000);
        const res = await vm2.call('eval', `
          | saved fresh readErr instErr evErr eqRes |
          saved := Smalltalk at: #SavedCounter.
          fresh := JSObject new: 'Counter' withArguments: #(999).
          readErr := [ saved at: 'n' ] on: Error do: [ :e | e class name asString ].
          instErr := [ saved isInstanceOf: (JSObject global at: 'Counter') ] on: Error do: [ :e | e class name asString ].
          evErr := [ saved on: 'click' do: [ :ev | ] ] on: Error do: [ :e | e class name asString ].
          eqRes := saved = fresh.
          { saved handle = fresh handle. saved epoch ~= fresh epoch. readErr. instErr. evErr. eqRes. fresh at: 'n' }
        `);
        assert.deepEqual(res, [true, true, 'WebJSHandleError', 'WebJSHandleError', 'WebJSHandleError', false, 999]);
      } finally {
        vm2.dispose();
      }
    });

    // Reentrant synchronous vm.stop() from inside a JS function invoked via WebJS
    await check(tag + 'synchronous vm.stop() inside a JS bridge call cleanly halts the VM without crashing', async () => {
      let vmStop = null;
      let stopped = false;
      let crashed = null;
      const mockStop = makeMockDOM();
      mockStop.win.stopFromJS = () => { vmStop.stop(); return 'stopping'; };
      vmStop = await PharoEmbed.start({
        image: img,
        files: [...libFiles, ...stFiles],
        createPharoVM,
        wasmModule,
        sliceMs: 6,
        yieldToFrame: false,
        bridge: { global: mockStop.win },
        onStop() { stopped = true; },
        onCrash(m) { crashed = m; },
        PharoVMDriver,
        PharoChannel,
        PharoCatalog,
      });
      try {
        await vmStop.whenOpen(60000);
        const errName = await vmStop.call('eval', "JSObject window call: 'stopFromJS'").then(() => 'ok', e => e.name);
        await new Promise(r => setTimeout(r, 80));
        assert.equal(crashed, null);
        assert.equal(stopped, true);
        assert.equal(vmStop.isRunning, false);
        assert.equal(errName, 'VMExitedError');
      } finally {
        vmStop.dispose();
      }
    });

    // Event flood & handle limit exhaustion with zero leaks
    await check(tag + 'bounded event flood (3x maxEvents) and maxHandles exhaustion release cleanly with zero leaks', async () => {
      const mockLim = makeMockDOM();
      mockLim.win.makeObj = () => ({});
      const vmLim = await PharoEmbed.start({
        image: img,
        files: [...libFiles, ...stFiles],
        createPharoVM,
        wasmModule,
        sliceMs: 6,
        yieldToFrame: false,
        bridge: { global: mockLim.win, maxHandles: 25, maxEvents: 10 },
        PharoVMDriver,
        PharoChannel,
        PharoCatalog,
      });
      try {
        await vmLim.whenOpen(60000);
        await vmLim.call('eval', `
          | doc btn |
          doc := JSObject document.
          btn := doc createElement: 'button'.
          btn id: 'flood-btn'.
          doc body appendChild: btn.
          Smalltalk at: #FloodCount put: 0.
          Smalltalk at: #FloodL put: (btn on: 'click' do: [ :ev |
            Smalltalk at: #FloodCount put: (Smalltalk at: #FloodCount) + 1 ]).
          true
        `);
        const btnNode = mockLim.doc.getElementById('flood-btn');
        for (let i = 0; i < 30; i++) btnNode.click();
        await new Promise(r => setTimeout(r, 150));
        const res = await vmLim.call('eval', `
          | w kept err afterFlood afterExhaust |
          (Smalltalk at: #FloodL) remove.
          Smalltalk globals removeKey: #FloodL ifAbsent: [ nil ].
          5 timesRepeat: [ Smalltalk garbageCollect. (Delay forMilliseconds: 30) wait ].
          afterFlood := WebJS handleCount.
          w := JSObject window.
          kept := OrderedCollection new.
          err := [ 35 timesRepeat: [ kept add: (w call: 'makeObj') ]. 'none' ]
            on: WebJSHandleError do: [ :e | e class name asString ].
          kept do: [ :h | h release ].
          w release.
          afterExhaust := WebJS handleCount.
          { Smalltalk at: #FloodCount. afterFlood. err. afterExhaust }
        `);
        assert.ok(res[0] > 0 && res[0] <= 10, 'bounded event flood: ' + res[0]);
        assert.equal(res[1], 0, 'zero handles leaked after flood: ' + res[1]);
        assert.equal(res[2], 'WebJSHandleError', 'handle limit raised WebJSHandleError');
        assert.equal(res[3], 0, 'zero handles leaked after exhaustion release: ' + res[3]);
      } finally {
        vmLim.dispose();
      }
    });
  }

  console.log(`# ${passed} passed, ${failed} failed`);
  process.exit(failed ? 1 : 0);
}

main().catch(e => {
  console.error((e && e.stack) || e);
  process.exit(1);
});
