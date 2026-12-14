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
const { spawnSync } = require('node:child_process');
const fs = require('node:fs');
const path = require('node:path');
const zlib = require('node:zlib');

const isTermStressMode = process.argv[2] === '--termination-stress';
const srcdir = path.resolve(__dirname, '../..');
const webDir = path.resolve((isTermStressMode ? process.argv[3] : process.argv[2]) || path.join(srcdir, 'build-wasm/web'));
const extraDirs = (isTermStressMode ? process.argv.slice(4) : process.argv.slice(3)).filter(Boolean);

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
    get isConnected() {
      let cur = this;
      while (cur) {
        if (cur === body) return true;
        cur = cur.parentNode;
      }
      return false;
    }
    contains(node) {
      let cur = node;
      while (cur) {
        if (cur === this) return true;
        cur = cur.parentNode;
      }
      return false;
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
    hasChildNodes() { return this.children.length > 0; }
    focus() { this.focused = true; }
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
    Date,
    Math,
    Promise,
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
    isWebDir: true,
    image: readGz(imgMeta.url),
    changes: readGz(chgMeta.url),
    sources: srcMeta ? { name: srcMeta.path, data: readGz(srcMeta.url) } : undefined,
  };
}

async function main() {
  const manifest = JSON.parse(fs.readFileSync(path.join(webDir, 'manifest.json'), 'utf8'));
  const wasmModule = await WebAssembly.compile(fs.readFileSync(path.join(webDir, 'pharo-web.wasm')));
  const stFiles = [...(manifest.st || []), ...(manifest.embedSt || [])].map(rel => ({
    path: '/pharo/' + rel,
    data: new Uint8Array(fs.readFileSync(path.join(webDir, rel))),
  }));
  const libFiles = (manifest.libraries || []).map(name => ({
    path: '/pharo/' + name,
    data: new Uint8Array(0),
  }));

  if (isTermStressMode) {
    const img = extraDirs.length ? loadImageDir(extraDirs[0]) : loadWebDirImage();
    const mockTerm = makeMockDOM();
    mockTerm.win.mk = n => Array.from({ length: n }, (_, i) => ({ i }));
    let captured = '';
    const vmTerm = await PharoEmbed.start({
      image: img,
      files: [...libFiles, ...stFiles],
      createPharoVM,
      wasmModule,
      sliceMs: 6,
      yieldToFrame: false,
      bridge: { global: mockTerm.win, maxHandles: 4000 },
      PharoVMDriver,
      PharoChannel,
      PharoCatalog,
      onOutput(fd, text) { captured += text; },
      onDiag(text) { captured += text + '\n'; },
    });
    try {
      await vmTerm.whenOpen(30000);
      // 1. n8c: terminating a priority-40 bridge-looping process from priority 50 (40 trials)
      const n8cDone = await vmTerm.call('eval', `
        | doc done |
        doc := JSObject document.
        done := Semaphore new.
        Smalltalk at: #R2N8 put: 0.
        [
          1 to: 40 do: [ :trial |
            | p |
            p := [ [ true ] whileTrue: [ doc createElement: 'span' ] ] newProcess.
            p priority: 40.
            p resume.
            (Delay forMilliseconds: 1 + (trial \\\\ 5)) wait.
            p terminate.
            Smalltalk at: #R2N8 put: trial ].
          done signal
        ] forkAt: 50.
        done wait.
        doc release.
        Smalltalk at: #R2N8
      `, { timeoutMs: 25000 });
      assert.equal(n8cDone, 40, 'n8c CTRL=50 completed 40/40');

      // 2. Round 3 Item 1 & Round 4 Item 5 (n8d KIND=arr): 3 x 60 terminations of priority-40 callers decoding 200-handle replies
      for (let round = 1; round <= 3; round++) {
        const n8dRes = await vmTerm.call('eval', `
          | w done |
          w := JSObject window.
          done := Semaphore new.
          Smalltalk at: #R3N8D put: 0.
          [
            1 to: 60 do: [ :trial |
              | p |
              p := [ [ true ] whileTrue: [ w call: 'mk' with: 200 ] ] newProcess.
              p priority: 40.
              p resume.
              (Delay forMilliseconds: 1 + (trial \\\\ 7)) wait.
              p terminate.
              Smalltalk at: #R3N8D put: trial ].
            done signal
          ] forkAt: 50.
          done wait.
          w release.
          3 timesRepeat: [ Smalltalk garbageCollect. (Delay forMilliseconds: 50) wait ].
          { Smalltalk at: #R3N8D. WebJS handleCount }
        `, { timeoutMs: 30000 });
        assert.equal(n8dRes[0], 60, `n8d KIND=arr round ${round} completed 60/60`);
        assert.equal(n8dRes[1], 0, `n8d KIND=arr round ${round} leaked 0 handles: ` + JSON.stringify(n8dRes));
        assert.equal(vmTerm.bridge.pendingReplyCount, 0, `n8d KIND=arr round ${round} left 0 pending replies`);
      }
      assert.equal(vmTerm.isRunning, true, 'VM remained alive throughout termination stress');
      const badMatch = captured.match(/previousLink|MessageNotUnderstood|Error:|removeEphemeron|VMExitedError/);
      assert.ok(!badMatch, 'VM output contained FinalizationRegistry/VM error (' + (badMatch && badMatch[0]) + '): ' + captured.slice(-800));
    } catch (e) {
      console.error('termination-stress failure:', (e && e.stack) || e);
      if (captured) console.error('captured VM output:\n' + captured.slice(-1200));
      process.exit(1);
    } finally {
      vmTerm.dispose();
    }
    process.exit(0);
  }

  const targets = [
    Object.assign(loadWebDirImage(), { dir: '' }),
    ...extraDirs.map(d => Object.assign(loadImageDir(d), { dir: path.resolve(d) })),
  ];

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

      await check(tag + 'trust boundary: #vm-origin channel calls cannot reach eval, #ui, WebJS, C primitives, close/start, or cancel unwinds', async () => {
        let vmSideEffects = 0;
        mock.win.vmSideEffect = () => { vmSideEffects++; return 'ran'; };
        await vm.call('eval', `
          | probeCls |
          probeCls := (Object << #VMOriginPrimProbe package: 'VMOriginPrimProbe') install.
          probeCls class compile: 'inv: b meta: m <primitive: #primitiveJSInvoke module: #WebJSPlugin error: ec> ^ ec asString'.
          WebChannel at: 'read-title-fork' mode: #fork origins: #(#page #vm) put: [ :a | JSObject document title ].
          WebChannel at: 'read-title-now' mode: #now origins: #(#page #vm) put: [ :a | JSObject document title ].
          WebChannel at: 'read-title-ui' mode: #ui origins: #(#page #vm) put: [ :a | JSObject document title ].
          WebChannel at: 'raw-prim' mode: #fork origins: #(#page #vm) put: [ :a |
            | s |
            s := WriteStream on: ByteArray new.
            s nextPut: 5.
            WebJS writeUint32: WebJS currentEpoch on: s.
            WebJS writeUint32: 0 on: s.
            WebJS writeString: 'vmSideEffect' on: s.
            WebJS writeUint32: 0 on: s.
            WebJS primitiveInvoke: s contents meta: (Array new: 2) ].
          WebChannel at: 'direct-c-prim' mode: #fork origins: #(#page #vm) put: [ :a |
            | s |
            s := WriteStream on: ByteArray new.
            s nextPut: 5.
            WebJS writeUint32: WebJS currentEpoch on: s.
            WebJS writeUint32: 0 on: s.
            WebJS writeString: 'vmSideEffect' on: s.
            WebJS writeUint32: 0 on: s.
            probeCls inv: s contents meta: (Array new: 2) ].
          WebChannel at: 'raw-invoke-req' mode: #fork origins: #(#page #vm) put: [ :a |
            | s |
            s := WriteStream on: ByteArray new.
            s nextPut: 1.
            WebJS writeUint32: WebJS currentEpoch on: s.
            WebJS writeUint32: 0 on: s.
            WebJS writeString: 'innerWidth' on: s.
            WebJS invokeRequest: s contents ].
          WebChannel at: 'close-start' mode: #fork origins: #(#page #vm) put: [ :a | WebJS close. WebJS start ].
          WebChannel at: 'open-raw' mode: #fork origins: #(#page #vm) put: [ :a | WebJS primitiveOpen: 0 ].
          WebChannel at: 'hijack-err' mode: #fork origins: #(#page #vm) put: [ :a | WebJS onCallbackError: nil ].
          WebChannel at: 'kill-listener' mode: #fork origins: #(#page #vm) put: [ :a | (Smalltalk at: #TrustedL) markRemoved ].
          Smalltalk at: #CancelEnsureLeak put: nil.
          WebChannel at: 'cancel-ensure' mode: #fork origins: #(#page #vm) put: [ :a |
            [ (Delay forMilliseconds: 2000) wait ]
              ensure: [
                Smalltalk at: #CancelEnsureLeak put: ([ JSObject document title ] on: Error do: [ :e | e class name asString ]) ] ].
          true
        `);
        // Public raw prim* and basicPrim* must not exist on WebJS
        const removedPrims = await vm.call('eval', `{
          WebJS class includesSelector: #primInvoke:.
          WebJS class includesSelector: #basicPrimInvoke:.
          WebJS class includesSelector: #primOpen:.
          WebJS class includesSelector: #basicPrimOpen:
        }`);
        assert.deepEqual(removedPrims, [false, false, false, false], 'raw prim/basicPrim selectors removed');
        // Set up a trusted #page button + listener to verify #vm close-start cannot DoS it
        await vm.call('eval', `
          | b |
          b := JSObject document createElement: 'button'.
          b id: 'trusted-app-btn'.
          JSObject document body appendChild: b.
          Smalltalk at: #TrustedBtn put: b.
          Smalltalk at: #TrustedClicks put: 0.
          Smalltalk at: #TrustedL put: (b on: 'click' do: [ :e |
            Smalltalk at: #TrustedClicks put: (Smalltalk at: #TrustedClicks) + 1 ]).
          true
        `);
        // #page origin succeeds (including #ui)
        assert.equal(await vm.call('read-title-fork', null, { origin: 'page' }), 'Mock Page');
        assert.equal(await vm.call('read-title-now', null, { origin: 'page' }), 'Mock Page');
        assert.equal(await vm.call('read-title-ui', null, { origin: 'page' }), 'Mock Page');
        // #vm origin: eval & #ui refused with NoHandler; all WebJS entry points and direct C prims refused
        assert.equal(await vm.call('eval', 'JSObject document title', { origin: 'vm' }).then(() => 'resolved', e => e.name), 'NoHandler');
        assert.equal(await vm.call('read-title-ui', null, { origin: 'vm' }).then(() => 'resolved', e => e.name), 'NoHandler');
        assert.equal(await vm.call('read-title-fork', null, { origin: 'vm' }).then(() => 'resolved', e => e.name), 'WebJSSecurityError');
        assert.equal(await vm.call('read-title-now', null, { origin: 'vm' }).then(() => 'resolved', e => e.name), 'WebJSSecurityError');
        assert.equal(await vm.call('raw-prim', null, { origin: 'vm' }).then(() => 'resolved', e => e.name), 'WebJSSecurityError');
        assert.equal(await vm.call('direct-c-prim', null, { origin: 'vm' }), 'no modification', 'C primitive refuses #vm directly');
        assert.equal(vmSideEffects, 0, 'JS vmSideEffect must NEVER run from #vm');
        assert.equal(await vm.call('raw-invoke-req', null, { origin: 'vm' }).then(() => 'resolved', e => e.name), 'WebJSSecurityError');
        assert.equal(await vm.call('close-start', null, { origin: 'vm' }).then(() => 'resolved', e => e.name), 'WebJSSecurityError');
        assert.equal(await vm.call('open-raw', null, { origin: 'vm' }).then(() => 'resolved', e => e.name), 'WebJSSecurityError');
        assert.equal(await vm.call('hijack-err', null, { origin: 'vm' }).then(() => 'resolved', e => e.name), 'WebJSSecurityError');
        assert.equal(await vm.call('kill-listener', null, { origin: 'vm' }).then(() => 'resolved', e => e.name), 'WebJSSecurityError');
        // Cancelled #vm call: ensure block runs on terminator process, which MUST stay tracked
        const cancelRes = await vm.call('cancel-ensure', null, { origin: 'vm', timeoutMs: 120 }).then(() => 'resolved', e => e.name);
        assert.equal(cancelRes, 'TimeoutError');
        await new Promise(r => setTimeout(r, 250));
        assert.equal(await vm.call('eval', 'Smalltalk at: #CancelEnsureLeak'), 'WebJSSecurityError',
          'ensure block of cancelled #vm call must be refused with WebJSSecurityError');
        // Trusted app listener & handle still work after #vm close-start attempt
        mock.doc.getElementById('trusted-app-btn').click();
        await new Promise(r => setTimeout(r, 80));
        const appCheck = await vm.call('eval', `
          | c id |
          c := Smalltalk at: #TrustedClicks.
          id := (Smalltalk at: #TrustedBtn) id.
          (Smalltalk at: #TrustedL) remove.
          (Smalltalk at: #TrustedBtn) call: 'remove'.
          (Smalltalk at: #TrustedBtn) release.
          Smalltalk globals removeKey: #TrustedL ifAbsent: [ nil ].
          Smalltalk globals removeKey: #TrustedBtn ifAbsent: [ nil ].
          { c. id }
        `);
        assert.deepEqual(appCheck, [1, 'trusted-app-btn']);
      });

      await check(tag + 'Round 1 & 2: OOM near heap limit runs JS side effect ONCE; OOM handler can re-enter bridge without deadlocking; token drop frees handles', async () => {
        let sideEffectCalls = 0;
        mock.win.sideEffect = n => { sideEffectCalls++; return 'x'.repeat(n); };
        mock.win.makeObj = () => ({ ok: true });
        const oomRes = await vm.call('eval', `
          | w r p67 |
          w := JSObject window.
          p67 := Smalltalk vm parameterAt: 67.
          Smalltalk garbageCollect.
          Smalltalk vm parameterAt: 67 put: (Smalltalk vm parameterAt: 1) + (16 * 1024 * 1024).
          r := [ (w call: 'sideEffect' with: 200000000) size ]
            on: OutOfMemory do: [ :e |
              Smalltalk vm parameterAt: 67 put: p67.
              'handled, innerWidth=' , (w at: 'innerWidth') printString ].
          Smalltalk vm parameterAt: 67 put: p67.
          w release.
          r
        `, { timeoutMs: 120000 });
        assert.equal(sideEffectCalls, 1, 'JS sideEffect() must run ONCE on OOM, ran ' + sideEffectCalls);
        assert.equal(oomRes, 'handled, innerWidth=1024', 'OOM handler re-entered bridge cleanly: ' + oomRes);
        assert.equal(await vm.call('eval', "JSObject window at: 'innerWidth'"), 1024, 'unrelated bridge call succeeds after OOM handler');

        // Token-keyed replies: an in-flight invoke is not clobbered by another invoke, and drop frees its handle
        const dropRes = await vm.call('eval', `
          | before afterOther afterDrop s m1 size1 tok1 |
          3 timesRepeat: [ Smalltalk garbageCollect. (Delay forMilliseconds: 20) wait ].
          before := WebJS handleCount.
          s := WriteStream on: ByteArray new.
          s nextPut: 5.
          WebJS writeUint32: WebJS currentEpoch on: s.
          WebJS writeUint32: 0 on: s.
          WebJS writeString: 'makeObj' on: s.
          WebJS writeUint32: 0 on: s.
          m1 := Array new: 2.
          size1 := WebJS primitiveInvoke: s contents meta: m1.
          tok1 := m1 at: 1.
          "Another bridge call does NOT drop tok1's pending handle"
          afterOther := WebJS handleCount.
          WebJS primitiveDropReply: tok1.
          afterDrop := WebJS handleCount.
          { before. afterOther. afterDrop }
        `);
        assert.equal(dropRes[1], dropRes[0] + 1, 'concurrent bridge call preserved tok1 handle: ' + JSON.stringify(dropRes));
        assert.equal(dropRes[2], dropRes[0], 'primitiveDropReply: freed tok1 handle cleanly: ' + JSON.stringify(dropRes));
      });

      await check(tag + 'Round 1 & 2: DOM listener lifetime (detached-but-reachable survives handle release/GC, live DOM survives GC, removeListenersIn: cleans subtree)', async () => {
        // Item 5 (a): build subtree offscreen, drop wrappers + GC, then attach -> click must STILL fire
        await vm.call('eval', `
          | doc box btn |
          Smalltalk at: #OffHits put: 0.
          doc := JSObject document.
          box := doc createElement: 'div'. box id: 'offscreen'.
          btn := doc createElement: 'button'. btn id: 'offbtn'.
          box appendChild: btn.
          Smalltalk at: #OffL put: (btn on: 'click' do: [ :ev | Smalltalk at: #OffHits put: (Smalltalk at: #OffHits) + 1 ]).
          JSObject window at: '__offbox' put: box.
          btn release. box release. doc release.
          3 timesRepeat: [ Smalltalk garbageCollect. (Delay forMilliseconds: 20) wait ].
          true
        `);
        mock.body.appendChild(mock.win.__offbox);
        mock.doc.getElementById('offbtn').click();
        await new Promise(r => setTimeout(r, 80));
        const offRes = await vm.call('eval', `
          | h |
          h := Smalltalk at: #OffHits.
          (Smalltalk at: #OffL) remove.
          (JSObject document getElementById: 'offscreen') call: 'remove'.
          JSObject window deleteProperty: '__offbox'.
          h
        `);
        assert.equal(offRes, 1, 'offscreen listener stayed alive after handle release + GC');

        // Item 5 (b): live panel detached by page (still referenced), stale wrapper finalized, re-attached -> click fires
        await vm.call('eval', `
          | doc panel btn |
          Smalltalk at: #PanelHits put: 0.
          doc := JSObject document.
          panel := doc createElement: 'div'. panel id: 'tab-panel'.
          btn := doc createElement: 'button'. btn id: 'tab-btn'.
          panel appendChild: btn.
          doc body appendChild: panel.
          Smalltalk at: #PanelL put: (btn on: 'click' do: [ :ev | Smalltalk at: #PanelHits put: (Smalltalk at: #PanelHits) + 1 ]).
          Smalltalk at: #StaleBtn put: btn.
          true
        `);
        const panelNode = mock.doc.getElementById('tab-panel');
        panelNode.remove();
        await vm.call('eval', `Smalltalk globals removeKey: #StaleBtn. 3 timesRepeat: [ Smalltalk garbageCollect. (Delay forMilliseconds: 20) wait ]. true`);
        mock.body.appendChild(panelNode);
        mock.doc.getElementById('tab-btn').click();
        await new Promise(r => setTimeout(r, 80));
        const panelRes = await vm.call('eval', `
          | h |
          h := Smalltalk at: #PanelHits.
          (Smalltalk at: #PanelL) remove.
          (JSObject document getElementById: 'tab-panel') call: 'remove'.
          h
        `);
        assert.equal(panelRes, 1, 're-attached tab panel listener stayed alive after stale wrapper GC');

        // Live DOM button keeps working after Smalltalk JSObject is GC'd, and removeListenersIn: cleans subtree
        await vm.call('eval', `
          | doc box label b |
          doc := JSObject document.
          box := doc createElement: 'div'.
          box id: 'live-box'.
          label := doc createElement: 'p'.
          b := doc createElement: 'button'.
          b id: 'live-btn'.
          Smalltalk at: #LiveBtnClicks put: 0.
          b on: 'click' do: [ :ev |
            label textContent: 'clicked'.
            Smalltalk at: #LiveBtnClicks put: (Smalltalk at: #LiveBtnClicks) + 1 ].
          box appendChild: label.
          box appendChild: b.
          doc body appendChild: box.
          b release.
          box release.
          doc release.
          3 timesRepeat: [ Smalltalk garbageCollect. (Delay forMilliseconds: 20) wait ].
          true
        `);
        mock.doc.getElementById('live-btn').click();
        await new Promise(r => setTimeout(r, 80));
        const liveRes = await vm.call('eval', `
          | clicks removed afterCount |
          clicks := Smalltalk at: #LiveBtnClicks.
          removed := WebJS removeListenersIn: (JSObject document getElementById: 'live-box').
          afterCount := WebJS listenerCount.
          (JSObject document getElementById: 'live-box') call: 'remove'.
          { clicks. removed. afterCount. (WebJS classPool at: #Listeners) size }
        `);
        assert.deepEqual(liveRes, [1, 1, 0, 0], 'live button survived GC and removeListenersIn: cleaned it: ' + JSON.stringify(liveRes));
      });

      await check(tag + 'Round 1: encoder budget (dag/square), live-getter arrays, WebJSProtocolError, value/value:/jsCall, custom global OP_EVAL, sync interrupt()', async () => {
        mock.win.dag = k => { let x = [1]; for (let i = 0; i < k; i++) x = [x, x]; return x; };
        mock.win.square = n => { const row = new Array(n).fill(7); return new Array(n).fill(row); };
        mock.win.shrinking = () => { const inner = [0, 'b', 'c']; Object.defineProperty(inner, 0, { get() { inner.length = 1; return 'a'; }, configurable: true, enumerable: true }); return [inner, 'x', 'y']; };
        mock.win.growing = () => { const inner = ['a']; Object.defineProperty(inner, 0, { get() { inner.length = 1; inner.push('INJECTED'); return 'a'; }, configurable: true, enumerable: true }); return [inner, 'z']; };
        mock.win.lenProxy = () => { let n = 0; return new Proxy([1, 2, 3], { get(t, k) { if (k === 'length') return (n++ === 0) ? 3 : 1; return Reflect.get(t, k); } }); };
        mock.win.revoked = () => { const r = Proxy.revocable([], {}); r.revoke(); return r.proxy; };
        mock.win.makeInput = () => ({ value: 'typed text', size: 20, name: 'q' });
        mock.win.addFn = (a = 10, b = 5) => a + b;

        const t0 = Date.now();
        const r = await vm.call('eval', `
          | w sq dg sh gr lp rev inp fn evalErr truncErr trailErr |
          w := JSObject window.
          dg := w call: 'dag' with: 20.
          sq := w call: 'square' with: 3000.
          sh := w call: 'shrinking'.
          gr := w call: 'growing'.
          lp := w call: 'lenProxy'.
          rev := w call: 'revoked'.
          inp := w call: 'makeInput'.
          fn := w at: 'addFn'.
          evalErr := [ WebJS eval: 'typeof process' ] on: WebJSSecurityError do: [ :e | e class name asString ].
          truncErr := [ WebJS decodeReply: #[0 6 10 0 0 0 65] ] on: WebJSProtocolError do: [ :e | e class name asString ].
          trailErr := [ WebJS decodeReply: #[0 3 99] ] on: WebJSProtocolError do: [ :e | e class name asString ].
          {
            dg isArray and: [ dg size = 2 ].
            sq isKindOf: JSObject.
            sh.
            gr.
            lp.
            rev isKindOf: JSObject.
            inp value.
            (inp value: 'updated').
            inp value.
            inp at: 'size'.
            inp at: 'name'.
            fn value.
            fn value: 100.
            fn jsCall.
            fn jsCallWith: 20.
            fn jsCallWith: 20 with: 3.
            fn jsCallWithArguments: #(7 8).
            evalErr.
            truncErr.
            trailErr
          }
        `);
        assert.ok(Date.now() - t0 < 5000, 'dag 20 + square 3000 fast');
        assert.deepEqual(r, [
          true, true,
          [['a', null, null], 'x', 'y'],
          [['a'], 'z'],
          [1, 2, 3],
          true,
          'typed text', 'updated', 'updated', 20, 'q',
          15, 105, 15, 25, 23, 15,
          'WebJSSecurityError', 'WebJSProtocolError', 'WebJSProtocolError',
        ]);

        // Finding 7: synchronous vm.interrupt() from a page click listener inside a bridge call must not throw
        let intThrown = null;
        await vm.call('eval', `
          | b |
          b := JSObject document createElement: 'button'.
          b id: 'int-btn'.
          JSObject document body appendChild: b.
          true
        `);
        const intBtn = mock.doc.getElementById('int-btn');
        const onInt = () => { try { vm.interrupt(); } catch (e) { intThrown = e.message; } };
        intBtn.addEventListener('click', onInt);
        const clickOk = await vm.call('eval', "(JSObject document getElementById: 'int-btn') call: 'click'. 'ok'");
        intBtn.removeEventListener('click', onInt);
        assert.equal(intThrown, null, 'interrupt() inside sync bridge call must not throw: ' + intThrown);
        assert.equal(clickOk, 'ok');
        await vm.call('eval', "(JSObject document getElementById: 'int-btn') call: 'remove'. true");
      });

      await check(tag + 'Round 1: serial FIFO event ordering (200 events, zero lost updates)', async () => {
        await vm.call('eval', `
          | b |
          b := JSObject document createElement: 'button'.
          b id: 'fifo-btn'.
          JSObject document body appendChild: b.
          Smalltalk at: #FifoCount put: 0.
          Smalltalk at: #FifoSeq put: OrderedCollection new.
          Smalltalk at: #FifoL put: (b on: 'click' do: [ :ev |
            Smalltalk at: #FifoCount put: (Smalltalk at: #FifoCount) + 1.
            (Smalltalk at: #FifoSeq) add: (ev at: 'seq') ]).
          true
        `);
        const b = mock.doc.getElementById('fifo-btn');
        for (let i = 1; i <= 200; i++) b.dispatchEvent({ type: 'click', seq: i });
        const t0 = Date.now();
        while (Date.now() - t0 < 10000) {
          if ((await vm.call('eval', 'Smalltalk at: #FifoCount')) >= 200) break;
          await new Promise(r => setTimeout(r, 20));
        }
        const fifoRes = await vm.call('eval', `
          | cnt seq ok |
          cnt := Smalltalk at: #FifoCount.
          seq := (Smalltalk at: #FifoSeq) asArray.
          ok := seq = (1 to: 200) asArray.
          (Smalltalk at: #FifoL) remove.
          (JSObject document getElementById: 'fifo-btn') call: 'remove'.
          { cnt. ok }
        `);
        assert.deepEqual(fifoRes, [200, true], 'strict FIFO order & exact count: ' + JSON.stringify(fifoRes));

        // Terminating a listener worker process mid-queue must respawn so queued & subsequent events still run and PendingEventCount returns to 0
        await vm.call('eval', `
          | b |
          b := JSObject document createElement: 'button'.
          b id: 'term-btn'.
          JSObject document body appendChild: b.
          Smalltalk at: #TermSem put: Semaphore new.
          Smalltalk at: #TermCount put: 0.
          Smalltalk at: #TermWorker put: nil.
          Smalltalk at: #TermL put: (b on: 'click' do: [ :ev |
            | c |
            c := (Smalltalk at: #TermCount) + 1.
            Smalltalk at: #TermCount put: c.
            c = 1 ifTrue: [
              Smalltalk at: #TermWorker put: Processor activeProcess.
              (Smalltalk at: #TermSem) wait ] ]).
          true
        `);
        const tb = mock.doc.getElementById('term-btn');
        for (let i = 0; i < 5; i++) tb.click();
        await new Promise(r => setTimeout(r, 120));
        await vm.call('eval', '(Smalltalk at: #TermWorker) terminate. true');
        await new Promise(r => setTimeout(r, 120));
        tb.click();
        await new Promise(r => setTimeout(r, 150));
        const termRes = await vm.call('eval', `
          | cnt pend |
          cnt := Smalltalk at: #TermCount.
          pend := WebJS classPool at: #PendingEventCount.
          (Smalltalk at: #TermL) remove.
          (JSObject document getElementById: 'term-btn') call: 'remove'.
          Smalltalk globals removeKey: #TermL ifAbsent: [ nil ].
          Smalltalk globals removeKey: #TermWorker ifAbsent: [ nil ].
          Smalltalk globals removeKey: #TermSem ifAbsent: [ nil ].
          { cnt. pend }
        `);
        assert.deepEqual(termRes, [6, 0], 'worker termination recovered queued & future events with zero PendingEventCount leak: ' + JSON.stringify(termRes));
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
            [ WebJS primitiveInvoke: #[1 1 0 0 0 0 0 0 0] meta: (Array new: 2). 'ok' ] on: WebJSUnavailableError do: [ :e | e class name asString ]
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
      let replOut1 = '';
      const vm1 = await PharoEmbed.start({
        image: img,
        files: [...libFiles, ...stFiles],
        createPharoVM,
        wasmModule,
        sliceMs: 6,
        yieldToFrame: false,
        bridge: { global: mock1.win },
        onOutput(fd, text) { if (fd === 1) replOut1 += text; },
        PharoVMDriver,
        PharoChannel,
        PharoCatalog,
      });
      let savedImg, savedChg;
      try {
        await vm1.whenOpen(60000);
        // Wait for REPL prompt so ClapSTFileEvaluator has finished reading web-repl.st before snapshot (Pharo 15)
        const tPrompt = Date.now();
        while (!/st> $/.test(replOut1) && Date.now() - tPrompt < 30000) {
          await new Promise(r => setTimeout(r, 20));
        }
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
        assert.ok(vmLim.bridge.droppedEventCount >= 20, 'droppedEventCount recorded: ' + vmLim.bridge.droppedEventCount);
        assert.equal(res[1], 0, 'zero handles leaked after flood: ' + res[1]);
        assert.equal(res[2], 'WebJSHandleError', 'handle limit raised WebJSHandleError');
        assert.equal(res[3], 0, 'zero handles leaked after exhaustion release: ' + res[3]);
      } finally {
        vmLim.dispose();
      }
    });

    // Finding 8 & 9: Backpressure under slow listener burst + auto-GC under event handle pressure (maxHandles 300)
    await check(tag + 'Round 1: slow-listener backpressure bounds handles & worker processes, and 75% auto-GC prevents event handle exhaustion', async () => {
      const mockBP = makeMockDOM();
      mockBP.win.makeObj = () => ({});
      const vmBP = await PharoEmbed.start({
        image: img,
        files: [...libFiles, ...stFiles],
        createPharoVM,
        wasmModule,
        sliceMs: 6,
        yieldToFrame: false,
        bridge: { global: mockBP.win, maxHandles: 300, maxEvents: 32 },
        PharoVMDriver,
        PharoChannel,
        PharoCatalog,
      });
      try {
        await vmBP.whenOpen(60000);
        // 1. Slow listener burst: 500 clicks with maxEvents=32 -> bounded handles and <= 1 worker process
        await vmBP.call('eval', `
          | b |
          b := JSObject document createElement: 'button'.
          b id: 'slow-bp'.
          JSObject document body appendChild: b.
          Smalltalk at: #SlowDone put: 0.
          Smalltalk at: #SlowBPL put: (b on: 'click' do: [ :ev |
            | t |
            t := Time millisecondClockValue.
            [ Time millisecondClockValue - t < 5 ] whileTrue.
            Smalltalk at: #SlowDone put: (Smalltalk at: #SlowDone) + 1 ]).
          true
        `);
        const slowBtn = mockBP.doc.getElementById('slow-bp');
        let peakHandles = 0;
        for (let k = 0; k < 10; k++) {
          for (let i = 0; i < 50; i++) slowBtn.click();
          await new Promise(r => setTimeout(r, 5));
          peakHandles = Math.max(peakHandles, vmBP.bridge.handleCount);
        }
        const bpInfo = await vmBP.call('eval', `
          | procs dropped |
          procs := (Process allInstances select: [ :p | p isTerminated not and: [ (p name ifNil: [ '' ]) beginsWith: 'WebJS event ' ] ]) size.
          dropped := WebJS droppedEventCount.
          (Smalltalk at: #SlowBPL) remove.
          (JSObject document getElementById: 'slow-bp') call: 'remove'.
          { procs. dropped. (WebJS stats at: 'droppedEvents') }
        `);
        assert.ok(peakHandles < 250, 'backpressure + auto-GC bounded peak handles (<250): ' + peakHandles);
        assert.ok(vmBP.bridge.queuedEventCount <= 32, 'JS queue bounded by maxEvents: ' + vmBP.bridge.queuedEventCount);
        assert.ok(bpInfo[0] <= 1, 'at most 1 serial worker process per listener: ' + bpInfo[0]);
        assert.ok(bpInfo[1] > 0 && bpInfo[1] === bpInfo[2], 'droppedEvents counted in OP_STATS: ' + JSON.stringify(bpInfo));

        // 2. 1500 fast events with maxHandles=300 and NO explicit GC -> auto-GC keeps handles below limit
        await vmBP.call('eval', `
          | b |
          b := JSObject document createElement: 'button'.
          b id: 'auto-gc-btn'.
          JSObject document body appendChild: b.
          Smalltalk at: #AutoGCCount put: 0.
          Smalltalk at: #AutoGCL put: (b on: 'click' do: [ :ev |
            ev at: 'type'.
            Smalltalk at: #AutoGCCount put: (Smalltalk at: #AutoGCCount) + 1 ]).
          true
        `);
        const gcBtn = mockBP.doc.getElementById('auto-gc-btn');
        for (let i = 0; i < 1500; i++) {
          gcBtn.click();
          if (i % 15 === 14) await new Promise(r => setTimeout(r, 4));
        }
        await new Promise(r => setTimeout(r, 300));
        const handlesAfter = vmBP.bridge.handleCount;
        const appCall = await vmBP.call('eval', `
          | t |
          t := (JSObject window call: 'makeObj') jsTypeOf.
          (Smalltalk at: #AutoGCL) remove.
          { Smalltalk at: #AutoGCCount. t }
        `);
        assert.ok(handlesAfter < 300, 'auto-GC prevented handle exhaustion (handlesAfter=' + handlesAfter + ')');
        assert.equal(appCall[1], 'object', 'app call succeeds after 1500 events with maxHandles=300: ' + JSON.stringify(appCall));
      } finally {
        vmBP.dispose();
      }
    });

    // Round 2, 3 & 4 Item 1 & 5: isolated child-process termination stress (n8c + 3x60 n8d KIND=arr + output error check) under bounded timeout
    await check(tag + 'Round 2/3/4: high-priority terminate (n8c) & 3x60 200-handle decode terminate (n8d KIND=arr, output checked) in isolated child process (<90s)', async () => {
      const args = [__filename, '--termination-stress', webDir];
      if (img.dir) args.push(img.dir);
      const child = spawnSync(process.execPath, args, {
        encoding: 'utf8',
        timeout: 90000,
        killSignal: 'SIGKILL',
      });
      if (child.error && child.error.code === 'ETIMEDOUT') {
        assert.fail('n8c / n8d KIND=arr timed out after 90s (possible VM freeze)');
      }
      assert.equal(child.status, 0, `n8c / n8d KIND=arr child exited ${child.status} (signal=${child.signal}): ${(child.stderr || child.stdout || '').slice(0, 800)}`);
    });

    // Round 2 regressions: throughput guard (ratio < 15), n2 (suspend), n3 (per-listener cap), n1 (GC storm), enc3b, n4 (order)
    await check(tag + 'Round 2: bridge throughput ratio guard (<15x), suspended caller (n2), per-listener non-starvation (n3), GC storm limit (n1), cumulative encode budget (enc3b) & callback order (n4)', async () => {
      const mockR2 = makeMockDOM();
      const big3MB = 'x'.repeat(3 * 1024 * 1024);
      mockR2.win.nestedRollback = () => Array.from({ length: 5 }, () => Array.from({ length: 1100 }, () => [big3MB, big3MB]));
      const vmR2 = await PharoEmbed.start({
        image: img,
        files: [...libFiles, ...stFiles],
        createPharoVM,
        wasmModule,
        sliceMs: 6,
        yieldToFrame: false,
        bridge: { global: mockR2.win, maxHandles: 400 },
        PharoVMDriver,
        PharoChannel,
        PharoCatalog,
      });
      try {
        await vmR2.whenOpen(60000);

        // 2. Item 2, Round 3 Item 7 & Round 4 Item 5: throughput guard bounded by ratio to plain Smalltalk loop (< 15)
        // Warm up once and take the minimum of 3 samples for BOTH plainUs and bridgeUs so a one-off
        // post-boot Morphic UI cycle or scavenge pause (e.g. on stock-batteries) never inflates ratio.
        const perf = await vmR2.call('eval', `
          | d t0 plainUs bridgeUs s |
          d := JSObject document.
          1 to: 1500 do: [ :i | d title ].
          Smalltalk garbageCollect.
          s := 0. 1 to: 100000 do: [ :i | s := s + (i bitAnd: 7) ].
          plainUs := ((1 to: 3) collect: [ :k |
            t0 := Time microsecondClockValue.
            s := 0.
            1 to: 500000 do: [ :i | s := s + (i bitAnd: 7) ].
            (Time microsecondClockValue - t0) max: 1 ]) min.
          bridgeUs := ((1 to: 3) collect: [ :k |
            t0 := Time microsecondClockValue.
            1 to: 5000 do: [ :i | d title ].
            (Time microsecondClockValue - t0) max: 1 ]) min.
          d release.
          { bridgeUs. plainUs. s }
        `, { timeoutMs: 30000 });
        const bridgeMs = perf[0] / 1000;
        const ratio = perf[0] / perf[1];
        console.log(`#   ${tag}bridge 5k title: ${bridgeMs.toFixed(1)} ms (plain 500k: ${(perf[1] / 1000).toFixed(1)} ms, ratio=${ratio.toFixed(2)})`);
        assert.ok(ratio < 15, '5k bridge/plain ratio stayed fast (<15): ratio=' + ratio.toFixed(2) + ' (' + bridgeMs.toFixed(1) + ' ms)');

        // 3. Item 3 (n2): suspending a bridge caller mid-loop must NEVER block other bridge callers
        const n2Res = await vmR2.call('eval', `
          | w blocked |
          w := JSObject window.
          blocked := 0.
          1 to: 15 do: [ :trial |
            | p other sem timedOut |
            p := [ [ true ] whileTrue: [ w at: 'innerWidth' ] ] newProcess.
            p priority: 40.
            p resume.
            (Delay forMilliseconds: 3 + trial) wait.
            p suspend.
            sem := Semaphore new.
            other := [ JSObject window at: 'innerWidth'. sem signal ] newProcess.
            other priority: 40.
            other resume.
            timedOut := sem waitTimeoutMilliseconds: 500.
            timedOut ifTrue: [ blocked := blocked + 1 ].
            other terminate.
            p terminate ].
          w release.
          blocked
        `, { timeoutMs: 30000 });
        assert.equal(n2Res, 0, 'suspended bridge caller blocked 0/15 other callers');

        // 4. Item 4 (n3): blocked listener A with 40 clicks must NOT starve listener B
        await vmR2.call('eval', `
          | doc a b |
          doc := JSObject document.
          a := doc createElement: 'button'. a id: 'n3-a'. doc body appendChild: a.
          b := doc createElement: 'button'. b id: 'n3-b'. doc body appendChild: b.
          Smalltalk at: #R2Gate put: Semaphore new.
          Smalltalk at: #R2ACount put: 0.
          Smalltalk at: #R2BCount put: 0.
          Smalltalk at: #R2LA put: (a on: 'click' do: [ :ev | (Smalltalk at: #R2Gate) wait. Smalltalk at: #R2ACount put: (Smalltalk at: #R2ACount) + 1 ]).
          Smalltalk at: #R2LB put: (b on: 'click' do: [ :ev | Smalltalk at: #R2BCount put: (Smalltalk at: #R2BCount) + 1. (Smalltalk at: #R2Gate) signal ]).
          true
        `);
        const btnA = mockR2.doc.getElementById('n3-a');
        const btnB = mockR2.doc.getElementById('n3-b');
        for (let i = 0; i < 40; i++) btnA.click();
        await new Promise(r => setTimeout(r, 150));
        btnB.click();
        await new Promise(r => setTimeout(r, 250));
        const n3Res = await vmR2.call('eval', `
          | b c |
          b := Smalltalk at: #R2BCount.
          c := Smalltalk at: #R2ACount.
          (Smalltalk at: #R2LA) remove.
          (Smalltalk at: #R2LA) terminateWorker.
          (Smalltalk at: #R2LB) remove.
          (JSObject document getElementById: 'n3-a') call: 'remove'.
          (JSObject document getElementById: 'n3-b') call: 'remove'.
          { b. c }
        `);
        assert.ok(n3Res[0] === 1 && n3Res[1] >= 1, 'listener B was delivered despite 40 blocked A clicks: ' + JSON.stringify(n3Res));

        // 5. Item 6 (n1): 92% live handles + 100 bridge calls must NOT cause a full-GC storm
        const n1Res = await vmR2.call('eval', `
          | doc w keep full0 t0 gcs elapsed |
          3 timesRepeat: [ Smalltalk garbageCollect. (Delay forMilliseconds: 30) wait ].
          doc := JSObject document. w := JSObject window.
          keep := (1 to: 368) collect: [ :i | doc createElement: 'span' ].
          Smalltalk garbageCollect. (Delay forMilliseconds: 50) wait.
          full0 := Smalltalk vm parameterAt: 7.
          t0 := Time millisecondClockValue.
          1 to: 100 do: [ :i | (w at: 'document') release ].
          (Delay forMilliseconds: 50) wait.
          gcs := (Smalltalk vm parameterAt: 7) - full0.
          elapsed := Time millisecondClockValue - t0.
          keep do: [ :k | k release ].
          doc release. w release.
          { gcs. elapsed }
        `, { timeoutMs: 30000 });
        assert.ok(n1Res[0] <= 1, '92% live handles triggered <= 1 full GC during 100 calls, got ' + JSON.stringify(n1Res));

        // 6. Item 7 (enc3b): cumulative encoder work budget bounds repeated rollback work
        const encT0 = Date.now();
        const encIsHandle = await vmR2.call('eval', `
          | r ok |
          r := JSObject window call: 'nestedRollback'.
          ok := r isKindOf: JSObject.
          ok ifTrue: [ r release ].
          ok
        `, { timeoutMs: 10000 });
        assert.equal(encIsHandle, true, 'nested rollback fell back to handle');
        assert.ok(Date.now() - encT0 < 1000, 'nested rollback bounded in ' + (Date.now() - encT0) + ' ms');

        // 7. Item 10 (n4): mousedown callback calling bridge does not yield to mouseup listener
        await vmR2.call('eval', `
          | doc el |
          doc := JSObject document.
          el := doc createElement: 'div'. el id: 'n4-el'. doc body appendChild: el.
          Smalltalk at: #R2Order put: OrderedCollection new.
          Smalltalk at: #R2O1 put: (el on: 'mousedown' do: [ :ev | (Smalltalk at: #R2Order) add: 'down-start'. ev at: 'type'. (Smalltalk at: #R2Order) add: 'down-end' ]).
          Smalltalk at: #R2O2 put: (el on: 'mouseup' do: [ :ev | (Smalltalk at: #R2Order) add: 'up' ]).
          true
        `);
        const n4El = mockR2.doc.getElementById('n4-el');
        n4El.dispatchEvent({ type: 'mousedown' });
        n4El.dispatchEvent({ type: 'mouseup' });
        await new Promise(r => setTimeout(r, 150));
        const n4Res = await vmR2.call('eval', `
          | log |
          log := (Smalltalk at: #R2Order) asArray.
          (Smalltalk at: #R2O1) remove. (Smalltalk at: #R2O2) remove.
          (JSObject document getElementById: 'n4-el') call: 'remove'.
          log
        `);
        assert.deepEqual(n4Res, ['down-start', 'down-end', 'up'], 'mousedown did not yield to mouseup on bridge call');
      } finally {
        vmR2.dispose();
      }
    });

    // Round 3 regressions: Item 2 (n14 target arg + scope), Item 3 (n16 sidefx + n13 gcburst), Item 4 (pending reply eviction + n12b), Item 5 (C #vm guard tamper resistance)
    await check(tag + 'Round 3: n14 target-arg listener GC, WebJS newScope, n16 pre-exec headroom (no duplicate side effects), n13 GC burst, pending reply eviction & C #vm guard tamper resistance', async () => {
      // 1. Item 2 (n14 with target argument + WebJS newScope)
      const mockN14 = makeMockDOM();
      const vmN14 = await PharoEmbed.start({
        image: img,
        files: [...libFiles, ...stFiles],
        createPharoVM,
        wasmModule,
        sliceMs: 6,
        yieldToFrame: false,
        bridge: { global: mockN14.win },
        PharoVMDriver,
        PharoChannel,
        PharoCatalog,
      });
      try {
        await vmN14.whenOpen(60000);
        await vmN14.call('eval', `
          | doc host |
          doc := JSObject document.
          host := doc createElement: 'div'. host id: 'n14-host'. doc body appendChild: host.
          1 to: 300 do: [ :i |
            | b |
            b := doc createElement: 'button'. b id: 'n14-b' , i printString. host appendChild: b.
            b on: 'click' do: [ :e :el | el textContent: 'clicked-' , (e at: 'type') ] ].
          true
        `);
        mockN14.doc.getElementById('n14-b7').click();
        await new Promise(r => setTimeout(r, 150));
        assert.equal(mockN14.doc.getElementById('n14-b7').textContent, 'clicked-click', 'n14 2nd target arg updated element without capturing it');
        await vmN14.call('eval', `(JSObject document getElementById: 'n14-host') call: 'remove'. true`);
        await vmN14.call('eval', `3 timesRepeat: [ Smalltalk garbageCollect. (Delay forMilliseconds: 30) wait ]. true`);
        if (typeof global.gc === 'function') {
          for (let i = 0; i < 4; i++) { global.gc(); await new Promise(r => setTimeout(r, 40)); }
          await new Promise(r => setTimeout(r, 200));
        }
        const n14Counts = await vmN14.call('eval', `
          (Delay forMilliseconds: 100) wait.
          { WebJS handleCount. WebJS listenerCount. (WebJS classPool at: #Listeners) size }
        `);
        assert.equal(n14Counts[0], 0, 'n14 target-arg: 0 leaked handles after remove + GC: ' + JSON.stringify(n14Counts));
        if (typeof global.gc === 'function') {
          assert.deepEqual(n14Counts, [0, 0, 0], 'n14 target-arg: [0, 0, 0] after remove + ST/JS GCs');
        }

        // WebJSListenerScope: deterministic cleanup of capturing listeners on scope release
        const scopeRes = await vmN14.call('eval', `
          | doc s b removed |
          doc := JSObject document.
          s := WebJS newScope.
          b := doc createElement: 'button'.
          s on: b event: 'click' do: [ :e | b textContent: 'x' ].
          s on: b event: 'dblclick' do: [ :e | b textContent: 'y' ].
          removed := s release.
          { removed. s size. WebJS listenerCount }
        `);
        assert.deepEqual(scopeRes, [2, 0, 0], 'WebJSListenerScope removed all listeners on release');
      } finally {
        vmN14.dispose();
      }

      // 2. Item 3a (n16-sidefx) & Round 6 Item B: object-returning calls on a full table execute ONCE
      // and stash via WebJSHandleOverflow (finishing after GC without re-executing when garbage exists,
      // or signaling WebJSHandleError with 1 side effect when truly full); spoofed BridgeError is NOT retried;
      // high-priority (45/50) callers still reclaim handles via sync GC retry.
      let sideEffects = 0;
      let spoofRuns = 0;
      const mockN16 = makeMockDOM();
      mockN16.win.addRow = () => { sideEffects++; return { row: sideEffects }; };
      mockN16.win.spoofFull = () => { spoofRuns++; throw { isBridgeError: true, name: 'WebJSHandleOverflow', message: '1:spoofed' }; };
      const vmN16 = await PharoEmbed.start({
        image: img,
        files: [...libFiles, ...stFiles],
        createPharoVM,
        wasmModule,
        sliceMs: 6,
        yieldToFrame: false,
        bridge: { global: mockN16.win, maxHandles: 50 },
        PharoVMDriver,
        PharoChannel,
        PharoCatalog,
      });
      try {
        await vmN16.whenOpen(60000);
        // Spoofed BridgeError must NOT be retried and must signal plain WebJSError
        const spoofErr = await vmN16.call('eval', `
          [ JSObject window call: 'spoofFull'. #ok ] on: Error do: [ :e | e class name asString ]
        `);
        assert.equal(spoofRuns, 1, 'spoofed isBridgeError ran JS side effect exactly once (not retried)');
        assert.equal(spoofErr, 'WebJSError', 'spoofed isBridgeError signaled WebJSError (not WebJSHandleError)');

        // High-priority callers (45 & 50) must still reclaim dead handles via FinalizerQueue drain + sync GC
        const hiPrioErrs = await vmN16.call('eval', `
          | doc res |
          doc := JSObject document.
          res := #(45 50) collect: [ :prio |
            | sem errs |
            sem := Semaphore new. errs := 0.
            [
              1 to: 150 do: [ :i |
                [ doc createElement: 'div' ] on: WebJSHandleError do: [ :e | errs := errs + 1. e return: nil ] ].
              sem signal
            ] forkAt: prio.
            sem wait.
            errs ].
          doc release.
          3 timesRepeat: [ Smalltalk garbageCollect. (Delay forMilliseconds: 30) wait ].
          res
        `, { timeoutMs: 30000 });
        assert.deepEqual(hiPrioErrs, [0, 0], 'high-priority (45/50) callers hit 0 handle errors under maxHandles=50: ' + JSON.stringify(hiPrioErrs));

        // Overflow with garbage handles: addRow runs ONCE, stashes, GCs, and returns the handle without re-executing
        const garRes = await vmN16.call('eval', `
          | w d row |
          w := JSObject window.
          d := JSObject document.
          48 timesRepeat: [ d createElement: 'p' ].
          row := w call: 'addRow'.
          d release. w release.
          row at: 'row'
        `, { timeoutMs: 30000 });
        assert.equal(garRes, 1, 'overflow with garbage handles returned row=1');
        assert.equal(sideEffects, 1, 'overflow with garbage handles ran addRow ONCE (not twice)');
        sideEffects = 0;
        await vmN16.call('eval', '3 timesRepeat: [ Smalltalk garbageCollect. (Delay forMilliseconds: 30) wait ]. true');

        const n16Res = await vmN16.call('eval', `
          | w keep errs |
          w := JSObject window. keep := OrderedCollection new. errs := 0.
          [ keep size < 60 ] whileTrue: [
            [ keep add: (w call: 'addRow') ]
              on: WebJSHandleError
              do: [ :e | errs := errs + 1. e return: nil ].
            errs > 0 ifTrue: [ ^ { keep size. errs } ] ].
          { keep size. errs }
        `, { timeoutMs: 30000 });
        assert.deepEqual(n16Res, [49, 1], 'n16 image got 49 rows + 1 WebJSHandleError');
        assert.equal(sideEffects, 50, 'n16 JS addRow() ran 49 ok + 1 failed = 50 times (side effect once, never retried)');
      } finally {
        vmN16.dispose();
      }

      // 3. Item 3b (n13-gcburst): 6000 x createElement with maxHandles 400 and 200 live -> 0 errors
      const mockN13 = makeMockDOM();
      const vmN13 = await PharoEmbed.start({
        image: img,
        files: [...libFiles, ...stFiles],
        createPharoVM,
        wasmModule,
        sliceMs: 6,
        yieldToFrame: false,
        bridge: { global: mockN13.win, maxHandles: 400 },
        PharoVMDriver,
        PharoChannel,
        PharoCatalog,
      });
      try {
        await vmN13.whenOpen(60000);
        const burstErrs = await vmN13.call('eval', `
          | doc errs keep |
          doc := JSObject document. errs := 0. keep := OrderedCollection new.
          1 to: 6000 do: [ :i |
            | e |
            e := [ doc createElement: 'span' ] on: WebJSHandleError do: [ :ex | errs := errs + 1. ex return: nil ].
            e ifNotNil: [ keep addLast: e. keep size > 200 ifTrue: [ keep removeFirst ] ] ].
          errs
        `, { timeoutMs: 60000 });
        assert.equal(burstErrs, 0, 'n13-gcburst (6000 allocs, maxHandles 400, 200 live) had 0 WebJSHandleErrors');
      } finally {
        vmN13.dispose();
      }

      // 4. Item 4 & 5: pending reply eviction + n12b suspended callers + C-owned #vm guard tamper resistance
      let vmGuardEffects = 0;
      const mockR3 = makeMockDOM();
      mockR3.win.mk = n => Array.from({ length: n }, (_, i) => ({ i }));
      mockR3.win.sideEffect = () => { vmGuardEffects++; return 'ran'; };
      const vmR3 = await PharoEmbed.start({
        image: img,
        files: [...libFiles, ...stFiles],
        createPharoVM,
        wasmModule,
        sliceMs: 6,
        yieldToFrame: false,
        bridge: { global: mockR3.win },
        PharoVMDriver,
        PharoChannel,
        PharoCatalog,
      });
      try {
        await vmR3.whenOpen(60000);
        // Item 5: #vm handler clearing WebChannel class vars or calling track/untrack primitives cannot bypass C guard
        await vmR3.call('eval', `
          WebChannel at: 'r3-tamper' mode: #fork origins: #(#vm) put: [ :a |
            | s mm r1 r2 r3 |
            WebChannel classPool at: #VMOriginProcesses put: #().
            r1 := [ JSObject window call: 'sideEffect' ] on: Error do: [ :e | e class name asString ].
            s := WriteStream on: ByteArray new.
            s nextPut: 5. WebJS writeUint32: WebJS currentEpoch on: s. WebJS writeUint32: 0 on: s.
            WebJS writeString: 'sideEffect' on: s. WebJS writeUint32: 0 on: s.
            mm := Array new: 2.
            r2 := [ WebJS primitiveInvoke: s contents meta: mm ] on: Error do: [ :e | e class name asString ].
            r3 := WebChannel primUntrackVMOrigin: Processor activeProcess.
            { r1. r2. r3 } ].
          true
        `);
        const tamperRes = await vmR3.call('r3-tamper', null, { origin: 'vm' });
        assert.deepEqual(tamperRes, ['WebJSSecurityError', 'WebJSSecurityError', false], 'C #vm guard resisted Smalltalk classPool tamper & untrack');
        assert.equal(vmGuardEffects, 0, 'zero JS side effects ran during #vm tamper attempt');

        // Item 5 edge cases: #now #vm call interrupted by WebChannel boot restart must NOT escape #vm tracking,
        // and #now #vm error / self-terminate must clean up VMOriginProcesses
        await vmR3.call('eval', `
          WebChannel at: 'r3-now-vm-slow' mode: #now origins: #(#vm) put: [ :a |
            (Delay forMilliseconds: 250) wait.
            Smalltalk at: #R3NowVMEscape put: ([ JSObject window call: 'sideEffect' ] on: Error do: [ :e | e class name asString ]).
            #done ].
          WebChannel at: 'r3-now-vm-err' mode: #now origins: #(#vm) put: [ :a | Error signal: 'boom' ].
          WebChannel at: 'r3-now-vm-term' mode: #now origins: #(#vm) put: [ :a | Processor activeProcess terminate ].
          [ (Delay forMilliseconds: 80) wait. WebChannel boot ] forkAt: 45.
          true
        `);
        const slowP = vmR3.call('r3-now-vm-slow', null, { origin: 'vm', timeoutMs: 5000 }).catch(e => e.name);
        await new Promise(r => setTimeout(r, 450));
        await slowP;
        assert.equal(vmGuardEffects, 0, '#now #vm call interrupted by dispatcher restart ran 0 JS side effects');
        const nowErr = await vmR3.call('r3-now-vm-err', null, { origin: 'vm' }).catch(e => e.name);
        const nowTerm = await vmR3.call('r3-now-vm-term', null, { origin: 'vm' }).catch(e => e.name);
        assert.equal(nowErr, 'Error');
        assert.equal(nowTerm, 'ProcessTerminated');
        const vmAfterNow = await vmR3.call('eval', '(WebChannel classPool at: #VMOriginProcesses) size');
        assert.equal(vmAfterNow, 0, 'VMOriginProcesses empty after #now #vm restart/error/terminate');

        // Item 1 edge case: terminating FinalizerRegistrar directly during handle minting leaks 0 handles and respawns
        const regKillRes = await vmR3.call('eval', `
          | w stop kills done |
          w := JSObject window.
          stop := false. kills := 0. done := Semaphore new.
          [
            1 to: 25 do: [ :i |
              | reg |
              (Delay forMilliseconds: 2) wait.
              reg := WebJS classPool at: #FinalizerRegistrar.
              reg ifNotNil: [ reg terminate. kills := kills + 1 ] ].
            stop := true. done signal
          ] forkAt: 50.
          [ stop ] whileFalse: [ w call: 'mk' with: 40 ].
          done wait.
          w release.
          4 timesRepeat: [ Smalltalk garbageCollect. (Delay forMilliseconds: 40) wait ].
          { kills. WebJS handleCount. (WebJS classPool at: #FinalizerRegistrar) isTerminated }
        `, { timeoutMs: 30000 });
        assert.equal(regKillRes[0], 25);
        assert.equal(regKillRes[1], 0, 'terminating FinalizerRegistrar 25x leaked 0 handles: ' + JSON.stringify(regKillRes));
        assert.equal(regKillRes[2], false, 'FinalizerRegistrar respawned cleanly');

        // Item 4: 1100 raw unclaimed invokes -> capped at 1024, oldest evicted, late copy fails cleanly, fresh call works
        const p1Res = await vmR3.call('eval', `
          | s firstTok mm ok lateErr fresh |
          ok := 0. firstTok := nil.
          1100 timesRepeat: [
            s := WriteStream on: ByteArray new.
            s nextPut: 5. WebJS writeUint32: WebJS currentEpoch on: s. WebJS writeUint32: 0 on: s.
            WebJS writeString: 'mk' on: s. WebJS writeUint32: 1 on: s. WebJS writeValue: 1 on: s depth: 0.
            mm := Array new: 2.
            WebJS primitiveInvoke: s contents meta: mm.
            firstTok ifNil: [ firstTok := mm at: 1 ].
            ok := ok + 1 ].
          lateErr := [ WebJS primitiveCopyReply: (ByteArray new: 32) token: firstTok. 'ok' ]
            on: WebJSHandleError do: [ :e | e messageText ].
          fresh := JSObject document title.
          { ok. lateErr. fresh }
        `, { timeoutMs: 30000 });
        assert.equal(p1Res[0], 1100);
        assert.ok(p1Res[1].includes('too many pending JS replies'), 'evicted reply copy error: ' + p1Res[1]);
        assert.equal(p1Res[2], 'Mock Page');
        assert.ok(vmR3.bridge.pendingReplyCount <= 1024, 'pending replies bounded <= 1024: ' + vmR3.bridge.pendingReplyCount);

        // Item 4 / FinalizerRegistrar (n12b): 150 suspended callers do not deadlock FinalizationRegistry or bridge
        const n12bRes = await vmR3.call('eval', `
          | w |
          w := JSObject window.
          1 to: 150 do: [ :trial |
            | p |
            p := [ [ true ] whileTrue: [ w call: 'mk' with: 20 ] ] newProcess.
            p priority: 40. p resume.
            (Delay forMilliseconds: 1) wait.
            p suspend ].
          JSObject window at: 'innerWidth'
        `, { timeoutMs: 30000 });
        assert.equal(n12bRes, 1024, 'n12b suspended callers left bridge & FinalizationRegistry alive');
      } finally {
        vmR3.dispose();
      }
    });

    // Round 4 regressions: Item 1 (fullprim + gcfreeze), Item 2 (C #vm fail-closed slots/stuck/snapshot),
    // Item 3 (suspended FinalizerRegistrar), Item 4b (1-arg lazy target), Item 6b (multi Array error) & Item 6c (scope prune)
    await check(tag + 'Round 4: fullprim & throttled gcfreeze, C #vm fail-closed (slots/stuck/snapshot), suspended FinalizerRegistrar, multi-handle Array error & scope prune', async () => {
      // 1. Item 1 (fullprim + gcfreeze): primitive reads/setters/keys succeed with 0 full GCs on a full table,
      //    and 20 failing calls in a catching loop throttle sync full GC (<= 1 full GC, bounded time).
      const mockR4 = makeMockDOM();
      let r4PingCount = 0;
      mockR4.win.ping = () => { r4PingCount++; return 'pong'; };
      const vmR4 = await PharoEmbed.start({
        image: img,
        files: [...libFiles, ...stFiles],
        createPharoVM,
        wasmModule,
        sliceMs: 6,
        yieldToFrame: false,
        bridge: { global: mockR4.win, maxHandles: 300 },
        PharoVMDriver,
        PharoChannel,
        PharoCatalog,
      });
      try {
        await vmR4.whenOpen(60000);
        const fullRes = await vmR4.call('eval', `
          | held stop d e g0 r1 r2 r3 r4 r5 r6 r7 g1 t0 errs gcLoop |
          held := OrderedCollection new. stop := false. d := JSObject document. held add: d.
          [ stop ] whileFalse: [ [ held add: (d createElement: 'div') ] on: WebJSHandleError do: [ :x | stop := true ] ].
          held removeFirst. e := held first.
          e setAttribute: 'id' with: 'el-0'.
          g0 := Smalltalk vm parameterAt: 7.
          r1 := e at: 'tagName'.
          e title: 'ok-title'.
          r2 := e at: 'title'.
          r3 := (e keys includes: 'tagName').
          r4 := [ e call: 'noSuchMethod' ] on: Error do: [ :x | x class name asString ].
          r5 := e call: 'getAttribute' with: 'id'.
          r6 := e hasChildNodes.
          r7 := JSObject global ping.
          g1 := (Smalltalk vm parameterAt: 7) - g0.
          errs := 0.
          g0 := Smalltalk vm parameterAt: 7.
          t0 := Time millisecondClockValue.
          20 timesRepeat: [ [ d createElement: 'p' ] on: WebJSHandleError do: [ :x | errs := errs + 1 ] ].
          gcLoop := (Smalltalk vm parameterAt: 7) - g0.
          { held size. r1. r2. r3. r4. r5. r6. r7. g1. errs. Time millisecondClockValue - t0. gcLoop }
        `, { timeoutMs: 30000 });
        assert.equal(fullRes[0], 299, 'filled 299 divs + document = 300: ' + JSON.stringify(fullRes));
        assert.equal(fullRes[1], 'DIV', 'fullprim OP_GET tagName returned DIV');
        assert.equal(fullRes[2], 'ok-title', 'fullprim DNU1 primitive setter + OP_GET succeeded');
        assert.equal(fullRes[3], true, 'fullprim OP_KEYS succeeded');
        assert.equal(fullRes[4], 'WebJSError', 'fullprim missing method raised WebJSError (TypeError), not WebJSHandleError');
        assert.equal(fullRes[5], 'el-0', 'Item B: fullprim string-returning call getAttribute succeeded');
        assert.equal(fullRes[6], false, 'Item B: fullprim boolean-returning unary call hasChildNodes succeeded');
        assert.equal(fullRes[7], 'pong', 'Item B: fullprim global unary call ping succeeded');
        assert.equal(r4PingCount, 1, 'Item B: fullprim ping side effect ran once');
        assert.equal(fullRes[8], 0, 'fullprim ran 0 full GCs: ' + JSON.stringify(fullRes));
        assert.equal(fullRes[9], 20, 'gcfreeze caught 20 WebJSHandleErrors');
        assert.ok(fullRes[10] < 500, 'gcfreeze 20 failing calls stayed fast (<500 ms): ' + fullRes[10] + ' ms');
        assert.ok(fullRes[11] <= 1, 'gcfreeze throttled synchronous full GCs (<=1): ' + fullRes[11]);

        // Item 6c: WebJSListenerScope prunes listeners removed one by one on add:
        const pruneRes = await vmR4.call('eval', `
          | doc s b |
          doc := JSObject document.
          s := WebJS newScope.
          b := doc createElement: 'button'.
          1 to: 100 do: [ :i |
            | l |
            l := s on: b event: 'click' do: [ :ev | ].
            l remove ].
          s on: b event: 'click' do: [ :ev | ].
          { s size. (s instVarNamed: #listeners) size. s release }
        `);
        assert.deepEqual(pruneRes, [1, 1, 1], 'WebJSListenerScope pruned removed listeners on add: ' + JSON.stringify(pruneRes));
      } finally {
        vmR4.dispose();
      }

      // 2. Item 3 (suspended FinalizerRegistrar) + Item 4b (1-arg lazy target)
      const mockReg = makeMockDOM();
      const vmReg = await PharoEmbed.start({
        image: img,
        files: [...libFiles, ...stFiles],
        createPharoVM,
        wasmModule,
        sliceMs: 6,
        yieldToFrame: false,
        bridge: { global: mockReg.win, maxHandles: 500 },
        PharoVMDriver,
        PharoChannel,
        PharoCatalog,
      });
      try {
        await vmReg.whenOpen(60000);
        const regRes = await vmReg.call('eval', `
          | ok err b |
          (WebJS classPool at: #FinalizerRegistrar) suspend.
          ok := 0. err := 0.
          1500 timesRepeat: [ [ JSObject document createElement: 'p'. ok := ok + 1 ] on: Error do: [ :e | err := err + 1 ] ].
          b := JSObject document createElement: 'button'. b id: 'r4-sb'. JSObject document body appendChild: b.
          Smalltalk at: #R4SB put: b. Smalltalk at: #R4Hits put: 0. Smalltalk at: #R4LazyId put: nil.
          b on: 'click' do: [ :ev |
            Smalltalk at: #R4Hits put: (Smalltalk at: #R4Hits) + 1.
            (Smalltalk at: #R4LazyId) ifNil: [ Smalltalk at: #R4LazyId put: ((ev at: 'currentTarget') at: 'id') ] ].
          { ok. err }
        `, { timeoutMs: 60000 });
        assert.deepEqual(regRes, [1500, 0], 'suspended FinalizerRegistrar registered 1500 allocs inline with 0 errors');
        const sb = mockReg.doc.getElementById('r4-sb');
        for (let i = 0; i < 600; i++) {
          sb.click();
          if (i % 20 === 19) await new Promise(r => setTimeout(r, 4));
        }
        const t0 = Date.now();
        while (Date.now() - t0 < 5000) {
          if (await vmReg.call('eval', 'Smalltalk at: #R4Hits') >= 600) break;
          await new Promise(r => setTimeout(r, 30));
        }
        const evAfter = await vmReg.call('eval', `
          3 timesRepeat: [ Smalltalk garbageCollect. (Delay forMilliseconds: 40) wait ].
          { Smalltalk at: #R4Hits. Smalltalk at: #R4LazyId. WebJS handleCount }
        `);
        assert.ok(evAfter[0] >= 580, 'suspended FinalizerRegistrar delivered clicks without stall: ' + JSON.stringify(evAfter));
        assert.equal(evAfter[1], 'r4-sb', '1-arg listener still read lazy currentTarget snapshot: ' + JSON.stringify(evAfter));
        assert.ok(vmReg.bridge.droppedEventCount <= 20, 'minimal/zero dropped clicks with suspended FinalizerRegistrar: ' + vmReg.bridge.droppedEventCount);
        assert.ok(evAfter[2] < 50, 'handles freed cleanly while FinalizerRegistrar was suspended: ' + evAfter[2]);

        // Suspended FinalizerFlusher (both pre-suspend and mid-batch suspend) must not strand <64 handles
        const flusherRes = await vmReg.call('eval', `
          | q1 h1 q2 h2 |
          (WebJS classPool at: #FinalizerRegistrar) resume.
          (WebJS classPool at: #FinalizerSemaphore) signal.
          (Smalltalk at: #R4SB) removeAllListeners; release.
          Smalltalk at: #R4SB put: nil.
          (Delay forMilliseconds: 50) wait.
          3 timesRepeat: [ Smalltalk garbageCollect. (Delay forMilliseconds: 30) wait ].
          (WebJS classPool at: #FinalizerFlusher) suspend.
          25 timesRepeat: [ JSObject document createElement: 'p' ].
          (Delay forMilliseconds: 50) wait.
          3 timesRepeat: [ Smalltalk garbageCollect. (Delay forMilliseconds: 30) wait ].
          q1 := (WebJS classPool at: #FinalizerQueue) size.
          h1 := WebJS handleCount.
          (WebJS classPool at: #FinalizerFlusher) resume.
          (WebJS classPool at: #FinalizerFlushSemaphore) signal.
          (Delay forMilliseconds: 50) wait.
          JSObject document createElement: 'p'.
          (WebJS classPool at: #FinalizerFlusher) suspend.
          20 timesRepeat: [ JSObject document createElement: 'p' ].
          (Delay forMilliseconds: 50) wait.
          3 timesRepeat: [ Smalltalk garbageCollect. (Delay forMilliseconds: 30) wait ].
          q2 := (WebJS classPool at: #FinalizerQueue) size.
          h2 := WebJS handleCount.
          (WebJS classPool at: #FinalizerFlusher) resume.
          { q1. h1. q2. h2 }
        `);
        assert.deepEqual(flusherRes, [0, 0, 0, 0], 'suspended FinalizerFlusher (pre & mid-batch) stranded 0 handles: ' + JSON.stringify(flusherRes));
      } finally {
        vmReg.dispose();
      }

      // 3. Item 6b (multi): Array reply overflowing maxHandles signals WebJSHandleError, not silent JSObject
      const mockMulti = makeMockDOM();
      let multiRuns = 0;
      mockMulti.win.addRows = n => { multiRuns++; return Array.from({ length: n }, (_, i) => ({ i })); };
      const vmMulti = await PharoEmbed.start({
        image: img,
        files: [...libFiles, ...stFiles],
        createPharoVM,
        wasmModule,
        sliceMs: 6,
        yieldToFrame: false,
        bridge: { global: mockMulti.win, maxHandles: 50 },
        PharoVMDriver,
        PharoChannel,
        PharoCatalog,
      });
      try {
        await vmMulti.whenOpen(60000);
        const mRes = await vmMulti.call('eval', `
          | w d held err h0 h1 |
          w := JSObject window.
          d := JSObject document.
          held := (1 to: 45) collect: [ :i | d createElement: 'p' ].
          d release.
          Smalltalk garbageCollect. (Delay forMilliseconds: 30) wait.
          h0 := WebJS handleCount.
          err := [ (w call: 'addRows' with: 10) size. 'ok' ] on: WebJSHandleError do: [ :e | e class name asString ].
          h1 := WebJS handleCount.
          { err. h0. h1 }
        `);
        assert.equal(mRes[0], 'WebJSHandleError', 'Array overflowing maxHandles raised WebJSHandleError: ' + JSON.stringify(mRes));
        assert.equal(mRes[1], mRes[2], 'partial Array handles rolled back with 0 leaks: ' + JSON.stringify(mRes));
        assert.equal(multiRuns, 1, 'addRows ran once (not retried on overflow)');
      } finally {
        vmMulti.dispose();
      }

      // 4. Item 2 (C #vm fail-closed): >512 concurrent #vm calls, 270 stuck cancel terminators, and #vm snapshot+reload
      const mockSec = makeMockDOM();
      let secEffects = 0;
      mockSec.win.sideEffect = () => { secEffects++; return 'ran'; };
      const vmSec = await PharoEmbed.start({
        image: img,
        files: [...libFiles, ...stFiles],
        createPharoVM,
        wasmModule,
        sliceMs: 6,
        yieldToFrame: false,
        bridge: { global: mockSec.win },
        PharoVMDriver,
        PharoChannel,
        PharoCatalog,
      });
      const rawInvokeExpr = `([ | s mm | s := WriteStream on: ByteArray new.
        s nextPut: 5. WebJS writeUint32: WebJS currentEpoch on: s. WebJS writeUint32: 0 on: s.
        WebJS writeString: 'sideEffect' on: s. WebJS writeUint32: 0 on: s.
        mm := Array new: 2. WebJS primitiveInvoke: s contents meta: mm. 'RAN' ]
        on: Error do: [ :e | e class name asString ])`;
      let snapSaved = null;
      try {
        await vmSec.whenOpen(60000);
        await vmSec.call('eval', `
          WebChannel maxRunning: 1000.
          Smalltalk at: #R4Gate put: Semaphore new.
          Smalltalk at: #R4Gate2 put: Semaphore new.
          WebChannel at: 'r4-blk' mode: #fork origins: #(#vm) put: [ :a | (Smalltalk at: #R4Gate) wait. ${rawInvokeExpr} ].
          WebChannel at: 'r4-stuck' mode: #fork origins: #(#vm) put: [ :a | [ Semaphore new wait ] ensure: [ (Smalltalk at: #R4Gate2) wait ] ].
          WebChannel at: 'r4-raw' mode: #fork origins: #(#vm) put: [ :a | ${rawInvokeExpr} ].
          WebChannel at: 'r4-snap' mode: #fork origins: #(#vm) put: [ :a |
            | r |
            r := Smalltalk snapshot: true andQuit: false.
            (Delay forMilliseconds: 20) wait.
            ${rawInvokeExpr} ].
          true
        `);
        // 4a. slots: 530 concurrent #vm calls -> excess refused with BusyError, 0 JS side effects
        const slotCalls = [];
        for (let i = 0; i < 530; i++) {
          slotCalls.push(vmSec.call('r4-blk', i, { origin: 'vm', timeoutMs: 60000 }).catch(e => 'REJECT:' + e.name));
        }
        for (let i = 0; i < 60; i++) {
          await new Promise(r => setTimeout(r, 100));
          const n = await vmSec.call('eval', '(WebChannel classPool at: #VMOriginProcesses) size');
          if (n >= 480) break;
        }
        await vmSec.call('eval', '530 timesRepeat: [ (Smalltalk at: #R4Gate) signal ]. true');
        const slotRes = await Promise.all(slotCalls);
        const busyCount = slotRes.filter(x => x === 'REJECT:BusyError').length;
        const secCount = slotRes.filter(x => x === 'WebJSSecurityError').length;
        assert.ok(busyCount >= 18 && secCount + busyCount === 530, `slots fail-closed: sec=${secCount} busy=${busyCount}`);
        assert.equal(secEffects, 0, '530 concurrent #vm raw calls ran 0 JS side effects');

        // 4a-bis. cancelling all maxVMCallSlots (480) concurrent #vm calls must drain cleanly (no terminator slot deadlock)
        await vmSec.call('eval', 'Smalltalk at: #R4Gate put: Semaphore new. true');
        const maxCancelCalls = [];
        for (let i = 0; i < 480; i++) {
          maxCancelCalls.push(vmSec.call('r4-blk', i, { origin: 'vm', timeoutMs: 800 }).catch(e => e.name));
        }
        await Promise.all(maxCancelCalls);
        await new Promise(r => setTimeout(r, 500));
        const afterMaxCancel = await vmSec.call('eval', `
          { (WebChannel classPool at: #VMOriginProcesses) size.
            ((WebChannel classPool at: #PendingTerminations) ifNil: [ #() ]) size }
        `);
        assert.deepEqual(afterMaxCancel, [0, 0], 'cancelling all 480 concurrent #vm calls drained without deadlock: ' + JSON.stringify(afterMaxCancel));
        const afterCancelRaw = await vmSec.call('r4-raw', 0, { origin: 'vm' }).catch(e => 'REJECT:' + e.name);
        assert.equal(afterCancelRaw, 'WebJSSecurityError', 'fresh #vm call works (not BusyError deadlock) after cancelling 480 calls');
        assert.equal(secEffects, 0, 'fresh #vm raw call still blocked with 0 JS side effects');

        // 4b. stuck: 270 cancelled stuck #vm calls -> terminators bounded (<=32), fresh #vm calls run 0 JS side effects
        for (let k = 0; k < 270; k += 50) {
          const batch = [];
          for (let i = k; i < Math.min(270, k + 50); i++) {
            batch.push(vmSec.call('r4-stuck', i, { origin: 'vm', timeoutMs: 150 }).catch(e => e.name));
          }
          await Promise.all(batch);
        }
        await new Promise(r => setTimeout(r, 250));
        const stuckInfo = await vmSec.call('eval', `
          { (WebChannel classPool at: #VMOriginProcesses) size.
            (Process allInstances select: [ :p | p name = 'WebChannel cancel' and: [ p isTerminated not ] ]) size }
        `);
        assert.ok(stuckInfo[1] <= 32, 'cancel terminators bounded <= 32: ' + JSON.stringify(stuckInfo));
        for (let i = 0; i < 5; i++) {
          const r = await vmSec.call('r4-raw', i, { origin: 'vm' }).catch(e => 'REJECT:' + e.name);
          assert.ok(r === 'WebJSSecurityError' || r === 'REJECT:BusyError', 'fresh #vm call blocked: ' + r);
        }
        assert.equal(secEffects, 0, 'fresh #vm raw calls after 270 stuck calls ran 0 JS side effects');

        // 4b-bis. GC-collected stuck #page terminators must drain PendingTerminations without stranding
        await vmSec.call('eval', '600 timesRepeat: [ (Smalltalk at: #R4Gate2) signal ]. true');
        await new Promise(r => setTimeout(r, 250));
        await vmSec.call('eval', `
          Smalltalk at: #R4PageCleanRan put: 0.
          Smalltalk at: #R4PageHangSem put: Semaphore new.
          WebChannel at: 'r4-page-hang' mode: #fork origins: #(#page) put: [ :a | [ Semaphore new wait ] ensure: [ (Smalltalk at: #R4PageHangSem) wait ] ].
          WebChannel at: 'r4-page-clean' mode: #fork origins: #(#page) put: [ :a | [ Semaphore new wait ] ensure: [ Smalltalk at: #R4PageCleanRan put: (Smalltalk at: #R4PageCleanRan) + 1 ] ].
          true
        `);
        const pHangs = [];
        for (let i = 0; i < 32; i++) pHangs.push(vmSec.call('r4-page-hang', i, { timeoutMs: 120 }).catch(e => e.name));
        await Promise.all(pHangs);
        await new Promise(r => setTimeout(r, 120));
        const pCleans = [];
        for (let i = 0; i < 5; i++) pCleans.push(vmSec.call('r4-page-clean', i, { timeoutMs: 120 }).catch(e => e.name));
        await Promise.all(pCleans);
        await new Promise(r => setTimeout(r, 120));
        await vmSec.call('eval', 'Smalltalk at: #R4PageHangSem put: nil. 4 timesRepeat: [ Smalltalk garbageCollect. (Delay forMilliseconds: 40) wait ]. true');
        await new Promise(r => setTimeout(r, 250));
        const afterPageGC = await vmSec.call('eval', `
          { WebChannel liveTerminatorCount.
            ((WebChannel classPool at: #PendingTerminations) ifNil: [ #() ]) size.
            Smalltalk at: #R4PageCleanRan }
        `);
        assert.deepEqual(afterPageGC, [0, 0, 5], 'GC-freed terminators drained PendingTerminations cleanly: ' + JSON.stringify(afterPageGC));

        // 4c. snapshot: #vm #fork saves image -> reload -> 0 JS side effects from resumed #vm process
        const imgPath = await vmSec.call('eval', 'Smalltalk imagePath');
        const snapAns = await vmSec.call('r4-snap', null, { origin: 'vm', timeoutMs: 60000 }).catch(e => 'REJECT:' + e.name);
        assert.equal(secEffects, 0, 'snapshot session 1 ran 0 JS side effects (ans=' + snapAns + ')');
        snapSaved = {
          image: vmSec.FS.readFile(imgPath),
          changes: vmSec.FS.readFile(imgPath.replace(/\.image$/, '.changes')),
        };
      } finally {
        vmSec.dispose();
      }
      const mockSec2 = makeMockDOM();
      let secEffects2 = 0;
      mockSec2.win.sideEffect = () => { secEffects2++; return 'ran'; };
      const vmSec2 = await PharoEmbed.start({
        image: Object.assign({}, img, snapSaved),
        files: [...libFiles, ...stFiles],
        createPharoVM,
        wasmModule,
        sliceMs: 6,
        yieldToFrame: false,
        bridge: { global: mockSec2.win },
        PharoVMDriver,
        PharoChannel,
        PharoCatalog,
      });
      try {
        await vmSec2.whenOpen(60000);
        await new Promise(r => setTimeout(r, 500));
        assert.equal(await vmSec2.call('eval', '3 + 4'), 7, 'reloaded snapshot VM alive');
        assert.equal(secEffects2, 0, 'reloaded #vm snapshot ran 0 JS side effects');
      } finally {
        vmSec2.dispose();
      }
    });

    // Round 6 regressions: Item A2 (unary DNU calls 0-arg functions, gets non-functions, at: for functions/constructors,
    // getters returning functions, class constructor TypeError, unary throw error message), Item C (OLDARR burst recovery
    // after full table), and Item A1 (stale-stamp reload + pre-compiled world image stamp skip & worker refusal)
    await check(tag + 'Round 6: unary DNU 0-arg calls (DOM + plain + built-ins + getters + error msg + at:), OLDARR burst recovery & A1 stamp/stale reload', async () => {
      // 1. Item A2: unary DNU
      const mockA2 = makeMockDOM();
      let getterCalls = 0;
      let clickedCount = 0;
      mockA2.win.plainObj = {
        label: 'plain',
        n: 10,
        inc() { return ++this.n; },
        get dynFn() { getterCalls++; return function () { return this.label + '#' + getterCalls; }; },
        handler() { return 'from-handler'; },
        invokeCb(fn) { return typeof fn === 'function' ? 'cb:' + fn() : 'not-fn'; },
        explode() { throw new RangeError('unary-explode-msg'); },
        valHolder: { value() { return 'fn-prop-val'; } },
      };
      const vmA2 = await PharoEmbed.start({
        image: img,
        files: [...libFiles, ...stFiles],
        createPharoVM,
        wasmModule,
        sliceMs: 6,
        yieldToFrame: false,
        bridge: { global: mockA2.win },
        PharoVMDriver,
        PharoChannel,
        PharoCatalog,
      });
      try {
        await vmA2.whenOpen(60000);
        const a2Res = await vmA2.call('eval', `
          | doc el obj arrH dt dateMs nowMs rnd fn cbRes ctr clsErr boomErr valFn incUnary callStill pr prThen |
          doc := JSObject document.
          el := doc createElement: 'button'.
          el id: 'u-btn'.
          el at: 'className' put: 'btn-primary'.
          el textContent: 'Tap'.
          doc body appendChild: el.
          Smalltalk at: #UClicks put: 0.
          el on: 'click' do: [ :ev | Smalltalk at: #UClicks put: (Smalltalk at: #UClicks) + 1 ].
          el focus.
          el click.
          obj := JSObject global at: 'plainObj'.
          arrH := (JSObject global at: 'Array') newWithArguments: #(10 20 30).
          dt := (JSObject global at: 'Date') newWithArguments: #(1700000000000).
          dateMs := dt getTime.
          nowMs := (JSObject global at: 'Date') now.
          rnd := (JSObject global at: 'Math') random.
          pr := (JSObject global at: 'Promise') resolve: 42.
          prThen := pr then.
          fn := obj at: 'handler'.
          cbRes := obj invokeCb: fn.
          ctr := (JSObject global at: 'Counter') newWithArguments: #(7).
          ctr add: 3.
          clsErr := [ JSObject global Counter ] on: WebJSError do: [ :e | { e jsName. e messageText } ].
          boomErr := [ obj explode ] on: WebJSError do: [ :e | { e jsName. e messageText } ].
          valFn := (obj at: 'valHolder') value.
          incUnary := obj inc.
          callStill := obj call: 'inc'.
          {
            doc title.
            el textContent.
            el focused.
            el hasChildNodes.
            obj label.
            incUnary.
            obj dynFn.
            arrH pop.
            dateMs.
            nowMs > 1700000000000.
            rnd isFloat and: [ rnd >= 0.0 and: [ rnd < 1.0 ] ].
            fn jsTypeOf.
            fn jsCall.
            cbRes.
            ctr at: 'n'.
            clsErr first.
            boomErr first.
            (boomErr second includesSubstring: 'unary-explode-msg').
            valFn.
            callStill.
            (prThen isInstanceOf: (JSObject global at: 'Promise')).
            el at: 'className'
          }
        `);
        assert.deepEqual(a2Res, [
          'Mock Page', 'Tap', true, false,
          'plain', 11, 'plain#1',
          30, 1700000000000, true, true,
          'function', 'from-handler', 'cb:from-handler',
          10, 'TypeError', 'RangeError', true, 'fn-prop-val', 12,
          true, 'btn-primary',
        ], 'A2 unary DNU results: ' + JSON.stringify(a2Res));
        assert.equal(getterCalls, 1, 'getter returning function was invoked once by unary DNU');
        // DOM el remove via unary DNU (remove is not on Object in Pharo 12/15)
        assert.ok(mockA2.doc.getElementById('u-btn') !== null, 'u-btn attached before el remove');
        await vmA2.call('eval', "(JSObject document getElementById: 'u-btn') remove. true");
        assert.equal(mockA2.doc.getElementById('u-btn'), null, 'el remove removed DOM element via unary DNU');
        // Verify click event dispatched by el click delivered to Smalltalk
        await new Promise(r => setTimeout(r, 80));
        clickedCount = await vmA2.call('eval', 'Smalltalk at: #UClicks ifAbsent: [ 0 ]');
        assert.equal(clickedCount, 1, 'el click triggered DOM click event via unary DNU');
      } finally {
        vmA2.dispose();
      }

      // 2. Item C (OLDARR=1 burst recovery): full table with probes does not escalate backoff past 1 s,
      //    and dropping old-space handles recovers with 0/600 errors in a 600-element burst.
      const mockC = makeMockDOM();
      const vmC = await PharoEmbed.start({
        image: img,
        files: [...libFiles, ...stFiles],
        createPharoVM,
        wasmModule,
        sliceMs: 6,
        yieldToFrame: false,
        bridge: { global: mockC.win, maxHandles: 300 },
        PharoVMDriver,
        PharoChannel,
        PharoCatalog,
      });
      try {
        await vmC.whenOpen(60000);
        const burstRes = await vmC.call('eval', `
          | arr n stop errs e2 backoff d |
          arr := Array new: 200000. n := 0. stop := false. d := JSObject document.
          [ stop ] whileFalse: [ [ arr at: n + 1 put: (d createElement: 'div'). n := n + 1 ] on: WebJSHandleError do: [ :x | stop := true ] ].
          errs := 0.
          3 timesRepeat: [
            [ d createElement: 'p' ] on: WebJSHandleError do: [ :x | errs := errs + 1 ].
            (Delay forMilliseconds: 1100) wait ].
          backoff := WebJS classPool at: #SyncFullGCBackoffMs.
          arr := nil.
          Smalltalk garbageCollectMost.
          e2 := 0.
          600 timesRepeat: [ [ d createElement: 'p' ] on: WebJSHandleError do: [ :x | e2 := e2 + 1 ] ].
          { n. errs. backoff. e2 }
        `, { timeoutMs: 60000 });
        assert.equal(burstRes[0], 299, 'OLDARR filled 299 handles: ' + JSON.stringify(burstRes));
        assert.equal(burstRes[1], 3, '3 probes failed while live');
        assert.ok(burstRes[2] <= 1000, 'sync full GC backoff capped <= 1000 ms: ' + burstRes[2]);
        assert.equal(burstRes[3], 0, 'Item C: 600-element burst after dropping old-space handles had 0 errors: ' + JSON.stringify(burstRes));
      } finally {
        vmC.dispose();
      }

      // 3. Item A1 (stale stamp reloads BEFORE whenOpen() resolves, with zero polling;
      //    pre-compiled world image skips file-in & refuses without bridge)
      const webJsFile = stFiles.find(f => f.path === '/pharo/st/web-js.st');
      const staleFiles = stFiles.map(f => {
        if (f.path !== '/pharo/st/web-js.st') return f;
        const marker = new TextEncoder().encode(
          "\n!JSObject methodsFor: 'testing'!\nround6StaleMethod\n\t^ 'reloaded-ok'! !\nSmalltalk at: #WebJSStaleReloadMarker put: true!\n"
        );
        const combined = new Uint8Array(f.data.length + marker.length);
        combined.set(f.data, 0);
        combined.set(marker, f.data.length);
        return { path: f.path, data: combined };
      });
      const mockA1 = makeMockDOM();
      const vmStale = await PharoEmbed.start({
        image: img,
        files: [...libFiles, ...staleFiles],
        createPharoVM,
        wasmModule,
        sliceMs: 6,
        yieldToFrame: false,
        bridge: { global: mockA1.win },
        PharoVMDriver,
        PharoChannel,
        PharoCatalog,
      });
      try {
        await vmStale.whenOpen(60000);
        // Must be completely reloaded and stamped immediately when whenOpen() resolves (no race / no polling)
        const staleImmediate = await vmStale.call('eval', `
          {
            Smalltalk at: #WebJSStaleReloadMarker ifAbsent: [ false ].
            JSObject global round6StaleMethod.
            WebJS isStamped: (WebJS bytesOfFile: '/pharo/st/web-js.st')
          }
        `);
        assert.deepEqual(staleImmediate, [true, 'reloaded-ok', true],
          'Item A1: stale stamp finished reloading and stamping BEFORE whenOpen() resolved: ' + JSON.stringify(staleImmediate));
        // Round 7 item 2: WebJS>>#load: on an unreadable path reports the error and still boots the in-image bridge
        const unreadableLoad = await vmStale.call('eval', `
          | loaded |
          WebJS close.
          loaded := WebJS load: '/pharo/st/does-not-exist-web-js.st'.
          { loaded. WebJS isAvailable. JSObject document title }
        `);
        assert.deepEqual(unreadableLoad, [true, true, 'Mock Page'],
          'Round 7: unreadable WebJS>>#load: still boots in-image bridge: ' + JSON.stringify(unreadableLoad));
      } finally {
        vmStale.dispose();
      }

      // On the pre-compiled webDir world image, verify broken/unreadable reload fallback, worker refusal & stamp skip
      if (img.isWebDir && manifest.world) {
        // Round 7 item 2: a failing stale-stamp reload (broken chunk appended to served web-js.st)
        // must report the failure on onDiag AND still boot the pre-compiled WebJS so whenOpen() resolves promptly.
        const brokenFiles = stFiles.map(f => {
          if (f.path !== '/pharo/st/web-js.st') return f;
          const broken = new TextEncoder().encode("\n!JSObject methodsFor: 'broken'!\nbrokenChunk\n\t^ 1 + !\n");
          const combined = new Uint8Array(f.data.length + broken.length);
          combined.set(f.data, 0);
          combined.set(broken, f.data.length);
          return { path: f.path, data: combined };
        });
        const brokenDiags = [];
        const vmBroken = await PharoEmbed.start({
          image: img,
          files: [...libFiles, ...brokenFiles],
          createPharoVM,
          wasmModule,
          sliceMs: 6,
          yieldToFrame: false,
          bridge: { global: makeMockDOM().win },
          onDiag(line) { brokenDiags.push(String(line)); },
          PharoVMDriver,
          PharoChannel,
          PharoCatalog,
        });
        try {
          await vmBroken.whenOpen(15000);
          const brokenRes = await vmBroken.call('eval', `
            {
              WebJS isAvailable.
              JSObject document title.
              (WebJS isStamped: (WebJS bytesOfFile: '/pharo/st/web-js.st'))
            }
          `);
          assert.deepEqual(brokenRes, [true, 'Mock Page', false],
            'Round 7: broken stale-stamp reload still boots pre-compiled bridge without updating stamp: ' + JSON.stringify(brokenRes));
          assert.ok(brokenDiags.some(l => l.includes('WebJS: the JS bridge was not loaded:')),
            'Round 7: broken stale-stamp reload reported on onDiag: ' + JSON.stringify(brokenDiags));
        } finally {
          vmBroken.dispose();
        }

        // Round 7 item 2 (chunk-1 failure): a served web-js.st that fails on its very first chunk
        // (zero redefinitions executed) must also report on onDiag and boot the untouched pre-compiled WebJS.
        const chunk1Files = stFiles.map(f =>
          f.path === '/pharo/st/web-js.st'
            ? { path: f.path, data: new TextEncoder().encode("1 + !\n") }
            : f
        );
        const chunk1Diags = [];
        const vmChunk1 = await PharoEmbed.start({
          image: img,
          files: [...libFiles, ...chunk1Files],
          createPharoVM,
          wasmModule,
          sliceMs: 6,
          yieldToFrame: false,
          bridge: { global: makeMockDOM().win },
          onDiag(line) { chunk1Diags.push(String(line)); },
          PharoVMDriver,
          PharoChannel,
          PharoCatalog,
        });
        try {
          await vmChunk1.whenOpen(15000);
          const chunk1Res = await vmChunk1.call('eval', `
            {
              WebJS isAvailable.
              JSObject document title.
              (WebJS isStamped: (WebJS bytesOfFile: '/pharo/st/web-js.st'))
            }
          `);
          assert.deepEqual(chunk1Res, [true, 'Mock Page', false],
            'Round 7: chunk-1 broken reload still boots untouched pre-compiled bridge: ' + JSON.stringify(chunk1Res));
          assert.ok(chunk1Diags.some(l => l.includes('WebJS: the JS bridge was not loaded:')),
            'Round 7: chunk-1 broken reload reported on onDiag: ' + JSON.stringify(chunk1Diags));
        } finally {
          vmChunk1.dispose();
        }

        // Round 7 item 2: unreadable web-js.st (broken symlink) on pre-compiled image
        // must report the read error on onDiag AND still boot the pre-compiled WebJS promptly.
        const unreadableFiles = stFiles.map(f =>
          f.path === '/pharo/st/web-js.st'
            ? { path: f.path, link: '/pharo/st/missing-target.st' }
            : f
        );
        const unreadableDiags = [];
        const vmUnreadable = await PharoEmbed.start({
          image: img,
          files: [...libFiles, ...unreadableFiles],
          createPharoVM,
          wasmModule,
          sliceMs: 6,
          yieldToFrame: false,
          bridge: { global: makeMockDOM().win },
          onDiag(line) { unreadableDiags.push(String(line)); },
          PharoVMDriver,
          PharoChannel,
          PharoCatalog,
        });
        try {
          await vmUnreadable.whenOpen(15000);
          const unreadableRes = await vmUnreadable.call('eval', `{ WebJS isAvailable. JSObject document title }`);
          assert.deepEqual(unreadableRes, [true, 'Mock Page'],
            'Round 7: unreadable web-js.st still boots pre-compiled bridge: ' + JSON.stringify(unreadableRes));
          assert.ok(unreadableDiags.some(l => l.includes('WebJS:')),
            'Round 7: unreadable web-js.st reported on onDiag: ' + JSON.stringify(unreadableDiags));
        } finally {
          vmUnreadable.dispose();
        }

        const stNoBridge = stFiles.filter(f => f.path !== '/pharo/st/web-js.st');
        let stderrText = '';
        const vmNoBr = await PharoEmbed.start({
          image: img,
          files: [...libFiles, ...stNoBridge],
          createPharoVM,
          wasmModule,
          sliceMs: 6,
          yieldToFrame: false,
          bridge: false,
          PharoVMDriver,
          PharoChannel,
          PharoCatalog,
          onOutput(fd, text) { if (fd === 2) stderrText += text; },
        });
        try {
          await vmNoBr.whenOpen(60000);
          const offCheck = await vmNoBr.call('eval', `
            | rawErr |
            rawErr := [ WebJS primitiveInvoke: #[18 1 0 0 0 0 0 0 0] meta: (Array new: 2). 'ok' ]
              on: WebJSUnavailableError do: [ :e | e class name asString ].
            {
              Smalltalk hasClassNamed: #WebJS.
              (WebJS classPool at: #Stamp) notNil.
              WebJS isAvailable.
              [ JSObject document ] on: WebJSUnavailableError do: [ :e | e class name asString ].
              rawErr.
              (WebJS classPool at: #Dispatcher) isNil.
              (WebJS classPool at: #FinalizerRegistrar) isNil
            }
          `);
          assert.deepEqual(offCheck, [true, true, false, 'WebJSUnavailableError', 'WebJSUnavailableError', true, true],
            'Item A1 pre-compiled image in worker/no-bridge mode: ' + JSON.stringify(offCheck));
          assert.equal(stderrText.trim(), '', 'Item A1 pre-compiled image startUp: emitted 0 stderr noise: ' + stderrText);
        } finally {
          vmNoBr.dispose();
        }
        // Verify stamp matches staged web-js.st and skips file-in when bridge: true
        const vmPre = await PharoEmbed.start({
          image: img,
          files: [...libFiles, ...stFiles],
          createPharoVM,
          wasmModule,
          sliceMs: 6,
          yieldToFrame: false,
          bridge: { global: makeMockDOM().win },
          PharoVMDriver,
          PharoChannel,
          PharoCatalog,
        });
        try {
          await vmPre.whenOpen(60000);
          const preCheck = await vmPre.call('eval', `
            {
              WebJS isStamped: (WebJS bytesOfFile: '/pharo/st/web-js.st').
              WebJS load: '/pharo/st/web-js.st'
            }
          `);
          assert.deepEqual(preCheck, [true, true],
            'Item A1: pre-compiled world image stamp matches staged web-js.st and skips file-in');
        } finally {
          vmPre.dispose();
        }
      }
      void webJsFile;
    });

    // Round 8 regression: channel/bridge must NOT open before boot st files (web-repl.st,
    // web-libgit.st, loaders) finish, so immediate post-whenOpen evals & Smalltalk globals
    // mutations never race with ClapSTFileEvaluator / Smalltalk globals grow (Pharo 15 b117).
    await check(tag + 'Round 8: immediate post-whenOpen evals & globals mutations do not race with boot st file-ins', async () => {
      for (const trial of [
        { label: 'bridge-on-1', bridge: true },
        { label: 'bridge-on-2', bridge: true },
        { label: 'bridge-off', bridge: false },
      ]) {
        const mockR8 = makeMockDOM();
        let errText = '';
        const vmR8 = await PharoEmbed.start({
          image: img,
          files: [...libFiles, ...stFiles],
          createPharoVM,
          wasmModule,
          sliceMs: 6,
          yieldToFrame: false,
          bridge: trial.bridge ? { global: mockR8.win } : false,
          PharoVMDriver,
          PharoChannel,
          PharoCatalog,
          onOutput(fd, text) { if (fd === 2) errText += text; },
        });
        try {
          if (trial.bridge) {
            await vmR8.driver.channel.whenOpen(60000);
            assert.ok(vmR8.driver.bridge.epoch > 0, trial.label + ': bridge open before channel.whenOpen()');
          }
          await vmR8.whenOpen(60000);
          assert.equal(vmR8.driver.channel.opened, 1, trial.label + ': channel opened once');
          const bootCheck = await vmR8.call('eval', trial.bridge ? `
            | clhAlive doc btn |
            clhAlive := (Process allSubInstances select: [ :p |
              p isTerminated not and: [ p name asString asLowercase includesSubstring: 'commandline handler' ] ]) size.
            Smalltalk at: #R8BootGlobalA put: 1.
            (Object << #R8BootStressClass package: 'R8BootStress') install.
            doc := JSObject document.
            btn := doc createElement: 'button'.
            btn id: 'r8-btn'.
            doc body appendChild: btn.
            btn on: 'click' do: [ :ev |
              Smalltalk at: #R8Clicks put: ((Smalltalk at: #R8Clicks ifAbsent: [ 0 ]) + 1) ].
            btn click.
            {
              Smalltalk hasClassNamed: #WebRepl.
              clhAlive.
              Smalltalk hasClassNamed: #R8BootStressClass.
              doc title.
              Smalltalk at: #R8BootGlobalA
            }
          ` : `
            | clhAlive |
            clhAlive := (Process allSubInstances select: [ :p |
              p isTerminated not and: [ p name asString asLowercase includesSubstring: 'commandline handler' ] ]) size.
            Smalltalk at: #R8BootGlobalA put: 1.
            (Object << #R8BootStressClass package: 'R8BootStress') install.
            {
              Smalltalk hasClassNamed: #WebRepl.
              clhAlive.
              Smalltalk hasClassNamed: #R8BootStressClass.
              Smalltalk at: #R8BootGlobalA
            }
          `);
          assert.deepEqual(
            bootCheck,
            trial.bridge ? [true, 0, true, 'Mock Page', 1] : [true, 0, true, 1],
            trial.label + ': immediate post-whenOpen state: ' + JSON.stringify(bootCheck)
          );
          const burst = [];
          for (let k = 0; k < 6; k++) {
            burst.push(vmR8.call('eval', trial.bridge
              ? `Smalltalk at: #R8BootGlobalA. JSObject document title`
              : `Smalltalk at: #R8BootGlobalA`));
          }
          const burstRes = await Promise.all(burst);
          for (const v of burstRes) {
            assert.equal(v, trial.bridge ? 'Mock Page' : 1, trial.label + ': burst eval result');
          }
          if (trial.bridge) {
            await new Promise(r => setTimeout(r, 60));
            const clicks = await vmR8.call('eval', 'Smalltalk at: #R8Clicks ifAbsent: [ 0 ]');
            assert.equal(clicks, 1, trial.label + ': click listener updated Smalltalk globals');
          }
          assert.equal(errText.trim(), '', trial.label + ': zero stderr noise: ' + errText);
        } finally {
          vmR8.dispose();
        }
      }
      if (img.isWebDir) {
        for (const wt of [
          { label: 'world-bridge-off-stamped', bridge: false, stale: false },
          { label: 'world-bridge-off-stale', bridge: false, stale: true },
          { label: 'world-bridge-on-stale', bridge: true, stale: true },
        ]) {
          const mockW = makeMockDOM();
          let errW = '';
          const filesW = [...libFiles, ...stFiles.map(f => {
            if (wt.stale && f.path === '/pharo/st/web-channel.st') {
              const extra = Buffer.from('\n"r8 stale world channel"\n');
              return { path: f.path, data: new Uint8Array(Buffer.concat([Buffer.from(f.data), extra])) };
            }
            return f;
          })];
          const vmW = await PharoEmbed.start({
            image: img,
            mode: 'world',
            display: true,
            width: 320,
            height: 200,
            files: filesW,
            createPharoVM,
            wasmModule,
            sliceMs: 4,
            yieldToFrame: false,
            bridge: wt.bridge ? { global: mockW.win } : false,
            PharoVMDriver,
            PharoChannel,
            PharoCatalog,
            onOutput(fd, text) { if (fd === 2) errW += text; },
          });
          try {
            if (wt.bridge) {
              await vmW.driver.channel.whenOpen(60000);
              assert.ok(vmW.driver.bridge.epoch > 0, wt.label + ': bridge open before channel.whenOpen()');
            }
            await vmW.whenOpen(60000);
            assert.equal(vmW.driver.channel.opened, 1, wt.label + ': channel opened once');
            const wCheck = await vmW.call('eval', wt.bridge ? `
              | clhAlive stamped |
              clhAlive := (Process allSubInstances select: [ :p |
                p isTerminated not and: [ p name asString asLowercase includesSubstring: 'commandline handler' ] ]) size.
              Smalltalk at: #R8WorldGlobal put: 99.
              (Object << #R8WorldStressClass package: 'R8WorldStress') install.
              stamped := WebChannel isStamped: (WebChannel bytesOfFile: '/pharo/st/web-channel.st').
              { clhAlive. stamped. Smalltalk hasClassNamed: #R8WorldStressClass. JSObject document title }
            ` : `
              | clhAlive stamped |
              clhAlive := (Process allSubInstances select: [ :p |
                p isTerminated not and: [ p name asString asLowercase includesSubstring: 'commandline handler' ] ]) size.
              Smalltalk at: #R8WorldGlobal put: 99.
              (Object << #R8WorldStressClass package: 'R8WorldStress') install.
              stamped := WebChannel isStamped: (WebChannel bytesOfFile: '/pharo/st/web-channel.st').
              { clhAlive. stamped. Smalltalk hasClassNamed: #R8WorldStressClass. Smalltalk at: #R8WorldGlobal }
            `);
            assert.deepEqual(
              wCheck,
              wt.bridge ? [0, true, true, 'Mock Page'] : [0, true, true, 99],
              wt.label + ': immediate post-whenOpen world state: ' + JSON.stringify(wCheck)
            );
            assert.equal(errW.trim(), '', wt.label + ': zero stderr noise: ' + errW);
          } finally {
            vmW.dispose();
          }
        }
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
