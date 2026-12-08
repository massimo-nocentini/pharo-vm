// channel-client.js - JSON calls into a Pharo VM through the command channel (SPIKE)
//
// UMD: a CommonJS module in node, the global PharoChannel on a page or in a
// worker.  The transport is bytes (packaging/emscripten/host/web-channel.js);
// this client sends {op, args} as JSON and turns the answer into a value or
// a rejection:
//
//   const ch = PharoChannel.overDriver(drv);           // node, the main thread
//   const ch = PharoChannel.overWorker(m => worker.postMessage(m));
//   //   ... and give every message of the worker to ch.handle(m) first
//   await ch.call('ping', 42);                         // 42
//   await ch.call('eval', '3 + 4', {timeoutMs: 5000, signal});
//
// The rejections: the name of the Error says why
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

(function (root, factory) {
  if (typeof module === 'object' && module.exports) module.exports = factory();
  else root.PharoChannel = factory();
})(typeof self !== 'undefined' ? self : this, function () {
  'use strict';

  const encoder = new TextEncoder(), decoder = new TextDecoder();
  const NAMES = { 1: 'HandlerError', 2: 'BadRequest', 3: 'NoHandler', 4: 'ChannelError' };

  function request(op, args) {
    return encoder.encode(JSON.stringify(args === undefined ? { op } : { op, args }));
  }
  function named(name, message, detail) {
    const e = new Error(message);
    e.name = name;
    if (detail !== undefined) e.detail = detail;
    return e;
  }
  // the answer of the image: the value (status 0), else a rejection named
  // after the error of the image ({error, message}: status 1 the handler's,
  // 2 BadRequest, 3 NoHandler, 4 the channel's own: BusyError,
  // SerializationError); an answer that is not JSON rejects too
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

  function overDriver(drv) {
    const channel = drv.channel;
    if (!channel) throw new Error('this VM has no command channel');
    return {
      call(op, args, o = {}) {
        return channel.call(request(op, args), o).then(r => decode(r.status, r.bytes));
      },
      whenOpen: ms => channel.whenOpen(ms),
      get isOpen() { return channel.isOpen; },
    };
  }

  function overWorker(post) {
    let lastId = 0;
    const pending = new Map();
    return {
      call(op, args, o = {}) {
        const id = ++lastId;
        return new Promise((resolve, reject) => {
          if (o.signal && o.signal.aborted) { reject(named('AbortError', 'the call was aborted')); return; }
          const p = { resolve, reject, done: null };
          pending.set(id, p);
          if (o.signal) {
            const onAbort = () => post({ type: 'cancel', id });
            o.signal.addEventListener('abort', onAbort, { once: true });
            p.done = () => o.signal.removeEventListener('abort', onAbort);
          }
          post({ type: 'call', id, payload: request(op, args), timeoutMs: o.timeoutMs || 0 });
        });
      },
      // a message of the worker: answers whether it was a reply
      handle(m) {
        if (!m || m.type !== 'reply') return false;
        const p = pending.get(m.id);
        if (!p) return true;
        pending.delete(m.id);
        if (p.done) p.done();
        if (m.error) p.reject(named(m.error.name, m.error.message));
        else {
          try { p.resolve(decode(m.status, m.payload)); } catch (e) { p.reject(e); }
        }
        return true;
      },
      // the worker is gone (terminated, replaced): reject what waits
      fail(message) {
        for (const [id, p] of pending) {
          pending.delete(id);
          if (p.done) p.done();
          p.reject(named('VMExitedError', message || 'the VM is gone'));
        }
      },
      get pendingCount() { return pending.size; },
    };
  }

  return { overDriver, overWorker, request, decode };
});
