// web-channel.js - --pre-js of both Pharo VMs on wasm: the command channel
// (experimental)
//
// JavaScript calls into the running image and gets a Promise of the answer:
//
//   Module.webChannel.call(bytes, {timeoutMs, signal}) -> Promise<{status, bytes}>
//
// The bytes are the request, opaque here (the clients send JSON, see
// web/channel-client.js); the image answers a status and bytes.  The
// requests wait in a queue of this service until the image takes them, so
// no C memory holds them; the image registers an external semaphore with
// primitiveChannelOpen of the WebHostPlugin, which this service signals when
// the queue gets a message while the image is not draining it.  The
// dispatcher of the image (st/web-channel.st) waits on that semaphore, takes
// every message there is (primitiveChannelNext) and answers each call with
// primitiveChannelReply.  Nothing polls: an idle image sleeps.  The image
// takes the calls as they come, and runs at most so many at once itself, so
// that its quick calls (#now) never wait behind its slow ones.
//
// A message the image takes is a record, whose header this service writes,
// never the caller:
//   byte 0     kind: 1 call, 2 cancel (3 and 4 are reserved: the answer of a
//              call of the image, an event)
//   byte 1     format of the bytes: 0 JSON (UTF-8); the others are reserved
//   byte 2     origin: 1 the page (or node: whoever holds Module), 2 another
//              VM (reserved for the mailbox: the image's handlers say which
//              origins they serve)
//   byte 3     0 (reserved)
//   bytes 4-7  id, little endian
//   then the bytes of the call.
//
// An epoch numbers each opening of the channel (it starts at random, so that
// the epochs of two VMs differ too): the image answers a call with the epoch
// in which it took it, and an answer of another epoch reaches nobody.  So a
// process of an image saved while it ran a call can never answer a call of
// the VM that boots the image again, whose ids start again at 1.  When the
// image closes the channel, or opens it again, the calls that it took and
// did not answer are rejected (ChannelClosedError), and when it closes it,
// the calls it did not take too.  Until the image opens the channel the
// first time, the calls wait for it (whenOpen(ms) says when, timeoutMs
// bounds a call); once it closed it, new calls reject at once
// (ChannelClosedError), until it opens it again.
//
// A call is rejected, never left pending, when
//   - its timeout runs out (TimeoutError), or its AbortSignal aborts
//     (AbortError): a call the image took is cancelled in the image too;
//   - the queue holds MAX_QUEUED calls the image did not take (BusyError),
//     or the call is larger than maxRequestBytes (TooLargeError), or the
//     image cannot allocate it (NoMemoryError);
//   - the image closes the channel, or opens it again after it took the
//     call, or closed it before the call (ChannelClosedError);
//   - the VM is gone (exit, crash: shutdown() of host-events.js)
//     (VMExitedError).
// whenOpen(ms) rejects with NoChannelError when the image does not open the
// channel in time; watch(f) calls f() after the image opened or closed the
// channel, and after the shutdown (later, never inside a primitive: f reads
// isOpen, epoch and gone).  The image's own failures are statuses of an
// answer (the client turns them into rejections).
//
// The methods the primitives call are synchronous, never throw and never
// call the VM.  A plain script as host-events.js: a node test evaluates it
// alone.

var PharoWebChannel = (() => {
  const CALL = 1, CANCEL = 2;
  const FORMAT_JSON = 0;
  // (no prototype: 'toString', say, is no origin)
  const ORIGINS = Object.freeze(Object.assign(Object.create(null), { page: 1, vm: 2 }));
  const HEADER = 8;
  const MAX_QUEUED = 10000;
  const MAX_REQUEST_BYTES = 16 * 1024 * 1024;
  const MAX_TIMEOUT_MS = 0x7fffffff;      // setTimeout's limit (2^31 - 1)
  const MAX_EPOCH = 0x3fffffff;

  function error(name, message) {
    const e = new Error(message);
    e.name = name;
    return e;
  }
  function randomEpoch() {
    try {
      if (typeof crypto !== 'undefined' && crypto.getRandomValues) {
        const a = new Uint32Array(1);
        crypto.getRandomValues(a);
        return a[0] % MAX_EPOCH;
      }
    } catch (e) {}
    return Math.floor(Math.random() * MAX_EPOCH);
  }
  function asBytes(bytes) {
    if (bytes instanceof Uint8Array) return bytes;
    if (bytes instanceof ArrayBuffer) return new Uint8Array(bytes);
    if (ArrayBuffer.isView(bytes)) return new Uint8Array(bytes.buffer, bytes.byteOffset, bytes.byteLength);
    return null;
  }
  // a timeout in ms, or 0 for none: setTimeout fires at once beyond 2^31 - 1
  function timeoutOf(ms) {
    const t = Number(ms);
    if (!(t > 0) || t === Infinity) return 0;
    return Math.min(Math.ceil(t), MAX_TIMEOUT_MS);
  }

  function create({ signal, setTimer = setTimeout, clearTimer = clearTimeout, maxRequestBytes = MAX_REQUEST_BYTES }) {
    let index = 0;              // the semaphore of the image, 0 while closed
    let epoch = 0;              // the epoch of this opening, 0 while closed
    let nextEpoch = randomEpoch();
    let signalled = false;      // signalled, and the image did not find the queue empty since
    let gone = false;
    let closed = false;         // the image closed the channel it had opened
    let lastId = 0;
    // the calls not taken, in order: a queue with a head index; a call
    // dropped while queued is only marked (dropped), and skipped
    let queue = [], head = 0, queued = 0;
    // the cancels of calls taken: they come first (a queue with a head index too)
    let cancels = [], cancelHead = 0;
    const pending = new Map();  // id -> {resolve, reject, timer, abort, taken, epoch, message}
    const openWaiters = new Set();
    let opened = 0;             // how many times the image opened it
    const watchers = new Set();

    // tell the watchers, after the primitive (a microtask: the slice ends
    // first); what one throws is its own
    function changed() {
      if (!watchers.size) return;
      Promise.resolve().then(() => {
        for (const f of [...watchers]) { try { f(); } catch (e) { /* the watcher's */ } }
      });
    }

    function hasWork() { return cancelHead < cancels.length || queued > 0; }
    function wake() {
      if (!index || signalled || !hasWork()) return;
      signalled = true;
      if (!signal(index)) signalled = false;
    }
    function first() {
      while (head < queue.length && queue[head].dropped) queue[head++] = undefined;
      if (head > 1024 && head * 2 > queue.length) { queue = queue.slice(head); head = 0; }
      return head < queue.length ? queue[head] : null;
    }
    function shift() {
      const m = first();
      if (!m) return null;
      queue[head++] = undefined;
      queued--;
      return m;
    }
    function settle(id, f) {
      const p = pending.get(id);
      if (!p) return false;
      pending.delete(id);
      if (p.timer) clearTimer(p.timer);
      if (p.abort) p.abort();
      f(p);
      return true;
    }
    // drop the call: forget it while queued, else tell the image
    function drop(id, why) {
      const p = pending.get(id);
      if (!p) return false;
      if (!p.taken) {
        if (p.message && !p.message.dropped) {
          p.message.dropped = true;
          p.message.bytes = null;
          queued--;
          // calls that time out while the image does not take any: keep
          // the dropped ones from piling up (amortized O(1))
          if (queue.length - head > 2 * queued + 1024) { queue = queue.slice(head).filter(m => !m.dropped); head = 0; }
        }
      } else if (p.epoch === epoch && index) {
        cancels.push({ kind: CANCEL, id, bytes: null, origin: 0, format: 0 });
        wake();
      }
      return settle(id, q => q.reject(why));
    }
    // reject the calls that the image took, which it will never answer
    function forgetTaken(name, message) {
      cancels = []; cancelHead = 0;
      for (const [id, p] of [...pending]) if (p.taken) settle(id, q => q.reject(error(name, message)));
    }
    // the next message: the cancels first
    function peek() { return cancelHead < cancels.length ? cancels[cancelHead] : first(); }
    function take() {
      if (cancelHead >= cancels.length) return shift();
      const m = cancels[cancelHead];
      cancels[cancelHead++] = undefined;
      if (cancelHead === cancels.length) { cancels = []; cancelHead = 0; }
      else if (cancelHead > 1024 && cancelHead * 2 > cancels.length) { cancels = cancels.slice(cancelHead); cancelHead = 0; }
      return m;
    }
    function sizeOf(m) { return HEADER + (m.bytes ? m.bytes.length : 0); }

    function call(bytes, o = {}) {
      if (gone) return Promise.reject(error('VMExitedError', 'the VM is not running'));
      if (closed) return Promise.reject(error('ChannelClosedError', 'the image closed the command channel'));
      const data = asBytes(bytes);
      if (!data) return Promise.reject(error('TypeError', 'a call is bytes: a Uint8Array or an ArrayBuffer'));
      if (data.length > maxRequestBytes)
        return Promise.reject(error('TooLargeError', `a call of ${data.length} bytes, more than ${maxRequestBytes}`));
      const origin = o.origin === undefined ? ORIGINS.page : typeof o.origin === 'string' ? ORIGINS[o.origin] : undefined;
      if (!origin) return Promise.reject(error('TypeError', 'origin is page or vm, not ' + String(o.origin)));
      if (queued >= MAX_QUEUED) return Promise.reject(error('BusyError', 'the image takes no more calls for now'));
      if (o.signal && o.signal.aborted) return Promise.reject(error('AbortError', 'the call was aborted'));
      do lastId = lastId >= 0x7fffffff ? 1 : lastId + 1; while (pending.has(lastId));
      const id = lastId;
      const timeoutMs = timeoutOf(o.timeoutMs);
      return new Promise((resolve, reject) => {
        const message = { kind: CALL, id, bytes: data, origin, format: FORMAT_JSON, dropped: false };
        const p = { resolve, reject, timer: null, abort: null, taken: false, epoch: 0, message };
        pending.set(id, p);
        if (timeoutMs)
          p.timer = setTimer(() => { p.timer = null; drop(id, error('TimeoutError', 'no answer after ' + timeoutMs + ' ms')); }, timeoutMs);
        if (o.signal) {
          // (once: the signal forgets the listener itself, and removing it
          // here would cost a scan of all its listeners for each call)
          const onAbort = () => { p.abort = null; drop(id, error('AbortError', 'the call was aborted')); };
          o.signal.addEventListener('abort', onAbort, { once: true });
          p.abort = () => o.signal.removeEventListener('abort', onAbort);
        }
        if (o.onId) o.onId(id);
        queue.push(message);
        queued++;
        wake();
      });
    }

    return {
      call,
      cancel: id => drop(id, error('AbortError', 'the call was cancelled')),
      // whether the image opened the channel; whenOpen() resolves once it does
      get isOpen() { return index !== 0; },
      // whether the image closed the channel it had opened (calls reject)
      get isClosed() { return closed; },
      get opened() { return opened; },
      get epoch() { return epoch; },
      get pendingCount() { return pending.size; },
      get queuedCount() { return queued; },
      get gone() { return gone; },
      // f() after every opening and closing, and after the shutdown; answers
      // a function that forgets f
      watch(f) {
        watchers.add(f);
        return () => watchers.delete(f);
      },
      whenOpen(timeoutMs) {
        if (index) return Promise.resolve();
        if (gone) return Promise.reject(error('VMExitedError', 'the VM is not running'));
        return new Promise((resolve, reject) => {
          const w = { resolve, reject, timer: null };
          const t = timeoutOf(timeoutMs);
          if (t) w.timer = setTimer(() => {
            openWaiters.delete(w);
            reject(error('NoChannelError', 'the image did not open the command channel in ' + t + ' ms'));
          }, t);
          openWaiters.add(w);
        });
      },

      // ---- the primitives (WebHostPlugin.c): synchronous, never throw

      // the image registers its semaphore: answer the epoch of this opening
      // (> 0); 0 closes the channel, and answers 1; 0 when the VM is gone
      open(semaphoreIndex) {
        if (gone) return 0;
        const was = epoch;
        index = semaphoreIndex | 0;
        signalled = false;
        if (!index) {
          // closed: nobody answers the calls, taken or not
          if (was) {
            queue = []; head = 0; queued = 0;
            cancels = []; cancelHead = 0;
            for (const id of [...pending.keys()])
              settle(id, p => p.reject(error('ChannelClosedError', 'the image closed the command channel')));
          }
          epoch = 0;
          if (was) { closed = true; changed(); }
          return 1;
        }
        if (was) forgetTaken('ChannelClosedError', 'the image opened the command channel again');
        closed = false;
        opened++;
        nextEpoch = nextEpoch >= MAX_EPOCH ? 1 : nextEpoch + 1;
        epoch = nextEpoch;
        for (const w of [...openWaiters]) { openWaiters.delete(w); if (w.timer) clearTimer(w.timer); w.resolve(); }
        wake();
        changed();
        return epoch;
      },
      // the size of the next record, -1 when there is none, which ends the
      // drain: the next message signals again
      nextSize() {
        const m = index ? peek() : null;
        if (!m) { signalled = false; return -1; }
        return sizeOf(m);
      },
      // copy the next record into dest (a Uint8Array of nextSize()) and take
      // it.  -1 when there is none, or dest cannot hold it: the call is then
      // rejected (ChannelError), so that the image goes on with the next
      next(dest) {
        const m = index ? take() : null;
        if (!m) return -1;
        const size = sizeOf(m);
        if (!dest || dest.length < size) {
          if (m.kind === CALL) settle(m.id, p => p.reject(error('ChannelError', 'the image could not take the call')));
          return -1;
        }
        dest[0] = m.kind;
        dest[1] = m.format;
        dest[2] = m.origin;
        dest[3] = 0;
        dest[4] = m.id & 255; dest[5] = (m.id >>> 8) & 255; dest[6] = (m.id >>> 16) & 255; dest[7] = (m.id >>> 24) & 255;
        if (m.bytes) dest.set(m.bytes, HEADER);
        if (m.kind === CALL) {
          const p = pending.get(m.id);
          if (p) { p.taken = true; p.epoch = epoch; p.message = null; }
        }
        return size;
      },
      // the image cannot allocate the next record (size bytes): reject its
      // call (NoMemoryError) and forget it
      dropNext(size) {
        const m = index ? take() : null;
        if (!m) return 0;
        if (m.kind === CALL)
          settle(m.id, p => p.reject(error('NoMemoryError', `the image has no room for a call of ${size} bytes`)));
        return 1;
      },
      // the answer of the call id that the image took in epoch e: 1, or 0
      // when nobody waits for it any more (or it is of another epoch)
      reply(id, e, status, bytes) {
        if (!epoch || e !== epoch) return 0;
        const p = pending.get(id);
        if (!p || !p.taken || p.epoch !== e) return 0;
        return settle(id, q => q.resolve({ status, bytes })) ? 1 : 0;
      },

      // ---- the services of pharoHost
      networkOff() {},
      shutdown() {
        if (gone) return;
        gone = true;
        index = 0;
        epoch = 0;
        queue = []; head = 0; queued = 0;
        cancels = []; cancelHead = 0;
        const e = () => error('VMExitedError', 'the VM is gone');
        for (const id of [...pending.keys()]) settle(id, p => p.reject(e()));
        for (const w of [...openWaiters]) { openWaiters.delete(w); if (w.timer) clearTimer(w.timer); w.reject(e()); }
        changed();
      },
    };
  }

  return { create, CALL, CANCEL, HEADER, ORIGINS, FORMAT_JSON, MAX_QUEUED, MAX_REQUEST_BYTES, MAX_TIMEOUT_MS };
})();

if (typeof Module !== 'undefined' && Module['pharoHost']) {
  Module['webChannel'] = PharoWebChannel.create({
    signal: index => Module['pharoHost'].signal(index),
  });
  Module['pharoHost'].add(Module['webChannel']);
}
