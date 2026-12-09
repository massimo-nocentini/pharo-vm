// channel-client.js - JSON calls into a Pharo VM through the command channel
// (experimental)
//
// UMD: a CommonJS module in node, the global PharoChannel on a page or in a
// worker.  The transport is bytes (packaging/emscripten/host/web-channel.js);
// this client sends {op, args} as JSON and turns the answer into a value or
// a rejection.  Over a driver (node, the main thread) and over a worker
// (vm-worker.js, from its page) it has the same surface:
//
//   const ch = PharoChannel.overDriver(drv);
//   const ch = PharoChannel.overWorker((m, transfer) => worker.postMessage(m, transfer));
//   //   ... and give every message of the worker to ch.handle(m) first
//   await ch.whenOpen(30000);                          // NoChannelError after 30 s
//   ch.isOpen;                                         // the image opened it
//   await ch.call('ping', 42);                         // 42
//   await ch.call('eval', '3 + 4', {timeoutMs: 5000, signal});
//   ch.pendingCount;                                   // the calls not settled
//
// call() never throws: whatever goes wrong is a rejection, the arguments
// that are not JSON (a BigInt, a cycle) included, which are refused before
// the call is anyone's.  The rejections: the name of the Error says why
//   HandlerError (or the class of the Smalltalk error: ZeroDivide, ...)
//                the handler raised it, or ProcessTerminated; e.detail is
//                {error, message}
//   BadRequest   the image could not read the call
//   NoHandler    no handler of that name in the image (for the page)
//   BusyError    too many calls run and wait in the image (or in the host)
//   SerializationError  the value of the handler is not JSON
//   TimeoutError, AbortError, VMExitedError, NoChannelError,
//   ChannelClosedError, TooLargeError, NoMemoryError
//                the transport (web-channel.js)
//   TypeError    the arguments are not JSON
//
// Over a worker, the worker says whether the image opened the channel
// (messages channel {open, epoch, gone}, which handle() takes, and which a
// channel message of the page asks for); timeouts and aborts reject at
// once on the page too, whatever the worker does, and fail() (the page's,
// when the worker failed, ended or was terminated) rejects every call and
// every whenOpen() that waits, and the calls made after it.
//
// The types (JSDoc; the API is experimental until the mailbox between VMs
// has used it):
//
/**
 * @typedef {object} PharoCallOptions
 * @property {number} [timeoutMs]   reject with TimeoutError (and cancel the
 *   call in the image) after this many ms; 0, a negative number, NaN or
 *   Infinity: no timeout; at most 2^31 - 1
 * @property {AbortSignal} [signal] reject with AbortError (and cancel the
 *   call in the image) when it aborts
 */
/**
 * An Error whose name says why a call failed (see above), with the error
 * of the image in detail when the image answered one.
 * @typedef {Error & {detail: (undefined|string|{error: string, message: string})}} PharoChannelError
 */
/**
 * The JSON client of one VM: overDriver(drv) and overWorker(post) give the
 * same surface; the worker's has handle(m), fail(message) and epoch too.
 * @typedef {object} PharoChannelClient
 * @property {(op: string, args?: any, options?: PharoCallOptions) => Promise<any>} call
 *   the JSON value of the handler named op of the image, given args (JSON);
 *   never throws: rejects with a PharoChannelError
 * @property {(ms?: number) => Promise<void>} whenOpen
 *   resolves once the image opened the channel; rejects with NoChannelError
 *   after ms (none: it waits), VMExitedError when the VM is gone
 * @property {boolean} isOpen        the image opened the channel
 * @property {number} pendingCount   the calls not settled
 * @property {number} [epoch]        (worker) the epoch of this opening, 0 when closed
 * @property {(m: any) => boolean} [handle]  (worker) give it every message of
 *   the worker: answers whether it was the channel's (reply, channel)
 * @property {(message?: string) => void} [fail] (worker) the worker is gone:
 *   reject what waits, and every call from now on (VMExitedError)
 */

(function (/** @type {any} */ root, factory) {
  if (typeof module === 'object' && module.exports) module.exports = factory();
  else root.PharoChannel = factory();
})(typeof self !== 'undefined' ? self : this, function () {
  'use strict';

  const encoder = new TextEncoder(), decoder = new TextDecoder();
  const NAMES = { 1: 'HandlerError', 2: 'BadRequest', 3: 'NoHandler', 4: 'ChannelError' };
  const MAX_TIMEOUT_MS = 0x7fffffff;    // setTimeout's limit (2^31 - 1)

  /** @param {string} op @param {*} [args] @returns {Uint8Array} the bytes of the call */
  function request(op, args) {
    return encoder.encode(JSON.stringify(args === undefined ? { op } : { op, args }));
  }
  /** @param {string} name @param {string} message @param {*} [detail] @returns {PharoChannelError} */
  function named(name, message, detail) {
    const e = /** @type {PharoChannelError} */ (new Error(message));
    e.name = name;
    if (detail !== undefined) e.detail = detail;
    return e;
  }
  // a timeout in ms, or 0 for none (as web-channel.js reads it)
  function timeoutOf(ms) {
    const t = Number(ms);
    if (!(t > 0) || t === Infinity) return 0;
    return Math.min(Math.ceil(t), MAX_TIMEOUT_MS);
  }
  // the answer of the image: the value (status 0), else a rejection named
  // after the error of the image ({error, message}: status 1 the handler's,
  // 2 BadRequest, 3 NoHandler, 4 the channel's own: BusyError,
  // SerializationError); an answer that is not JSON rejects too
  /** @param {number} status @param {Uint8Array} bytes @returns {*} the value, else throws */
  function decode(status, bytes) {
    const text = decoder.decode(bytes);
    let value, parsed = true;
    try { value = JSON.parse(text); } catch (e) { parsed = false; }
    if (status === 0) {
      if (!parsed) throw named('SerializationError', 'the answer is not JSON: ' + text.slice(0, 100));
      return value;
    }
    const detail = parsed && value && typeof value === 'object' ? value : undefined;
    const name = (detail && typeof detail.error === 'string' && detail.error) || NAMES[status] || 'ChannelError';
    const message = (detail && typeof detail.message === 'string' && detail.message) || name;
    throw named(name, message, detail !== undefined ? detail : text);
  }

  /**
   * The client of a VM that runs here (node, the main thread): drv.channel of vm-driver.js
   * @param {{channel: ?object}} drv
   * @returns {PharoChannelClient}
   */
  function overDriver(drv) {
    const channel = (drv && drv.channel) || null;
    const none = () => named('NoChannelError', 'this VM has no command channel');
    return {
      call(op, args, o = {}) {
        try {
          if (!channel) throw none();
          return channel.call(request(op, args), o).then(r => decode(r.status, r.bytes));
        } catch (e) { return Promise.reject(e); }
      },
      whenOpen(ms) {
        try { return channel ? channel.whenOpen(ms) : Promise.reject(none()); }
        catch (e) { return Promise.reject(e); }
      },
      get isOpen() { return !!channel && channel.isOpen; },
      get pendingCount() { return channel ? channel.pendingCount : 0; },
    };
  }

  /**
   * The client of a VM in a worker (vm-worker.js), from its page
   * @param {(m: object, transfer?: Transferable[]) => void} post  posts a message to the worker
   * @returns {PharoChannelClient}
   */
  function overWorker(post) {
    let lastId = 0, open = false, epoch = 0;
    let gone = null;                    // why the VM is gone, once it is
    const pending = new Map();          // id -> {resolve, reject, timer, done}
    const waiters = new Set();          // the whenOpen()s: {resolve, reject, timer}
    const send = (m, transfer) => { try { post(m, transfer); return true; } catch (e) { return false; } };

    function settle(id) {
      const p = pending.get(id);
      if (!p) return null;
      pending.delete(id);
      if (p.timer) clearTimeout(p.timer);
      if (p.done) p.done();
      return p;
    }
    // the page gives up the call: reject it now, and cancel it in the worker
    function giveUp(id, why) {
      const p = settle(id);
      if (!p) return;
      p.reject(why);
      send({ type: 'cancel', id });
    }
    function opened() {
      for (const w of [...waiters]) { waiters.delete(w); if (w.timer) clearTimeout(w.timer); w.resolve(); }
    }

    const client = {
      call(op, args, o = {}) {
        return new Promise((resolve, reject) => {
          if (gone !== null) throw named('VMExitedError', gone);
          if (o.signal && o.signal.aborted) throw named('AbortError', 'the call was aborted');
          const payload = request(op, args);   // (what is not JSON throws: no call yet)
          const id = lastId = lastId >= Number.MAX_SAFE_INTEGER ? 1 : lastId + 1;
          const timeoutMs = timeoutOf(o.timeoutMs);
          const p = { resolve, reject, timer: null, done: null };
          pending.set(id, p);
          try { post({ type: 'call', id, payload, timeoutMs }, [payload.buffer]); }
          catch (e) { pending.delete(id); throw e; }
          if (timeoutMs) p.timer = setTimeout(() => giveUp(id, named('TimeoutError', 'no answer after ' + timeoutMs + ' ms')), timeoutMs);
          if (o.signal) {
            const onAbort = () => { p.done = null; giveUp(id, named('AbortError', 'the call was aborted')); };
            o.signal.addEventListener('abort', onAbort, { once: true });
            p.done = () => o.signal.removeEventListener('abort', onAbort);
          }
        });
      },
      whenOpen(ms) {
        if (gone !== null) return Promise.reject(named('VMExitedError', gone));
        if (open) return Promise.resolve();
        return new Promise((resolve, reject) => {
          const w = { resolve, reject, timer: null };
          const t = timeoutOf(ms);
          if (t) w.timer = setTimeout(() => {
            waiters.delete(w);
            reject(named('NoChannelError', 'the image did not open the command channel in ' + t + ' ms'));
          }, t);
          waiters.add(w);
        });
      },
      get isOpen() { return open; },
      get epoch() { return epoch; },
      get pendingCount() { return pending.size; },
      // a message of the worker: answers whether it was the channel's
      handle(m) {
        if (!m || (m.type !== 'reply' && m.type !== 'channel')) return false;
        if (m.type === 'channel') {
          if (m.gone) client.fail('the VM is gone');
          else {
            open = !!m.open;
            epoch = open ? Number(m.epoch) || 0 : 0;
            if (open) opened();
          }
          return true;
        }
        const p = settle(m.id);
        if (!p) return true;
        if (m.error) p.reject(named(String(m.error.name || 'Error'), String(m.error.message || '')));
        else {
          try { p.resolve(decode(m.status, m.payload)); } catch (e) { p.reject(e); }
        }
        return true;
      },
      // the worker is gone (it failed, the VM ended, the page terminated or
      // replaced it): reject what waits, and every call from now on
      fail(message) {
        if (gone === null) gone = String(message || 'the VM is gone');
        open = false;
        epoch = 0;
        for (const id of [...pending.keys()]) settle(id).reject(named('VMExitedError', gone));
        for (const w of [...waiters]) { waiters.delete(w); if (w.timer) clearTimeout(w.timer); w.reject(named('VMExitedError', gone)); }
      },
    };
    // a client made after the worker said it: ask again (the worker queues
    // the question until it is ready)
    send({ type: 'channel' });
    return client;
  }

  return { overDriver, overWorker, request, decode };
});
