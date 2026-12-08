// web-channel.js - --pre-js of both Pharo VMs on wasm: the command channel (SPIKE)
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
// the messages one by one (primitiveChannelNext) and answers each call with
// primitiveChannelReply.  Nothing polls: an idle image sleeps.
//
// A message the image takes is a record: kind (1 byte: 1 call, 2 cancel),
// id (4 bytes, little endian), then the bytes of the call.
//
// A call is rejected, never left pending, when
//   - its timeout runs out (TimeoutError), or its AbortSignal aborts
//     (AbortError): a call the image took is cancelled in the image too;
//   - the queue holds MAX_QUEUED calls the image did not take (BusyError);
//   - the VM is gone (exit, crash: shutdown() of host-events.js), or the
//     image never opens the channel before openTimeoutMs (NoChannelError).
// The image's own failures are statuses of an answer (the client turns them
// into rejections).
//
// The methods the primitives call are synchronous, never throw and never
// call the VM.  A plain script as host-events.js: a node test evaluates it
// alone.

var PharoWebChannel = (() => {
  const CALL = 1, CANCEL = 2;
  const MAX_QUEUED = 10000;

  function error(name, message) {
    const e = new Error(message);
    e.name = name;
    return e;
  }

  function create({ signal, setTimer = setTimeout, clearTimer = clearTimeout }) {
    let index = 0;              // the semaphore of the image, 0 while closed
    let signalled = false;      // signalled, and the image did not find the queue empty since
    let gone = false;
    let lastId = 0;
    const queue = [];           // the calls not taken: {kind, id, bytes}, in order
    const cancels = [];         // the cancels of calls taken: they come first
    const pending = new Map();  // id -> {resolve, reject, timer, taken}
    const openWaiters = [];
    let opened = 0;             // how many times the image opened it

    function wake() {
      if (!index || signalled || !(queue.length || cancels.length)) return;
      signalled = true;
      if (!signal(index)) signalled = false;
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
        const at = queue.findIndex(m => m.id === id);
        if (at >= 0) queue.splice(at, 1);
      } else {
        cancels.push({ kind: CANCEL, id, bytes: null });
        wake();
      }
      return settle(id, q => q.reject(why));
    }

    function call(bytes, o = {}) {
      if (gone) return Promise.reject(error('VMExitedError', 'the VM is not running'));
      if (queue.length >= MAX_QUEUED) return Promise.reject(error('BusyError', 'the image takes no more calls for now'));
      if (o.signal && o.signal.aborted) return Promise.reject(error('AbortError', 'the call was aborted'));
      do lastId = lastId >= 0x7fffffff ? 1 : lastId + 1; while (pending.has(lastId));
      const id = lastId;
      return new Promise((resolve, reject) => {
        const p = { resolve, reject, timer: null, abort: null, taken: false, id };
        pending.set(id, p);
        if (o.timeoutMs > 0)
          p.timer = setTimer(() => { p.timer = null; drop(id, error('TimeoutError', 'no answer after ' + o.timeoutMs + ' ms')); }, o.timeoutMs);
        if (o.signal) {
          const onAbort = () => drop(id, error('AbortError', 'the call was aborted'));
          o.signal.addEventListener('abort', onAbort, { once: true });
          p.abort = () => o.signal.removeEventListener('abort', onAbort);
        }
        if (o.onId) o.onId(id);
        queue.push({ kind: CALL, id, bytes: bytes instanceof Uint8Array ? bytes : new Uint8Array(bytes) });
        wake();
      });
    }

    return {
      call,
      cancel: id => drop(id, error('AbortError', 'the call was cancelled')),
      // whether the image opened the channel; whenOpen() resolves once it does
      get isOpen() { return index !== 0; },
      get opened() { return opened; },
      get pendingCount() { return pending.size; },
      whenOpen(timeoutMs) {
        if (index) return Promise.resolve();
        if (gone) return Promise.reject(error('VMExitedError', 'the VM is not running'));
        return new Promise((resolve, reject) => {
          const w = { resolve, reject, timer: null };
          if (timeoutMs > 0) w.timer = setTimer(() => {
            const at = openWaiters.indexOf(w);
            if (at >= 0) openWaiters.splice(at, 1);
            reject(error('NoChannelError', 'the image did not open the command channel in ' + timeoutMs + ' ms'));
          }, timeoutMs);
          openWaiters.push(w);
        });
      },

      // ---- the primitives (WebHostPlugin.c): synchronous, never throw

      // the image registered its semaphore (0: it closes the channel)
      open(semaphoreIndex) {
        if (gone) return 0;
        index = semaphoreIndex | 0;
        signalled = false;
        if (index) {
          opened++;
          for (const w of openWaiters.splice(0)) { if (w.timer) clearTimer(w.timer); w.resolve(); }
          wake();
        }
        return 1;
      },
      // the size of the next record, -1 when there is none, which ends the
      // drain: the next message signals again.  The cancels come first; with
      // callsToo false (the image runs as many calls as it may), only they
      nextSize(callsToo) {
        const m = cancels.length ? cancels[0] : callsToo && queue.length ? queue[0] : null;
        if (!m) { signalled = false; return -1; }
        return 5 + (m.bytes ? m.bytes.length : 0);
      },
      // copy the next record into dest (a Uint8Array of nextSize()) and take it
      next(dest, callsToo) {
        const m = cancels.length ? cancels.shift() : callsToo && queue.length ? queue.shift() : null;
        if (!m) return -1;
        dest[0] = m.kind;
        dest[1] = m.id & 255; dest[2] = (m.id >>> 8) & 255; dest[3] = (m.id >>> 16) & 255; dest[4] = (m.id >>> 24) & 255;
        if (m.bytes) dest.set(m.bytes, 5);
        if (m.kind === CALL) {
          const p = pending.get(m.id);
          if (p) p.taken = true;
        }
        return 5 + (m.bytes ? m.bytes.length : 0);
      },
      // the answer of a call: 1, or 0 when nobody waits for it any more
      reply(id, status, bytes) {
        return settle(id, p => p.resolve({ status, bytes })) ? 1 : 0;
      },

      // ---- the services of pharoHost
      networkOff() {},
      shutdown() {
        if (gone) return;
        gone = true;
        index = 0;
        queue.length = 0;
        cancels.length = 0;
        const e = () => error('VMExitedError', 'the VM is gone');
        for (const id of [...pending.keys()]) settle(id, p => p.reject(e()));
        for (const w of openWaiters.splice(0)) { if (w.timer) clearTimer(w.timer); w.reject(e()); }
      },
    };
  }

  return { create, CALL, CANCEL, MAX_QUEUED };
})();

if (typeof Module !== 'undefined' && Module['pharoHost']) {
  Module['webChannel'] = PharoWebChannel.create({
    signal: index => Module['pharoHost'].signal(index),
  });
  Module['pharoHost'].add(Module['webChannel']);
}
