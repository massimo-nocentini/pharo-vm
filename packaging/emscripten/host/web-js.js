// web-js.js - synchronous JavaScript/DOM bridge host service for main-thread
// Pharo embedding (experimental; loaded lazily by PharoEmbed when bridge: true)
//
// Security boundary: this service is DISABLED by default and is NOT bundled in
// pharo-web.js (worker pages never download or parse it).  Module.webJS is
// created ONLY when the host explicitly opts in via PharoWebJS.attach(Module,
// opts) (used by PharoEmbed when bridge: true) or Module.enableWebJS.  Web
// Workers (Console, World, Notebook) and the node CLI leave Module.webJS unset,
// so WebJSPlugin primitives see no bridge and fail cleanly with
// PrimErrUnsupported.
//
// Value tags (little-endian binary TLV, shared with st/web-js.st):
//   0  null                (0 bytes)
//   1  undefined           (0 bytes)
//   2  false               (0 bytes)
//   3  true                (0 bytes)
//   4  int32               (4 bytes LE)
//   5  float64             (8 bytes IEEE-754 LE)
//   6  string              (u32 byteLen + UTF-8 bytes)
//   7  handle              (u32 handleId + u32 epoch)
//   8  array               (u32 count + count encoded values)
//   9  bytes (Uint8Array)  (u32 byteLen + raw bytes)
//  10  int64               (8 bytes signed LE; exact JS safe integers)
//  11  dict (ST -> JS)     (u32 pairCount + pairs of (key, value))
//
// Request frame: [u8 op][u32 epoch][u32 targetHandle][op payload...]
// Reply frame:   [u8 status][payload]
//   status 0: OK           -> encoded value
//   status 1: JS error     -> encoded name string + encoded message string
//   status 2: bridge error -> encoded name string + encoded message string
//
// Pending replies are keyed by a monotonic token so concurrent Smalltalk
// processes, re-entrant OOM/error handlers, and debuggers never need an
// image-side lock and never clobber each other's buffered replies or handles.
//
// Queued control record (13 bytes):
//   [u32 listenerId][u32 0][u32 epoch][u8 flags]
//   flags bit 1 (2): listenerGone (target collected by JS GC; eventHandle=0)
//   flags bit 2 (4): gcRequest (image handle usage >=75%; run garbageCollectMost)
//   flags bit 3 (8): fullGcRequest (image handle usage >=90% or full; run garbageCollect)
//
// Queued DOM event record (17 bytes):
//   [u32 listenerId][u32 eventHandle][u32 epoch][u8 flags][u32 targetHandle]
//   flags bit 0 (1): onceFired (normal DOM event from a {once: true} listener)
//   targetHandle: snapshotted ev.currentTarget (or listener target) handle, or 0
//
// Custom global option ({ global: obj }): intended only for tests / custom root
// objects and is NOT a confinement sandbox (JS functions on it still reach the
// realm's Function constructor).  OP_EVAL refuses whenever rootGlobal is not
// the real host global.
//
// All methods called by WebJSPlugin.c are synchronous, never throw, and never
// re-enter the VM.

var PharoWebJS = (() => {
  'use strict';

  const TAG_NULL = 0;
  const TAG_UNDEFINED = 1;
  const TAG_FALSE = 2;
  const TAG_TRUE = 3;
  const TAG_INT32 = 4;
  const TAG_FLOAT64 = 5;
  const TAG_STRING = 6;
  const TAG_HANDLE = 7;
  const TAG_ARRAY = 8;
  const TAG_BYTES = 9;
  const TAG_INT64 = 10;
  const TAG_DICT = 11;

  const OP_GET = 1;
  const OP_SET = 2;
  const OP_DELETE = 3;
  const OP_HAS = 4;
  const OP_CALL_METHOD = 5;
  const OP_APPLY = 6;
  const OP_NEW = 7;
  const OP_EVAL = 8;
  const OP_SAME = 9;
  const OP_TYPEOF = 10;
  const OP_INSTANCEOF = 11;
  const OP_KEYS = 12;
  const OP_DNU1 = 13;
  const OP_TO_STRING = 14;
  const OP_AS_BYTES = 15;
  const OP_ADD_LISTENER = 16;
  const OP_REMOVE_LISTENER = 17;
  const OP_STATS = 18;
  const OP_REMOVE_TARGET_LISTENERS = 19;
  const OP_VALUE = 20;
  const OP_FINISH_OVERFLOW = 21;
  const OP_DROP_OVERFLOW = 22;
  const OP_DNU0 = 23;

  const STATUS_OK = 0;
  const STATUS_JS_ERROR = 1;
  const STATUS_BRIDGE_ERROR = 2;

  const BUILD_ID = '@BUILD@';

  const CONTROL_RECORD_SIZE = 13;
  const EVENT_RECORD_SIZE = 17;
  const EVENT_FLAG_ONCE = 1;
  const EVENT_FLAG_GONE = 2;
  const EVENT_FLAG_GC = 4;
  const EVENT_FLAG_FULL_GC = 8;
  const LISTENER_FLAG_NO_TARGET = 16;

  const MAX_EPOCH = 0x3fffffff;
  const MAX_HANDLE_ID = 0x3fffffff;
  const DEFAULT_MAX_HANDLES = 100000;
  const DEFAULT_MAX_EVENTS = 4096;
  const DEFAULT_MAX_PENDING_REPLIES = 1024;
  const DEFAULT_MAX_PENDING_OVERFLOWS = 64;
  const DEFAULT_MAX_REPLY_VALUES = 16384;
  const DEFAULT_MAX_REPLY_HANDLES = 1024;
  const DEFAULT_MAX_REPLY_BYTES = 4 * 1024 * 1024;
  const DEFAULT_GC_MIN_FULL_INTERVAL_MS = 1000;
  const DEFAULT_GC_MAX_FULL_BACKOFF_MS = 16000;
  const DEFAULT_GC_MIN_SCAVENGE_INTERVAL_MS = 20;
  const MAX_ARRAY_DEPTH = 32;
  const MAX_ARRAY_LENGTH = 100000;
  const BUDGET_EXCEEDED = {};

  const encoder = new TextEncoder();
  const decoder = new TextDecoder();

  function nowMs() {
    if (typeof performance !== 'undefined' && typeof performance.now === 'function') {
      return performance.now();
    }
    return Date.now();
  }

  function randomEpoch() {
    try {
      if (typeof crypto !== 'undefined' && crypto.getRandomValues) {
        const a = new Uint32Array(1);
        crypto.getRandomValues(a);
        return (a[0] % MAX_EPOCH) || 1;
      }
    } catch (e) {}
    return (Math.floor(Math.random() * MAX_EPOCH)) || 1;
  }

  class Writer {
    constructor(cap = 64) {
      this.buf = new Uint8Array(cap);
      this.view = new DataView(this.buf.buffer);
      this.pos = 0;
    }
    ensure(n) {
      const need = this.pos + n;
      if (need <= this.buf.length) return;
      let cap = this.buf.length;
      while (cap < need) cap *= 2;
      const next = new Uint8Array(cap);
      next.set(this.buf.subarray(0, this.pos), 0);
      this.buf = next;
      this.view = new DataView(this.buf.buffer);
    }
    u8(v) { this.ensure(1); this.buf[this.pos++] = v & 0xff; }
    u32(v) { this.ensure(4); this.view.setUint32(this.pos, v >>> 0, true); this.pos += 4; }
    i32(v) { this.ensure(4); this.view.setInt32(this.pos, v | 0, true); this.pos += 4; }
    f64(v) { this.ensure(8); this.view.setFloat64(this.pos, v, true); this.pos += 8; }
    i64(v) { this.ensure(8); this.view.setBigInt64(this.pos, BigInt(v), true); this.pos += 8; }
    bytes(u8arr) {
      this.ensure(u8arr.length);
      this.buf.set(u8arr, this.pos);
      this.pos += u8arr.length;
    }
    str(s) {
      const b = encoder.encode(String(s));
      this.u8(TAG_STRING);
      this.u32(b.length);
      this.bytes(b);
    }
    finish() { return this.buf.subarray(0, this.pos); }
  }

  class Reader {
    constructor(bytes) {
      this.buf = bytes;
      this.view = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
      this.pos = 0;
    }
    need(n) {
      if (this.pos + n > this.buf.length) throw new BridgeError('WebJSProtocolError', 'truncated request');
    }
    u8() { this.need(1); return this.buf[this.pos++]; }
    u32() { this.need(4); const v = this.view.getUint32(this.pos, true); this.pos += 4; return v; }
    i32() { this.need(4); const v = this.view.getInt32(this.pos, true); this.pos += 4; return v; }
    f64() { this.need(8); const v = this.view.getFloat64(this.pos, true); this.pos += 8; return v; }
    i64() { this.need(8); const v = this.view.getBigInt64(this.pos, true); this.pos += 8; return Number(v); }
    slice(n) { this.need(n); const s = this.buf.subarray(this.pos, this.pos + n); this.pos += n; return s; }
  }

  class BridgeError extends Error {
    constructor(name, message) {
      super(message);
      this.name = name;
      this.isBridgeError = true;
    }
  }

  function safeString(v, fallback) {
    try { return String(v); } catch (_) { return fallback; }
  }

  function safeProp(obj, key) {
    try { return obj[key]; } catch (_) { return undefined; }
  }

  function namedError(name, message) {
    const e = new Error(message);
    e.name = name;
    return e;
  }

  function create(o = {}) {
    const signal = o.signal || (() => false);
    const clock = typeof o.now === 'function' ? o.now : nowMs;
    const realGlobal = typeof globalThis !== 'undefined' ? globalThis : (typeof self !== 'undefined' ? self : null);
    const rootGlobal = o.global || realGlobal;
    const maxHandles = o.maxHandles > 0 ? o.maxHandles : DEFAULT_MAX_HANDLES;
    const maxEvents = o.maxEvents > 0 ? o.maxEvents : DEFAULT_MAX_EVENTS;
    const maxPendingReplies = o.maxPendingReplies > 0 ? o.maxPendingReplies : DEFAULT_MAX_PENDING_REPLIES;
    const maxReplyValues = o.maxReplyValues > 0 ? o.maxReplyValues : DEFAULT_MAX_REPLY_VALUES;
    const maxReplyHandles = o.maxReplyHandles > 0 ? o.maxReplyHandles : DEFAULT_MAX_REPLY_HANDLES;
    const maxReplyBytes = o.maxReplyBytes > 0 ? o.maxReplyBytes : DEFAULT_MAX_REPLY_BYTES;
    const maxWorkBytes = o.maxWorkBytes > 0 ? o.maxWorkBytes : maxReplyBytes * 2;
    const gcThreshold = Math.max(1, Math.floor(maxHandles * 0.75));
    const gcFullThreshold = Math.max(gcThreshold, Math.floor(maxHandles * 0.9));
    const gcCooldownAllocs = Math.max(1, Math.min(Math.floor(maxHandles * 0.1), Math.max(1, Math.floor((maxHandles - gcThreshold) * 0.5))));
    const gcMinFullIntervalMs = o.gcMinFullIntervalMs >= 0 ? o.gcMinFullIntervalMs : DEFAULT_GC_MIN_FULL_INTERVAL_MS;
    const gcMaxFullBackoffMs = o.gcMaxFullBackoffMs > 0 ? o.gcMaxFullBackoffMs : DEFAULT_GC_MAX_FULL_BACKOFF_MS;
    const hasExplicitScavengeInterval = o.gcMinScavengeIntervalMs >= 0;
    const gcMinScavengeIntervalMs = hasExplicitScavengeInterval
      ? o.gcMinScavengeIntervalMs
      : Math.min(DEFAULT_GC_MIN_SCAVENGE_INTERVAL_MS, Math.max(1, Math.floor(DEFAULT_GC_MIN_SCAVENGE_INTERVAL_MS * maxHandles / 2000)));
    const hasWeakRef = typeof WeakRef === 'function';
    const hasFinalizationRegistry = typeof FinalizationRegistry === 'function';
    const targetListeners = typeof WeakMap === 'function' ? new WeakMap() : null;

    let semaphoreIndex = 0;
    let epoch = 0;
    let nextEpoch = randomEpoch();
    let signalled = false;
    let gone = false;
    const openWaiters = [];         // { resolve, reject, timer }

    function settleOpenWaiters(err, value) {
      while (openWaiters.length) {
        const w = openWaiters.shift();
        if (w.timer) clearTimeout(w.timer);
        if (err) w.reject(err);
        else w.resolve(value);
      }
    }

    const handles = new Map();      // id -> jsValue
    const eventSnapshots = new Map(); // eventHandleId -> { currentTarget, eventPhase }
    let nextHandleId = 1;
    let totalAllocated = 0;
    let totalReleased = 0;
    let imageReleased = 0;          // releases from Smalltalk release() (GC / explicit)
    let droppedEvents = 0;
    let inInvoke = 0;

    function deleteHandle(id) {
      if (!id || !handles.delete(id)) return false;
      eventSnapshots.delete(id);
      totalReleased++;
      return true;
    }

    function clearHandles() {
      totalReleased += handles.size;
      handles.clear();
      eventSnapshots.clear();
    }

    // GC pressure state (time-limited + exponential backoff + queued-event-aware)
    let gcRequested = 0;
    let lastScavengeAt = -1;
    let lastScavengeAlloc = -gcCooldownAllocs;
    let lastFullGcAt = -1;
    let fullGcBackoffMs = gcMinFullIntervalMs;
    let releasedAtLastFullGc = 0;

    // listenerId -> { targetRef (or target), type, fn, capture, token }
    const listeners = new Map();
    const pausedListeners = new Set();
    const queuedByListener = new Map(); // listenerId -> count in events[]
    // queued events: { listenerId, eventHandle, targetHandle, epoch, onceFired } | null
    let events = [], eventHead = 0;
    let totalQueued = 0;
    let queuedEventHandles = 0;
    let deliverableEvents = 0;
    // queued listener-gone control records: { listenerId, epoch }
    let goneListeners = [];

    // Token-keyed pending replies waiting for Smalltalk to allocate, copy, and claim/drop
    const pendingReplies = new Map(); // token -> { bytes: Uint8Array | null, handles: number[] | null }
    let nextReplyToken = 1;
    let lastReplyToken = 0;

    // Bounded stash of post-execution JS values whose multi-handle reply overflowed maxHandles,
    // allowing Smalltalk to GC and finish encoding without re-executing JS side effects.
    const pendingOverflows = new Map(); // token -> { value, forceHandle }
    let nextOverflowToken = 1;

    function stashOverflow(value, forceHandle) {
      while (pendingOverflows.size >= DEFAULT_MAX_PENDING_OVERFLOWS) {
        const oldest = pendingOverflows.keys().next().value;
        if (oldest === undefined) break;
        pendingOverflows.delete(oldest);
      }
      let tries = 0;
      while (pendingOverflows.has(nextOverflowToken)) {
        nextOverflowToken = nextOverflowToken >= MAX_HANDLE_ID ? 1 : nextOverflowToken + 1;
        if (++tries > DEFAULT_MAX_PENDING_OVERFLOWS + 2) return 0;
      }
      const tok = nextOverflowToken;
      nextOverflowToken = nextOverflowToken >= MAX_HANDLE_ID ? 1 : nextOverflowToken + 1;
      pendingOverflows.set(tok, { value, forceHandle });
      return tok;
    }

    const listenerRegistry = hasFinalizationRegistry
      ? new FinalizationRegistry(held => {
          if (gone || !held || held.epoch !== epoch) return;
          if (!listeners.has(held.id)) return;
          listeners.delete(held.id);
          if (pausedListeners.delete(held.id)) {
            deliverableEvents += (queuedByListener.get(held.id) || 0);
          }
          goneListeners.push({ listenerId: held.id, epoch: held.epoch });
          wakeEvents();
        })
      : null;

    function getEntryTarget(entry) {
      return entry.targetRef ? entry.targetRef.deref() : entry.target;
    }

    function isDescendantOf(node, ancestor) {
      if (!node || !ancestor || node === ancestor) return false;
      if (typeof ancestor.contains === 'function') {
        try { return !!ancestor.contains(node); } catch (_) {}
      }
      let cur = safeProp(node, 'parentNode');
      let hops = 0;
      while (cur && hops++ < 4096) {
        if (cur === ancestor) return true;
        cur = safeProp(cur, 'parentNode');
      }
      return false;
    }

    function resetGcState() {
      gcRequested = 0;
      lastScavengeAt = -1;
      lastScavengeAlloc = totalAllocated - gcCooldownAllocs;
      lastFullGcAt = -1;
      fullGcBackoffMs = gcMinFullIntervalMs;
      releasedAtLastFullGc = imageReleased;
    }

    function maybeRequestGC(urgent = false) {
      if (gone || !epoch || !semaphoreIndex) return;
      // Handles sitting in the host event queue cannot be freed by Spur GC.
      const imageHandles = Math.max(0, handles.size - queuedEventHandles);
      if (imageHandles < gcThreshold) {
        fullGcBackoffMs = gcMinFullIntervalMs;
        releasedAtLastFullGc = imageReleased;
        return;
      }
      const want = (urgent || imageHandles >= gcFullThreshold) ? EVENT_FLAG_FULL_GC : EVENT_FLAG_GC;
      if (gcRequested >= want) return;
      const now = clock();

      if (want === EVENT_FLAG_FULL_GC) {
        if (lastFullGcAt >= 0) {
          const elapsed = now >= lastFullGcAt ? (now - lastFullGcAt) : fullGcBackoffMs;
          if (elapsed < fullGcBackoffMs) return;
          // Judge effectiveness from image handles released since the last full GC
          // (not from two samples at >=90%, which falsely marks live sets >=75% ineffective).
          const minDrop = Math.max(4, Math.floor(maxHandles * 0.05));
          const freed = imageReleased - releasedAtLastFullGc;
          if (freed < minDrop) {
            fullGcBackoffMs = Math.min(gcMaxFullBackoffMs, Math.max(gcMinFullIntervalMs, fullGcBackoffMs * 2));
          } else {
            fullGcBackoffMs = gcMinFullIntervalMs;
          }
        } else {
          fullGcBackoffMs = gcMinFullIntervalMs;
        }
        lastFullGcAt = now;
        releasedAtLastFullGc = imageReleased;
        gcRequested = EVENT_FLAG_FULL_GC;
        wakeEvents();
        return;
      }

      const headroom = Math.max(1, maxHandles - imageHandles);
      const effCooldownAllocs = Math.min(gcCooldownAllocs, Math.max(1, Math.floor(headroom * 0.5)));
      if ((totalAllocated - lastScavengeAlloc) < effCooldownAllocs) return;
      if (lastScavengeAt >= 0) {
        const elapsed = now >= lastScavengeAt ? (now - lastScavengeAt) : gcMinScavengeIntervalMs;
        if (elapsed < gcMinScavengeIntervalMs) return;
      }
      lastScavengeAt = now;
      lastScavengeAlloc = totalAllocated;
      gcRequested = EVENT_FLAG_GC;
      wakeEvents();
    }

    function allocHandle(val, trackList, fullErrorName = 'WebJSHandleError') {
      if (handles.size >= maxHandles) {
        maybeRequestGC(true);
        const msg = fullErrorName === 'WebJSHandleFullError'
          ? 'JS handle table full (' + maxHandles + ')'
          : 'JS handle limit (' + maxHandles + ') exceeded';
        throw new BridgeError(fullErrorName, msg);
      }
      let tries = 0;
      while (handles.has(nextHandleId)) {
        nextHandleId = nextHandleId >= MAX_HANDLE_ID ? 1 : nextHandleId + 1;
        if (++tries > maxHandles + 2) {
          maybeRequestGC(true);
          throw new BridgeError('WebJSHandleError', 'no free JS handle ids');
        }
      }
      const id = nextHandleId;
      nextHandleId = nextHandleId >= MAX_HANDLE_ID ? 1 : nextHandleId + 1;
      handles.set(id, val);
      totalAllocated++;
      if (trackList) trackList.push(id);
      if (handles.size >= gcThreshold) maybeRequestGC(false);
      return id;
    }

    function resolveHandle(id, reqEpoch) {
      if (id === 0) return rootGlobal;
      if (reqEpoch !== epoch) {
        throw new BridgeError('WebJSHandleError', 'stale JS handle epoch ' + reqEpoch + ' (current ' + epoch + ')');
      }
      if (!handles.has(id)) {
        throw new BridgeError('WebJSHandleError', 'invalid or released JS handle ' + id);
      }
      return handles.get(id);
    }

    function decodeValue(r, depth = 0) {
      if (depth > MAX_ARRAY_DEPTH) throw new BridgeError('WebJSProtocolError', 'value nesting too deep');
      const tag = r.u8();
      switch (tag) {
      case TAG_NULL: return null;
      case TAG_UNDEFINED: return undefined;
      case TAG_FALSE: return false;
      case TAG_TRUE: return true;
      case TAG_INT32: return r.i32();
      case TAG_FLOAT64: return r.f64();
      case TAG_INT64: return r.i64();
      case TAG_STRING: {
        const len = r.u32();
        return decoder.decode(r.slice(len));
      }
      case TAG_HANDLE: {
        const id = r.u32();
        const hEpoch = r.u32();
        return resolveHandle(id, hEpoch);
      }
      case TAG_ARRAY: {
        const n = r.u32();
        if (n > MAX_ARRAY_LENGTH) throw new BridgeError('WebJSProtocolError', 'array too large: ' + n);
        const arr = new Array(n);
        for (let i = 0; i < n; i++) arr[i] = decodeValue(r, depth + 1);
        return arr;
      }
      case TAG_BYTES: {
        const len = r.u32();
        return r.slice(len).slice();    // owned Uint8Array copy
      }
      case TAG_DICT: {
        const n = r.u32();
        if (n > MAX_ARRAY_LENGTH) throw new BridgeError('WebJSProtocolError', 'dictionary too large: ' + n);
        const obj = {};
        for (let i = 0; i < n; i++) {
          const k = decodeValue(r, depth + 1);
          const v = decodeValue(r, depth + 1);
          Object.defineProperty(obj, String(k), {
            value: v,
            writable: true,
            enumerable: true,
            configurable: true,
          });
        }
        return obj;
      }
      default:
        throw new BridgeError('WebJSProtocolError', 'unknown value tag ' + tag);
      }
    }

    function encodeValue(w, val, trackList, forceHandle = false, depth = 0, seen = null, budget = null, fullErrorName = 'WebJSHandleError') {
      if (!budget) {
        budget = {
          values: 0,
          handles: 0,
          bytesAttempted: 0,
          maxValues: maxReplyValues,
          maxHandles: maxReplyHandles,
          maxBytes: maxReplyBytes,
          maxWorkBytes,
          fullErrorName,
        };
      }
      budget.values++;
      if (depth > 0 && (budget.values > budget.maxValues || budget.bytesAttempted > budget.maxWorkBytes)) {
        throw BUDGET_EXCEEDED;
      }

      function writeHandle(v) {
        if (depth > 0 && budget.handles >= budget.maxHandles) throw BUDGET_EXCEEDED;
        const id = allocHandle(v, trackList, budget.fullErrorName);
        budget.handles++;
        if (depth > 0) budget.bytesAttempted += 9;
        w.u8(TAG_HANDLE);
        w.u32(id);
        w.u32(epoch);
      }

      if (forceHandle && val !== null && val !== undefined && (typeof val === 'object' || typeof val === 'function')) {
        writeHandle(val);
        return;
      }
      if (val === null) { if (depth > 0) budget.bytesAttempted += 1; w.u8(TAG_NULL); return; }
      if (val === undefined) { if (depth > 0) budget.bytesAttempted += 1; w.u8(TAG_UNDEFINED); return; }
      const t = typeof val;
      if (t === 'boolean') { if (depth > 0) budget.bytesAttempted += 1; w.u8(val ? TAG_TRUE : TAG_FALSE); return; }
      if (t === 'number') {
        if (Number.isInteger(val) && !Object.is(val, -0)) {
          if (val >= -2147483648 && val <= 2147483647) {
            if (depth > 0) budget.bytesAttempted += 5;
            w.u8(TAG_INT32);
            w.i32(val);
            return;
          }
          if (Number.isSafeInteger(val)) {
            if (depth > 0) budget.bytesAttempted += 9;
            w.u8(TAG_INT64);
            w.i64(val);
            return;
          }
        }
        if (depth > 0) budget.bytesAttempted += 9;
        w.u8(TAG_FLOAT64);
        w.f64(val);
        return;
      }
      if (t === 'string') {
        if (depth > 0) {
          const est = 5 + val.length;
          if (w.pos + est > budget.maxBytes || budget.bytesAttempted + est > budget.maxWorkBytes) {
            if (budget.bytesAttempted + est > budget.maxWorkBytes) {
              budget.bytesAttempted = budget.maxWorkBytes + 1;
            }
            throw BUDGET_EXCEEDED;
          }
          budget.bytesAttempted += est;
        }
        const b = encoder.encode(val);
        if (depth > 0) {
          if (b.length > val.length) budget.bytesAttempted += (b.length - val.length);
          if (w.pos + 5 + b.length > budget.maxBytes || budget.bytesAttempted > budget.maxWorkBytes) {
            throw BUDGET_EXCEEDED;
          }
        }
        w.u8(TAG_STRING);
        w.u32(b.length);
        w.bytes(b);
        return;
      }
      let isArr = false;
      try { isArr = Array.isArray(val); } catch (_) { isArr = false; }
      if (isArr && depth < MAX_ARRAY_DEPTH) {
        let len = -1;
        try { len = val.length; } catch (_) { len = -1; }
        if (typeof len === 'number' && Number.isInteger(len) && len >= 0 && len <= MAX_ARRAY_LENGTH &&
            budget.values + len <= budget.maxValues &&
            w.pos + 5 + len <= budget.maxBytes &&
            budget.bytesAttempted + 5 + len <= budget.maxWorkBytes) {
          if (!seen) seen = new Set();
          if (!seen.has(val)) {
            seen.add(val);
            const startPos = w.pos;
            const startMinted = trackList ? trackList.length : 0;
            try {
              if (depth > 0) budget.bytesAttempted += 5;
              w.u8(TAG_ARRAY);
              w.u32(len);
              for (let i = 0; i < len; i++) {
                encodeValue(w, val[i], trackList, false, depth + 1, seen, budget);
                if (w.pos > budget.maxBytes || budget.bytesAttempted > budget.maxWorkBytes) {
                  throw BUDGET_EXCEEDED;
                }
              }
              return;
            } catch (e) {
              if (e === BUDGET_EXCEEDED) {
                w.pos = startPos;
                if (trackList) {
                  while (trackList.length > startMinted) {
                    deleteHandle(trackList.pop());
                  }
                }
                // Cumulative work budgets (bytesAttempted, handles, values) are
                // intentionally NOT restored on rollback so repeated rollbacks
                // cannot bypass reply work bounds.
                // Fall through to return this array as a single handle.
              } else {
                throw e;
              }
            }
          }
        }
      }
      // Objects, functions, symbols, bigints, cyclic/shared/deep/over-budget arrays -> handle
      writeHandle(val);
    }

    function encodeError(status, name, message) {
      const w = new Writer(64);
      w.u8(status);
      w.str(name || 'Error');
      w.str(message || name || 'Error');
      return w.finish();
    }

    function releaseQueuedEventHandles(ev) {
      if (!ev) return;
      let n = 0;
      if (ev.eventHandle) { deleteHandle(ev.eventHandle); n++; }
      if (ev.targetHandle) { deleteHandle(ev.targetHandle); n++; }
      queuedEventHandles = Math.max(0, queuedEventHandles - n);
    }

    function purgeQueuedEventsForListener(listenerId) {
      if (!queuedByListener.has(listenerId)) return;
      advanceEventHead();
      for (let i = eventHead; i < events.length; i++) {
        const ev = events[i];
        if (ev !== null && ev.listenerId === listenerId) {
          events[i] = null;
          releaseQueuedEventHandles(ev);
          decListenerQueued(listenerId);
        }
      }
      compactEventsIfNeeded();
    }

    function detachListenerEntry(listenerId, callRemoveEventListener, notifyImage) {
      const entry = listeners.get(listenerId);
      if (!entry) return false;
      listeners.delete(listenerId);
      if (callRemoveEventListener) {
        purgeQueuedEventsForListener(listenerId);
      }
      if (pausedListeners.delete(listenerId)) {
        deliverableEvents += (queuedByListener.get(listenerId) || 0);
      }
      if (listenerRegistry && entry.token) {
        try { listenerRegistry.unregister(entry.token); } catch (_) {}
      }
      const t = getEntryTarget(entry);
      if (t) {
        if (targetListeners) {
          const set = targetListeners.get(t);
          if (set) {
            set.delete(listenerId);
            if (set.size === 0) targetListeners.delete(t);
          }
        }
        if (callRemoveEventListener && typeof t.removeEventListener === 'function') {
          try { t.removeEventListener(entry.type, entry.fn, entry.capture); } catch (_) {}
        }
      }
      if (notifyImage && !gone && epoch) {
        goneListeners.push({ listenerId, epoch });
        wakeEvents();
      }
      return true;
    }

    function removeAllListeners() {
      for (const lid of Array.from(listeners.keys())) {
        detachListenerEntry(lid, true, false);
      }
      listeners.clear();
      pausedListeners.clear();
      goneListeners = [];
    }

    function clearEventQueue() {
      for (let i = eventHead; i < events.length; i++) {
        const ev = events[i];
        if (ev) releaseQueuedEventHandles(ev);
      }
      events = [];
      eventHead = 0;
      totalQueued = 0;
      queuedEventHandles = 0;
      deliverableEvents = 0;
      queuedByListener.clear();
      pausedListeners.clear();
      goneListeners = [];
      resetGcState();
    }

    function wakeEvents() {
      if (!semaphoreIndex || signalled) return;
      if (goneListeners.length === 0 && !gcRequested && deliverableEvents <= 0) return;
      signalled = true;
      if (!signal(semaphoreIndex)) signalled = false;
    }

    function incListenerQueued(lid) {
      queuedByListener.set(lid, (queuedByListener.get(lid) || 0) + 1);
      totalQueued++;
      if (!pausedListeners.has(lid)) deliverableEvents++;
    }

    function decListenerQueued(lid) {
      const n = (queuedByListener.get(lid) || 0) - 1;
      if (n <= 0) queuedByListener.delete(lid);
      else queuedByListener.set(lid, n);
      if (totalQueued > 0) totalQueued--;
      if (!pausedListeners.has(lid) && deliverableEvents > 0) deliverableEvents--;
    }

    function advanceEventHead() {
      while (eventHead < events.length && events[eventHead] === null) eventHead++;
      if (eventHead >= events.length) {
        events = [];
        eventHead = 0;
      }
    }

    function compactEventsIfNeeded() {
      advanceEventHead();
      if (totalQueued === 0) {
        events = [];
        eventHead = 0;
        return;
      }
      if (eventHead > 256 && eventHead * 2 > events.length) {
        const next = [];
        for (let i = eventHead; i < events.length; i++) {
          if (events[i] !== null) next.push(events[i]);
        }
        events = next;
        eventHead = 0;
      }
    }

    function evictOneEvent(preferPaused) {
      advanceEventHead();
      if (totalQueued <= 0) return false;
      let idx = -1;
      if (preferPaused && pausedListeners.size > 0) {
        for (let i = eventHead; i < events.length; i++) {
          const ev = events[i];
          if (ev !== null && pausedListeners.has(ev.listenerId)) {
            idx = i;
            break;
          }
        }
      }
      if (idx < 0) idx = eventHead;
      const dropped = events[idx];
      if (!dropped) return false;
      events[idx] = null;
      releaseQueuedEventHandles(dropped);
      decListenerQueued(dropped.listenerId);
      droppedEvents++;
      compactEventsIfNeeded();
      return true;
    }

    function pushEvent(listenerId, ev, currentTarget, eventPhase, onceFired, wantTargetHandle = true) {
      if (gone || !epoch) return;
      if (totalQueued >= maxEvents) {
        // Bound memory under floods; if an active listener arrives while a
        // paused listener hogged the queue, evict the paused listener first.
        evictOneEvent(!pausedListeners.has(listenerId));
      }
      const hasTarget = currentTarget !== null && currentTarget !== undefined &&
        (typeof currentTarget === 'object' || typeof currentTarget === 'function');
      const mintTarget = wantTargetHandle && hasTarget;
      const need = mintTarget ? 2 : 1;
      const limit = inInvoke > 0 ? Math.max(0, maxHandles - 1) : maxHandles;
      if (handles.size + need > limit) {
        droppedEvents++;
        maybeRequestGC(true);
        return; // handle limit hit: drop event cleanly without crashing page
      }
      let evHandle = 0;
      let targetHandle = 0;
      try {
        evHandle = allocHandle(ev, null);
        if (mintTarget) {
          targetHandle = allocHandle(currentTarget, null);
        }
      } catch (e) {
        if (evHandle) deleteHandle(evHandle);
        if (targetHandle) deleteHandle(targetHandle);
        droppedEvents++;
        maybeRequestGC(true);
        return;
      }
      if (hasTarget || eventPhase) {
        eventSnapshots.set(evHandle, { currentTarget: hasTarget ? currentTarget : null, eventPhase: eventPhase | 0 });
      }
      events.push({ listenerId, eventHandle: evHandle, targetHandle, epoch, onceFired: onceFired ? 1 : 0 });
      queuedEventHandles += need;
      incListenerQueued(listenerId);
      compactEventsIfNeeded();
      wakeEvents();
    }

    function setListenerPaused(listenerId, paused) {
      if (gone || !epoch || listenerId <= 0) return false;
      const q = queuedByListener.get(listenerId) || 0;
      if (paused) {
        if (!pausedListeners.has(listenerId)) {
          pausedListeners.add(listenerId);
          deliverableEvents = Math.max(0, deliverableEvents - q);
        }
      } else {
        if (pausedListeners.delete(listenerId)) {
          deliverableEvents += q;
          if (deliverableEvents > 0) wakeEvents();
        }
      }
      return true;
    }

    function registerListener(target, listenerId, flags, eventType) {
      if (!target || typeof target.addEventListener !== 'function') {
        throw new TypeError('target does not support addEventListener');
      }
      if (listeners.has(listenerId)) unregisterListener(listenerId);
      const capture = !!(flags & 1);
      const preventDefault = !!(flags & 2);
      const stopPropagation = !!(flags & 4);
      const once = !!(flags & 8);
      const wantTargetHandle = !(flags & LISTENER_FLAG_NO_TARGET);
      const myEpoch = epoch;
      // Note: fn must NOT close over target so target can be GC'd when detached.
      const fn = ev => {
        if (gone || epoch !== myEpoch) return;
        const curEntry = listeners.get(listenerId);
        if (!curEntry) return;
        if (preventDefault && ev && typeof ev.preventDefault === 'function') {
          try { ev.preventDefault(); } catch (e) {}
        }
        if (stopPropagation && ev && typeof ev.stopPropagation === 'function') {
          try { ev.stopPropagation(); } catch (e) {}
        }
        const snapTarget = (ev && ev.currentTarget !== undefined && ev.currentTarget !== null)
          ? ev.currentTarget
          : getEntryTarget(curEntry);
        const snapPhase = (ev && typeof ev.eventPhase === 'number') ? ev.eventPhase : 0;
        if (once) {
          detachListenerEntry(listenerId, false, false);
        }
        pushEvent(listenerId, ev, snapTarget, snapPhase, once, wantTargetHandle);
      };
      const token = listenerRegistry ? {} : null;
      const entry = hasWeakRef
        ? { targetRef: new WeakRef(target), type: eventType, fn, capture, token }
        : { target, type: eventType, fn, capture, token };
      listeners.set(listenerId, entry);
      if (targetListeners) {
        let set = targetListeners.get(target);
        if (!set) { set = new Set(); targetListeners.set(target, set); }
        set.add(listenerId);
      }
      if (listenerRegistry) {
        try { listenerRegistry.register(target, { id: listenerId, epoch: myEpoch }, token); } catch (_) {}
      }
      try {
        target.addEventListener(eventType, fn, once ? { capture, once: true } : capture);
      } catch (e) {
        detachListenerEntry(listenerId, false, false);
        throw e;
      }
      return true;
    }

    function unregisterListener(listenerId) {
      return detachListenerEntry(listenerId, true, false);
    }

    function execute(bytes) {
      const r = new Reader(bytes);
      const op = r.u8();
      const reqEpoch = r.u32();
      const targetId = r.u32();

      if (!epoch || reqEpoch !== epoch) {
        throw new BridgeError('WebJSHandleError', 'stale or unopened JS bridge epoch');
      }

      if (op === OP_STATS) {
        return { value: [handles.size, listeners.size, totalQueued, totalAllocated, totalReleased, epoch, droppedEvents], forceHandle: false };
      }
      if (op === OP_REMOVE_LISTENER) {
        const listenerId = r.u32();
        return { value: unregisterListener(listenerId), forceHandle: false };
      }
      if (op === OP_DROP_OVERFLOW) {
        const overflowTok = r.u32();
        pendingOverflows.delete(overflowTok);
        return { value: null, forceHandle: false };
      }
      if (op === OP_FINISH_OVERFLOW) {
        const overflowTok = r.u32();
        const finalAttempt = r.u8() !== 0;
        const entry = pendingOverflows.get(overflowTok);
        if (!entry) {
          throw new BridgeError('WebJSHandleError', 'JS handle limit (' + maxHandles + ') exceeded');
        }
        return {
          value: entry.value,
          forceHandle: entry.forceHandle,
          overflowToken: overflowTok,
          finalOverflowAttempt: finalAttempt,
        };
      }
      if (op === OP_EVAL) {
        const code = decodeValue(r);
        if (rootGlobal !== realGlobal) {
          throw new BridgeError('WebJSSecurityError', 'eval is refused when the bridge uses a custom global');
        }
        return { value: (0, eval)(String(code)), forceHandle: false };
      }

      const target = resolveHandle(targetId, reqEpoch);

      switch (op) {
      case OP_GET: {
        const prop = decodeValue(r);
        let val = target[prop];
        if (targetId > 0 && eventSnapshots.has(targetId)) {
          const snap = eventSnapshots.get(targetId);
          if (prop === 'currentTarget' && (val === null || val === undefined) && snap.currentTarget !== null) {
            val = snap.currentTarget;
          } else if (prop === 'eventPhase' && val === 0 && snap.eventPhase) {
            val = snap.eventPhase;
          }
        }
        return { value: val, forceHandle: false };
      }
      case OP_SET: {
        const prop = decodeValue(r);
        const val = decodeValue(r);
        target[prop] = val;
        return { value: null, forceHandle: false };
      }
      case OP_DELETE: {
        const prop = decodeValue(r);
        return { value: delete target[prop], forceHandle: false };
      }
      case OP_HAS: {
        const prop = decodeValue(r);
        return { value: prop in Object(target), forceHandle: false };
      }
      case OP_CALL_METHOD: {
        const name = decodeValue(r);
        const argc = r.u32();
        if (argc > 1024) throw new BridgeError('WebJSProtocolError', 'too many arguments: ' + argc);
        const args = new Array(argc);
        for (let i = 0; i < argc; i++) args[i] = decodeValue(r);
        const fn = target[name];
        if (typeof fn !== 'function') {
          throw new TypeError(String(name) + ' is not a function');
        }
        return { value: Reflect.apply(fn, target, args), forceHandle: false };
      }
      case OP_APPLY: {
        const thisArg = decodeValue(r);
        const argc = r.u32();
        if (argc > 1024) throw new BridgeError('WebJSProtocolError', 'too many arguments: ' + argc);
        const args = new Array(argc);
        for (let i = 0; i < argc; i++) args[i] = decodeValue(r);
        if (typeof target !== 'function') {
          throw new TypeError('target is not a function');
        }
        return { value: Reflect.apply(target, thisArg, args), forceHandle: false };
      }
      case OP_NEW: {
        const argc = r.u32();
        if (argc > 1024) throw new BridgeError('WebJSProtocolError', 'too many arguments: ' + argc);
        const args = new Array(argc);
        for (let i = 0; i < argc; i++) args[i] = decodeValue(r);
        if (typeof target !== 'function') {
          throw new TypeError('target is not a constructor');
        }
        return { value: Reflect.construct(target, args), forceHandle: true };
      }
      case OP_SAME: {
        const otherId = r.u32();
        const other = resolveHandle(otherId, reqEpoch);
        return { value: target === other, forceHandle: false };
      }
      case OP_TYPEOF:
        return { value: typeof target, forceHandle: false };
      case OP_INSTANCEOF: {
        const ctorId = r.u32();
        const ctor = resolveHandle(ctorId, reqEpoch);
        return { value: target instanceof ctor, forceHandle: false };
      }
      case OP_KEYS:
        return { value: Object.keys(target), forceHandle: false };
      case OP_DNU0: {
        const name = decodeValue(r);
        let prop = target[name];
        if (targetId > 0 && eventSnapshots.has(targetId)) {
          const snap = eventSnapshots.get(targetId);
          if (name === 'currentTarget' && (prop === null || prop === undefined) && snap.currentTarget !== null) {
            prop = snap.currentTarget;
          } else if (name === 'eventPhase' && prop === 0 && snap.eventPhase) {
            prop = snap.eventPhase;
          }
        }
        if (typeof prop === 'function') {
          return { value: Reflect.apply(prop, target, []), forceHandle: false };
        }
        return { value: prop, forceHandle: false };
      }
      case OP_DNU1: {
        const name = decodeValue(r);
        const arg = decodeValue(r);
        const prop = target[name];
        if (typeof prop === 'function') {
          return { value: Reflect.apply(prop, target, [arg]), forceHandle: false };
        }
        target[name] = arg;
        return { value: arg, forceHandle: false };
      }
      case OP_TO_STRING:
        return { value: String(target), forceHandle: false };
      case OP_AS_BYTES: {
        let u8;
        if (target instanceof ArrayBuffer) u8 = new Uint8Array(target);
        else if (ArrayBuffer.isView(target)) u8 = new Uint8Array(target.buffer, target.byteOffset, target.byteLength);
        else throw new TypeError('value is not an ArrayBuffer or TypedArray');
        return { value: u8, forceHandle: false, rawBytes: true };
      }
      case OP_ADD_LISTENER: {
        const listenerId = r.u32();
        const flags = r.u8();
        const eventType = String(decodeValue(r));
        return { value: registerListener(target, listenerId, flags, eventType), forceHandle: false };
      }
      case OP_REMOVE_TARGET_LISTENERS: {
        const includeDescendants = r.u8() !== 0;
        const removedIds = [];
        if (!includeDescendants && targetListeners) {
          const set = targetListeners.get(target);
          if (set) {
            for (const lid of Array.from(set)) {
              if (detachListenerEntry(lid, true, false)) removedIds.push(lid);
            }
          }
        } else {
          for (const [lid, entry] of Array.from(listeners.entries())) {
            const t = getEntryTarget(entry);
            if (!t) {
              detachListenerEntry(lid, false, false);
              removedIds.push(lid);
            } else if (t === target || (includeDescendants && isDescendantOf(t, target))) {
              detachListenerEntry(lid, true, false);
              removedIds.push(lid);
            }
          }
        }
        return { value: removedIds, forceHandle: false };
      }
      case OP_VALUE: {
        const hasArg = r.u8() !== 0;
        const arg = hasArg ? decodeValue(r) : undefined;
        if (typeof target === 'function') {
          return { value: Reflect.apply(target, undefined, hasArg ? [arg] : []), forceHandle: false };
        }
        const prop = target.value;
        if (!hasArg) {
          if (typeof prop === 'function') {
            return { value: Reflect.apply(prop, target, []), forceHandle: false };
          }
          return { value: prop, forceHandle: false };
        }
        if (typeof prop === 'function') {
          return { value: Reflect.apply(prop, target, [arg]), forceHandle: false };
        }
        target.value = arg;
        return { value: arg, forceHandle: false };
      }
      default:
        throw new BridgeError('WebJSProtocolError', 'unknown op ' + op);
      }
    }

    function allocReplyToken() {
      let tries = 0;
      while (pendingReplies.has(nextReplyToken)) {
        nextReplyToken = nextReplyToken >= MAX_HANDLE_ID ? 1 : nextReplyToken + 1;
        if (++tries > maxPendingReplies + 2) return 0;
      }
      const tok = nextReplyToken;
      nextReplyToken = nextReplyToken >= MAX_HANDLE_ID ? 1 : nextReplyToken + 1;
      return tok;
    }

    function dropReplyToken(token) {
      const entry = pendingReplies.get(token);
      if (!entry) return false;
      pendingReplies.delete(token);
      if (entry.handles) {
        for (const id of entry.handles) {
          deleteHandle(id);
        }
      }
      return true;
    }

    function claimReplyToken(token) {
      if (!pendingReplies.has(token)) return false;
      pendingReplies.delete(token);
      return true;
    }

    function dropAllReplies() {
      for (const entry of pendingReplies.values()) {
        if (entry.handles) {
          for (const id of entry.handles) {
            deleteHandle(id);
          }
        }
      }
      pendingReplies.clear();
      pendingOverflows.clear();
      lastReplyToken = 0;
    }

    function invokeToken(reqView) {
      if (gone) return -2;
      // Evict oldest abandoned/unclaimed pending replies so suspended callers
      // can never lock out the bridge for the rest of the epoch.
      while (pendingReplies.size >= maxPendingReplies) {
        const oldest = pendingReplies.keys().next().value;
        if (oldest === undefined) break;
        dropReplyToken(oldest);
      }
      const token = allocReplyToken();
      if (!token) return -3;
      const minted = [];
      let bytes;
      let replyHandles = null;
      inInvoke++;
      try {
        const res = execute(reqView);
        const w = new Writer(64);
        w.u8(STATUS_OK);
        if (res.rawBytes) {
          w.u8(TAG_BYTES);
          w.u32(res.value.length);
          w.bytes(res.value);
        } else {
          try {
            encodeValue(w, res.value, minted, res.forceHandle, 0, null, null, 'WebJSHandleError');
            if (res.overflowToken) pendingOverflows.delete(res.overflowToken);
          } catch (encErr) {
            if (encErr instanceof BridgeError && encErr.name === 'WebJSHandleError') {
              for (const id of minted) deleteHandle(id);
              minted.length = 0;
              if (res.overflowToken) {
                if (res.finalOverflowAttempt) {
                  pendingOverflows.delete(res.overflowToken);
                  throw encErr;
                }
                throw new BridgeError('WebJSHandleOverflow', res.overflowToken + ':' + encErr.message);
              }
              const ovTok = stashOverflow(res.value, res.forceHandle);
              if (ovTok) {
                throw new BridgeError('WebJSHandleOverflow', ovTok + ':' + encErr.message);
              }
            }
            if (res.overflowToken) pendingOverflows.delete(res.overflowToken);
            throw encErr;
          }
        }
        bytes = w.finish();
        replyHandles = minted.length ? minted : null;
      } catch (e) {
        // Release any handles minted before the exception
        for (const id of minted) {
          deleteHandle(id);
        }
        const isObj = e !== null && (typeof e === 'object' || typeof e === 'function');
        const isBridge = e instanceof BridgeError;
        const fallbackName = isBridge ? 'WebJSError' : 'Error';
        const rawName = isObj ? safeProp(e, 'name') : undefined;
        const name = rawName ? safeString(rawName, fallbackName) : fallbackName;
        const rawMsg = isObj ? safeProp(e, 'message') : undefined;
        const msg = (rawMsg !== undefined && rawMsg !== '') ? safeString(rawMsg, name) : safeString(e, name);
        bytes = encodeError(isBridge ? STATUS_BRIDGE_ERROR : STATUS_JS_ERROR, name, msg);
        replyHandles = null;
      } finally {
        inInvoke--;
      }
      pendingReplies.set(token, { bytes, handles: replyHandles });
      lastReplyToken = token;
      return { token, size: bytes.length, hasHandles: !!replyHandles };
    }

    function copyReplyToken(destView, token, deferClaim = false) {
      const entry = pendingReplies.get(token);
      if (!entry) return -3;
      if (!entry.bytes || !destView || destView.length < entry.bytes.length) {
        dropReplyToken(token);
        return -1;
      }
      const len = entry.bytes.length;
      destView.set(entry.bytes, 0);
      entry.bytes = null;
      if (!deferClaim || !entry.handles) {
        pendingReplies.delete(token);
      }
      return len;
    }

    const service = {
      get isAvailable() { return !gone; },
      get epoch() { return epoch; },
      get handleCount() { return handles.size; },
      get listenerCount() { return listeners.size; },
      get queuedEventCount() { return totalQueued; },
      get droppedEventCount() { return droppedEvents; },
      get pendingReplyCount() { return pendingReplies.size; },
      get pendingOverflowCount() { return pendingOverflows.size; },
      get totalAllocated() { return totalAllocated; },
      get totalReleased() { return totalReleased; },
      get gone() { return gone; },

      // Wait until the image opens the JS bridge (epoch > 0), or reject on shutdown / timeout
      whenOpen(timeoutMs = 30000) {
        if (epoch > 0 && !gone) return Promise.resolve(epoch);
        if (gone) return Promise.reject(namedError('VMExitedError', 'the VM stopped before the JS bridge opened'));
        return new Promise((resolve, reject) => {
          const entry = { resolve, reject, timer: 0 };
          if (timeoutMs > 0) {
            entry.timer = setTimeout(() => {
              const i = openWaiters.indexOf(entry);
              if (i >= 0) openWaiters.splice(i, 1);
              reject(namedError('TimeoutError', 'JS bridge did not open within ' + timeoutMs + ' ms'));
            }, timeoutMs);
          }
          openWaiters.push(entry);
        });
      },

      // ---- Primitives (WebJSPlugin.c): synchronous, never throw

      open(semIdx) {
        if (gone) return 0;
        dropAllReplies();
        removeAllListeners();
        clearEventQueue();
        clearHandles();
        semaphoreIndex = semIdx | 0;
        signalled = false;
        if (!semaphoreIndex) {
          epoch = 0;
          return 1;
        }
        nextEpoch = nextEpoch >= MAX_EPOCH ? 1 : nextEpoch + 1;
        epoch = nextEpoch;
        settleOpenWaiters(null, epoch);
        return epoch;
      },

      invokeToken,
      copyReplyToken,
      claimReplyToken,
      dropReplyToken,
      setListenerPaused,

      // Direct JS convenience wrappers (keyed on lastReplyToken when token omitted)
      invoke(reqView) {
        const res = invokeToken(reqView);
        return typeof res === 'number' ? res : res.size;
      },

      copyReply(destView, deferClaimOrToken = false, deferClaim = false) {
        if (typeof deferClaimOrToken === 'number') {
          return copyReplyToken(destView, deferClaimOrToken, !!deferClaim);
        }
        return copyReplyToken(destView, lastReplyToken, !!deferClaimOrToken);
      },

      claimReply(token) {
        return claimReplyToken(token === undefined ? lastReplyToken : token);
      },

      dropReply(token) {
        return dropReplyToken(token === undefined ? lastReplyToken : token);
      },

      release(handleId, reqEpoch) {
        if (gone || !epoch || reqEpoch !== epoch || handleId <= 0) return 0;
        if (!deleteHandle(handleId)) return 0;
        imageReleased++;
        if (handles.size - queuedEventHandles < gcThreshold) {
          fullGcBackoffMs = gcMinFullIntervalMs;
          releasedAtLastFullGc = imageReleased;
        }
        return 1;
      },

      nextEventSize(controlOnly = false) {
        if (gone || !semaphoreIndex) {
          signalled = false;
          return -1;
        }
        if (goneListeners.length > 0 || gcRequested) return CONTROL_RECORD_SIZE;
        if (!controlOnly && deliverableEvents > 0) return EVENT_RECORD_SIZE;
        signalled = false;
        return -1;
      },

      nextEvent(destView, controlOnly = false) {
        if (gone || !semaphoreIndex) return -1;
        if (!destView || destView.length < CONTROL_RECORD_SIZE) return -1;
        const v = new DataView(destView.buffer, destView.byteOffset, destView.byteLength);
        if (goneListeners.length > 0) {
          const g = goneListeners.shift();
          v.setUint32(0, g.listenerId >>> 0, true);
          v.setUint32(4, 0, true);
          v.setUint32(8, g.epoch >>> 0, true);
          destView[12] = EVENT_FLAG_GONE;
          return CONTROL_RECORD_SIZE;
        }
        if (gcRequested) {
          const flag = gcRequested;
          gcRequested = 0;
          v.setUint32(0, 0, true);
          v.setUint32(4, 0, true);
          v.setUint32(8, epoch >>> 0, true);
          destView[12] = flag & 0xff;
          return CONTROL_RECORD_SIZE;
        }
        if (controlOnly || deliverableEvents <= 0) return -1;
        if (destView.length < EVENT_RECORD_SIZE) return -1;
        advanceEventHead();
        let ev = null;
        if (pausedListeners.size === 0) {
          if (eventHead < events.length) {
            ev = events[eventHead];
            events[eventHead++] = null;
          }
        } else {
          for (let i = eventHead; i < events.length; i++) {
            const cand = events[i];
            if (cand !== null && !pausedListeners.has(cand.listenerId)) {
              ev = cand;
              events[i] = null;
              break;
            }
          }
        }
        if (!ev) {
          deliverableEvents = 0;
          return -1;
        }
        const hCount = (ev.eventHandle ? 1 : 0) + (ev.targetHandle ? 1 : 0);
        queuedEventHandles = Math.max(0, queuedEventHandles - hCount);
        decListenerQueued(ev.listenerId);
        compactEventsIfNeeded();
        v.setUint32(0, ev.listenerId >>> 0, true);
        v.setUint32(4, ev.eventHandle >>> 0, true);
        v.setUint32(8, ev.epoch >>> 0, true);
        destView[12] = ev.onceFired ? EVENT_FLAG_ONCE : 0;
        v.setUint32(13, (ev.targetHandle || 0) >>> 0, true);
        return EVENT_RECORD_SIZE;
      },

      dropNextEvent() {
        if (gone || !semaphoreIndex || totalQueued <= 0) return 0;
        advanceEventHead();
        if (eventHead >= events.length) return 0;
        const ev = events[eventHead];
        events[eventHead++] = null;
        if (ev) {
          releaseQueuedEventHandles(ev);
          decListenerQueued(ev.listenerId);
        }
        compactEventsIfNeeded();
        return ev ? 1 : 0;
      },

      // ---- pharoHost service interface
      networkOff() {},
      shutdown() {
        if (gone) return;
        gone = true;
        dropAllReplies();
        removeAllListeners();
        clearEventQueue();
        clearHandles();
        semaphoreIndex = 0;
        epoch = 0;
        signalled = false;
        settleOpenWaiters(namedError('VMExitedError', 'the VM stopped before the JS bridge opened'));
      },
    };
    return service;
  }

  function attach(mod, enableOpts) {
    if (!mod || !mod['pharoHost'] || !enableOpts) return null;
    const opts = typeof enableOpts === 'object' ? Object.assign({}, enableOpts) : {};
    opts.signal = index => mod['pharoHost'].signal(index);
    const svc = create(opts);
    mod['webJS'] = svc;
    mod['pharoHost'].add(svc);
    return svc;
  }

  return {
    buildId: BUILD_ID,
    create,
    attach,
    TAG_NULL, TAG_UNDEFINED, TAG_FALSE, TAG_TRUE, TAG_INT32, TAG_FLOAT64,
    TAG_STRING, TAG_HANDLE, TAG_ARRAY, TAG_BYTES, TAG_INT64, TAG_DICT,
    OP_GET, OP_SET, OP_DELETE, OP_HAS, OP_CALL_METHOD, OP_APPLY, OP_NEW,
    OP_EVAL, OP_SAME, OP_TYPEOF, OP_INSTANCEOF, OP_KEYS, OP_DNU1,
    OP_TO_STRING, OP_AS_BYTES, OP_ADD_LISTENER, OP_REMOVE_LISTENER, OP_STATS,
    OP_REMOVE_TARGET_LISTENERS, OP_VALUE, OP_FINISH_OVERFLOW, OP_DROP_OVERFLOW, OP_DNU0,
    STATUS_OK, STATUS_JS_ERROR, STATUS_BRIDGE_ERROR,
    CONTROL_RECORD_SIZE, EVENT_RECORD_SIZE, EVENT_FLAG_ONCE, EVENT_FLAG_GONE, EVENT_FLAG_GC, EVENT_FLAG_FULL_GC,
    LISTENER_FLAG_NO_TARGET,
  };
})();

// Opt-in only: Workers (Console, World, Notebook) and CLI never set enableWebJS.
if (typeof Module !== 'undefined' && Module['pharoHost'] && Module['enableWebJS']) {
  PharoWebJS.attach(Module, Module['enableWebJS']);
}
if (typeof module === 'object' && module.exports) {
  module.exports = PharoWebJS;
} else if (typeof self !== 'undefined') {
  self.PharoWebJS = PharoWebJS;
  if (PharoWebJS.buildId && PharoWebJS.buildId !== '@' + 'BUILD@') {
    if (!self.__PharoWebJSByBuild || typeof self.__PharoWebJSByBuild !== 'object') {
      self.__PharoWebJSByBuild = Object.create(null);
    }
    self.__PharoWebJSByBuild[PharoWebJS.buildId] = PharoWebJS;
  }
}
