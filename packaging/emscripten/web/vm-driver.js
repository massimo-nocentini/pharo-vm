// vm-driver.js - drive the WebAssembly Pharo VM (pharo-web.js) from JavaScript
//
// UMD: a CommonJS module in node (the harnesses), the global PharoVMDriver in
// a worker (importScripts).  It uses no DOM and no worker API.
//
//   const vm = await PharoVMDriver.start(createPharoVM, options);
//   ...                                  // e.g. post 'ready' to the page
//   vm.begin();
//
// The VM runs in slices (src/emscripten/emscriptenMain.c).  main() only gets
// it ready, and every slice is a call of _vm_resume(), which answers how the
// slice ended.  The driver runs them: soon (schedule) when the slice was
// merely over (BUSY), after _vm_wakeup_ms() (later) when the image is idle
// (SLEEPING).  Input, Stop, kick() and a host event that signals the image
// (Module.hostWake, host-events.js) cut such a sleep short.  Exports are
// called only between slices, and the driver keeps no view of the memory,
// which a memory growth detaches: exports take and answer numbers only.
//
// start() writes the files into MEMFS, installs the stdio devices and
// creates the module, whose main() runs at once.  It answers the driver, or
// null when the VM did not start (onCrash has then been called), and
// rejects only when the module fails to load or instantiate, calling no
// callback.  begin() runs the first slice, which loads the image.  Options:
//
//   args         the VM's arguments (default vmArgs('console'))
//   channel      true: open the command channel at boot (CHANNEL_FILE,
//                st/web-channel.st), when files holds it; a path: that
//                file instead.  The driver writes the loader of the file
//                next to it (channelLoader(), *-boot.st), which goes in the
//                arguments (withChannel()): it files the file in only when
//                the image has not got that text of it, else only opens the
//                channel.  Off by default: the harnesses and lanes that
//                stage only web-repl.st boot as they did (vm-worker.js turns
//                it on)
//   files        written into MEMFS before main() runs, in order, with the
//                directories they need: {path, data, mode?, mtime?}, a file
//                (data a Uint8Array or a string; mode its permission bits,
//                of a stat mode; mtime in ms), {path, dir: true, mode?}, a
//                directory (an empty one too), and {path, link}, a symbolic
//                link to link (the files of a slot, vm-worker.js)
//   cwd          the working directory (default '/pharo', created)
//   thisProgram  argv[0] (default '/pharo/pharo': the VM's directory is /pharo)
//   env          {name: value} added to the environment of the VM
//   sliceMs      the time slice in ms (default PHARO_WASM_SLICE_MS of the build)
//   config       more properties of the emscripten Module (M2: webDisplay)
//   events       true: the device /dev/nbevents of the notebook kernel (below)
//   wasmModule   a precompiled WebAssembly.Module (optional)
//   locateFile   emscripten's locateFile hook (optional)
//   schedule(f)  run f soon, as a macrotask, so that JS events get a turn
//                (default setTimeout(f, 0), which browsers clamp to 4 ms)
//   later(f, ms) run f after ms milliseconds, answering a handle
//   cancel(h)    forget a later() (default clearTimeout)
//   canRun()     optional backpressure: false stops running BUSY slices until
//                resumeOutput() is called
//   onOutput(fd, bytes)  what the VM writes to fd 1 or 2, or 3 for the
//                writes to /dev/nbevents, every write as it comes, as a
//                Uint8Array of its own; called inside the slice
//   onState(st)  after every slice: BUSY, SLEEPING or WAITING
//   onHost(kind, text)   a notification of the VM, after the slice that made
//                it: HOST_IMAGE_SAVED with the path of the image
//   onExit(code), onCrash(message, stack, stacks)  called once; the driver
//                is then dead.  stacks is what _vm_dump_stacks() printed
//   onDiag(text) messages of the emscripten runtime itself (default
//                console.warn)
//
// What a callback (or canRun()) throws is reported with onDiag, as
// "vm-driver: onState: <the error>", and the VM goes on: it must neither
// unwind a slice nor leave the VM without its next one.
//
// stdin (fd 0) is the terminal, which feed() and eof() fill.  A read answers
// what was fed, fails with EAGAIN while nothing is there and answers 0 after
// eof(); a poll answers POLLIN only when there is input or its end.  So the
// image waits for input as at a console (web-repl.st: Stdio stdin
// waitForData) and the VM sleeps meanwhile; a SLEEPING slice is reported as
// WAITING when stdin had nothing to give since the last input.  Every write
// to fd 1 and fd 2 reaches onOutput at once, without line buffering, so a
// prompt shows.
//
// With events, the character device /dev/nbevents is the notebook kernel's
// (st/web-notebook.st): it writes its events there, JSON lines and the
// attachments that follow some of them, and what it writes reaches
// onOutput(3, bytes) in the order of every write to fd 1 and 2.  A read
// answers 0, and the device opens once in the life of the VM (the kernel's
// stream): any later open fails with EBUSY, so a cell cannot open a stream
// of its own on it.  The environment of the VM gets NOTEBOOK_EVENTS
// /dev/nbevents, which is what starts the kernel when the file is filed in;
// without events only env could set it (the environment of the web VM is
// its defaults and env, never the host's).
//
// The VM exits with exit(), whose ExitStatus unwinds out of _vm_resume()
// (emscripten 6.0.10 has no Module.quit to override): onExit(status), also
// during the first slice, e.g. when the image cannot be loaded.  Any other
// exception out of a slice, a trap or an abort(), is a crash.

(function (root, factory) {
  if (typeof module === 'object' && module.exports) module.exports = factory();
  else root.PharoVMDriver = factory();
})(typeof self !== 'undefined' ? self : this, function () {
  'use strict';

  // The states of vm_resume() (include/pharovm/emscripten/sqPlatformSpecific.h);
  // WAITING is the driver's own.
  const RUNNING = 0, WAITING = 1, BUSY = 2, EXITED = 3, SLEEPING = 4;
  // The kinds of Module.onPharoHost (src/emscripten/emscriptenSupport.c)
  const HOST_IMAGE_SAVED = 1;
  const POLLIN = 1, POLLRDNORM = 64, EAGAIN = 6, EBUSY = 10;
  // the device of the notebook kernel's events (options.events)
  const EVENTS = '/dev/nbevents';
  // the longest the driver leaves a sleeping VM alone
  const MAX_SLEEP_MS = 1000;

  const encoder = new TextEncoder();

  // The arguments of the VM for the modes of the pages: 'console', the REPL
  // of web-repl.st (filed in at every boot, so without logging its source
  // to the .changes again each time), 'notebook', the notebook kernel of
  // web-notebook.st (filed in the same way; it needs events), and 'world',
  // the Morphic world.
  function vmArgs(mode, image) {
    image = image || '/pharo/Pharo.image';
    if (mode === 'world') return ['--headless', image, '--no-default-preferences', '--interactive'];
    const st = mode === 'notebook' ? 'web-notebook.st' : 'web-repl.st';
    return ['--headless', image, '--no-default-preferences', 'st', '--no-source', '/pharo/st/' + st];
  }

  // The image side of the command channel (host/web-channel.js), loaded at
  // every boot of every mode by vm-worker.js (start's option channel)
  const CHANNEL_FILE = '/pharo/st/web-channel.st';
  // The image side of the main-thread JavaScript/DOM bridge (host/web-js.js),
  // loaded opt-in by PharoEmbed (start's option bridge)
  const BRIDGE_FILE = '/pharo/st/web-js.st';

  // The path of the loader of the channel's file: next to it, *-boot.st
  function channelLoaderPath(file) {
    return file.replace(/(\.st)?$/, '-boot.st');
  }

  function bridgeLoader(file) {
    const path = "'" + file.replace(/'/g, "''") + "'";
    return [
      '"The loader of ' + file.replace(/"/g, '') + ', written by vm-driver.js (bridgeLoader)"',
      '[ ((Smalltalk at: #WebJS ifAbsent: [ nil ]) ifNil: [ false ] ifNotNil: [ :class | (class respondsTo: #load:) and: [ class load: ' + path + ' ] ])',
      '\tifFalse: [ (CodeImporter fileNamed: ' + path + ') logSource: false; parseChunks; evaluate. (Smalltalk at: #WebJS) stampFile: ' + path + '; boot ] ]',
      '\ton: Error',
      "\tdo: [ :error | [ Stdio stderr nextPutAll: 'WebJS: the JS bridge was not loaded: ' , error description; lf; flush ] on: Error do: [ :e | e return: nil ]. (Smalltalk at: #WebJS ifAbsent: [ nil ]) ifNotNil: [ :class | (class respondsTo: #boot) ifTrue: [ [ class boot ] on: Error do: [ :e | [ Stdio stderr nextPutAll: 'WebJS: fallback boot failed: ' , e description; lf; flush ] on: Error do: [ :e2 | e2 return: nil ]. e return: nil ] ] ]. error return: nil ]",
    ].join('\n').replace(/!/g, '!!') + '!\n';
  }

  // The loader of the channel's file (chunk format): WebChannel class>>#load:
  // opens the channel (WebChannel boot) when the image has the code of those
  // bytes of the file already (a saved image, or an image that
  // prepare-web-image.st prepared with it); else the loader files the file
  // in, quietly (nothing in the .changes), and stamps the image with its
  // bytes.  Compiling web-channel.st costs about 300 ms at every boot; the
  // loader, about 10 (another file of the st command, and its compilation:
  // it stays short).  A file that fails to load (a broken web-channel.st)
  // leaves the image without the channel, and says why on stderr: the REPL,
  // the kernel or the world start all the same.  One chunk, whose ! are
  // doubled (a path may have one).
  function channelLoader(file) {
    const path = "'" + file.replace(/'/g, "''") + "'";
    return [
      '"The loader of ' + file.replace(/"/g, '') + ', written by vm-driver.js (channelLoader)"',
      '[ ((Smalltalk at: #WebChannel ifAbsent: [ nil ]) ifNil: [ false ] ifNotNil: [ :class | (class respondsTo: #load:) and: [ class load: ' + path + ' ] ])',
      '\tifFalse: [ (CodeImporter fileNamed: ' + path + ') logSource: false; parseChunks; evaluate. (Smalltalk at: #WebChannel) stampFile: ' + path + '; boot ] ]',
      '\ton: Error',
      "\tdo: [ :error | [ Stdio stderr nextPutAll: 'WebChannel: the command channel was not loaded: ' , error description; lf; flush ] on: Error do: [ :e | e return: nil ]. (Smalltalk at: #WebChannel ifAbsent: [ nil ]) ifNotNil: [ :class | (class respondsTo: #boot) ifTrue: [ [ class boot ] on: Error do: [ :e | e return: nil ] ] ]. error return: nil ]",
    ].join('\n').replace(/!/g, '!!') + '!\n';
  }


  // args, with file (default CHANNEL_FILE) filed in first, quietly: as the
  // first file of their st command, which gets --no-source if it had not
  // (so neither file logs its source to the .changes at every boot), or as
  // an st command of their own after the options of the image when they
  // have no command (the world: --interactive st --no-source file).  Before
  // the files of the command: web-repl.st and web-notebook.st never end.
  // args with another command (eval, ...) are answered as they are.
  function withChannel(args, file) {
    file = file || CHANNEL_FILE;
    const a = args.slice();
    if (a.includes(file)) return a;
    // the options of the VM, the image, the options of the image, the command
    let i = 0;
    while (i < a.length && a[i].startsWith('-')) i++;
    i++;
    while (i < a.length && a[i].startsWith('-')) i++;
    if (i >= a.length) return a.concat(['st', '--no-source', file]);
    if (a[i] !== 'st') return a;
    let j = i + 1;
    while (j < a.length && a[j].startsWith('-')) j++;
    const add = a.slice(i + 1).includes('--no-source') ? [file] : ['--no-source', file];
    a.splice(j, 0, ...add);
    return a;
  }

  async function start(createModule, o) {
    const schedule = o.schedule || (f => setTimeout(f, 0));
    const later = o.later || ((f, ms) => setTimeout(f, ms));
    const cancel = o.cancel || (h => clearTimeout(h));
    const diag = o.onDiag || (t => console.warn(t));
    let M = null, FS = null, dead = false, inSlice = false, stopRequested = false, interruptRequested = false, last = RUNNING;
    let next = null;                    // the coming slice: true (schedule) or {timer}
    const notes = [];                   // the onPharoHost notifications of the slice
    let capture = null;                 // collects what _vm_dump_stacks() prints
    const input = [];                   // the chunks fed and not read yet
    let inputOffset = 0, inputEnd = false, inputRefused = false, stdinNode = null;
    let eventsOpened = false;           // /dev/nbevents opens once

    function readStdin(stream, buffer, offset, length) {
      if (!input.length) {
        if (inputEnd) return 0;
        inputRefused = true;
        throw new FS.ErrnoError(EAGAIN);
      }
      const into = new Uint8Array(buffer.buffer, buffer.byteOffset + offset, length);
      let n = 0;
      while (n < length && input.length) {
        const chunk = input[0], k = Math.min(length - n, chunk.length - inputOffset);
        into.set(chunk.subarray(inputOffset, inputOffset + k), n);
        n += k;
        inputOffset += k;
        if (inputOffset === chunk.length) { input.shift(); inputOffset = 0; }
      }
      return n;
    }
    function pollStdin() {
      if (input.length || inputEnd) return POLLIN | POLLRDNORM;
      inputRefused = true;
      return 0;
    }
    // aio waits on stdin through epoll, which listens to the node
    function inputArrived() {
      inputRefused = false;
      if (stdinNode && stdinNode.notifyListeners) stdinNode.notifyListeners(POLLIN);
      runSoon();
    }
    // Call the callback name of the host with args, if it has one; what it
    // throws goes to onDiag.  Answers what it answered, or fallback.
    function host(name, args, fallback) {
      const f = o[name];
      if (!f) return fallback;
      try { return f.apply(o, args); }
      catch (e) { diag('vm-driver: ' + name + ': ' + ((e && e.stack) || e) + '\n'); return fallback; }
    }
    // The buffer is HEAP8, or a copy of the iovecs of a writev
    function writer(fd) {
      return (stream, buffer, offset, length) => {
        const bytes = new Uint8Array(buffer.buffer, buffer.byteOffset + offset, length).slice();
        if (capture) capture.push(bytes);
        else if (length) host('onOutput', [fd, bytes]);   // inside the slice
        return length;
      };
    }

    function runSoon() {
      if (dead || next === true) return;
      if (next) cancel(next.timer);
      next = true;
      schedule(pump);
    }
    function runLater(ms) {
      if (dead || next) return;
      const job = {};
      job.timer = later(() => { if (next === job) pump(); }, ms);
      next = job;
    }
    function pump() {
      next = null;
      if (dead) return;
      if (stopRequested) {
        finish(o.onStop ? 'onStop' : 'onExit', o.onStop ? [] : [0]);
        return;
      }
      let st, failure = null;
      inSlice = true;
      try { st = M._vm_resume(); } catch (e) { failure = e; }
      inSlice = false;
      // the notifications of the slice come before how it ended: a save
      // before the exit that followed it
      while (notes.length) host('onHost', notes.shift());
      if (failure) { interruptRequested = false; fail(failure); }
      else if (stopRequested) { interruptRequested = false; finish(o.onStop ? 'onStop' : 'onExit', o.onStop ? [] : [0]); }
      else {
        if (interruptRequested) {
          interruptRequested = false;
          if (st === BUSY || st === SLEEPING) {
            try { M._vm_interrupt(); } catch (e) { fail(e); return; }
            st = BUSY;
          }
        }
        report(st);
      }
    }
    function report(st) {
      if (dead) return;
      if (st !== BUSY && st !== SLEEPING) {
        fail(new Error('the interpreter returned (_vm_resume() answered ' + st + ')'));
        return;
      }
      if (st === SLEEPING && inputRefused) st = WAITING;
      last = st;
      host('onState', [st]);
      if (dead) return;                 // onState ended the VM: an interrupt() that failed
      if (st === BUSY) { if (host('canRun', [], true)) runSoon(); }   // else resumeOutput()
      else runLater(Math.min(MAX_SLEEP_MS, Math.max(1, M._vm_wakeup_ms())));
    }
    // The VM is dead: its host services too (host-events.js; a failure there
    // must not hide the end); then call the host's callback name with args
    function finish(name, args) {
      if (dead) return;
      dead = true;
      last = EXITED;
      if (next && next !== true) cancel(next.timer);
      next = null;
      try { if (M.pharoHost) M.pharoHost.shutdown(); }
      catch (e) { diag('vm-driver: shutdown: ' + ((e && e.stack) || e) + '\n'); }
      host(name, args);
    }
    function fail(e) {
      if (e && e.name === 'ExitStatus') { finish('onExit', [e.status]); return; }
      // the Smalltalk stacks, if the VM can still print them
      capture = [];
      try { M._vm_dump_stacks(); } catch (_) { /* it cannot */ }
      const stacks = new TextDecoder().decode(concat(capture));
      capture = null;
      const message = String((e && e.message) || e), stack = String((e && e.stack) || '');
      finish('onCrash', [message, stack, stacks]);
    }

    let args = o.args || vmArgs('console');
    let files = o.files || [];
    let channelBootFile = null;
    if (o.channel) {
      const file = typeof o.channel === 'string' ? o.channel : CHANNEL_FILE;
      if (files.some(f => f.path === file && !f.dir)) {
        const loader = channelLoaderPath(file);
        files = files.filter(f => f.path !== loader).concat([{ path: loader, data: channelLoader(file) }]);
        args = withChannel(args, loader);
        if (args.includes(loader)) channelBootFile = file;
      }
    }
    let bridgeBootFile = null;
    // Bridge loader goes before the channel loader so WebJS / JSObject are
    // ready as soon as whenOpen() resolves on the command channel.
    if (o.bridge) {
      const file = typeof o.bridge === 'string' ? o.bridge : BRIDGE_FILE;
      if (files.some(f => f.path === file && !f.dir)) {
        const loader = channelLoaderPath(file);
        files = files.filter(f => f.path !== loader).concat([{ path: loader, data: bridgeLoader(file) }]);
        args = withChannel(args, loader);
        if (args.includes(loader)) bridgeBootFile = file;
      }
    }
    const extraPreRun = o.config && o.config.preRun
      ? (Array.isArray(o.config.preRun) ? o.config.preRun.slice() : [o.config.preRun])
      : [];
    const opts = Object.assign({}, o.config, {
      arguments: args.slice(),          // (main() puts thisProgram in front)
      thisProgram: o.thisProgram || '/pharo/pharo',
      print: t => diag(t + '\n'),
      printErr: t => diag(t + '\n'),
      // called inside a slice: only queue it
      onPharoHost: (kind, text) => { notes.push([kind, text]); },
      // host-events.js signalled the image: a slice soon, but not one that
      // canRun() holds back (resumeOutput() then delivers the signal)
      hostWake: () => {
        if (last === BUSY && !host('canRun', [], true)) return;
        runSoon();
      },
      preRun: extraPreRun.concat([mod => {
        FS = mod.FS;
        const cwd = o.cwd || '/pharo';
        FS.mkdirTree(cwd);
        FS.chdir(cwd);
        for (const f of files) {
          if (f.dir) {
            FS.mkdirTree(f.path);
            if (f.mode) FS.chmod(f.path, f.mode & 0o7777);
            continue;
          }
          const dir = f.path.slice(0, f.path.lastIndexOf('/'));
          if (dir) FS.mkdirTree(dir);
          if (f.link !== undefined) {
            try { FS.unlink(f.path); } catch (e) { /* none there */ }
            FS.symlink(f.link, f.path);
            continue;
          }
          FS.writeFile(f.path, f.data);
          if (f.mode) FS.chmod(f.path, f.mode & 0o7777);
          if (f.mtime) FS.utime(f.path, f.mtime, f.mtime);
        }
        for (const name in o.env || {}) mod.ENV[name] = String(o.env[name]);
        if (channelBootFile) {
          mod.ENV.PHARO_WEB_CHANNEL_BOOT = channelBootFile;
          mod.ENV.PHARO_WEB_CHANNEL_BOOT_WAIT = '1';
        }
        if (bridgeBootFile) {
          mod.ENV.PHARO_WEB_JS_BOOT = bridgeBootFile;
          mod.ENV.PHARO_WEB_JS_BOOT_WAIT = '1';
        }
        // stdin stays the terminal (/dev/tty), as for a user at a console:
        // the FilePlugin reads a terminal with a non-blocking read(), and
        // anything else through fread(), whose buffer aio cannot see.  Its
        // stream gets operations of its own, the terminal's being shared.
        // stdout and stderr get devices of their own, whose operations
        // (shared by every stream of the device) are then replaced.
        FS.init(undefined, () => {}, () => {});
        const stdin = FS.getStream(0);
        stdinNode = stdin.node;
        stdin.stream_ops = Object.assign({}, stdin.stream_ops, { read: readStdin, poll: pollStdin });
        Object.assign(FS.getStream(1).stream_ops, { write: writer(1) });
        Object.assign(FS.getStream(2).stream_ops, { write: writer(2) });
        if (o.events) {
          // a major of its own: those from 64 on are FS.createDevice's,
          // which FS.init took for stdout and stderr
          const major = FS.createDevice.major || 64;
          FS.createDevice.major = major + 1;
          const dev = FS.makedev(major, 0);
          FS.registerDevice(dev, {
            open(stream) {
              if (!eventsOpened) { eventsOpened = true; return; }
              FS.closeStream(stream.fd);
              throw new FS.ErrnoError(EBUSY);
            },
            read: () => 0,
            write: writer(3),
          });
          FS.mkdev(EVENTS, dev);
          mod.ENV.NOTEBOOK_EVENTS = EVENTS;
        }
      }]),
    });
    if (o.locateFile) opts.locateFile = o.locateFile;
    let loadFailed;
    const loadFailure = new Promise((_, reject) => { loadFailed = reject; });
    if (o.wasmModule) opts.instantiateWasm = (imports, ok) => {
      WebAssembly.instantiate(o.wasmModule, imports)
        .then(instance => ok(instance, o.wasmModule), loadFailed);
      return {};
    };

    M = await Promise.race([createModule(opts), loadFailure]);
    if (!M._vm_started()) {
      finish('onCrash', ['the VM did not start', '', '']);
      return null;
    }
    if (o.sliceMs > 0) M._vm_set_slice_ms(o.sliceMs);

    return {
      // after the host is ready for onState: run the first slice
      begin() { runSoon(); },
      // input on stdin: a string goes as UTF-8; ignored after eof()
      feed(data) {
        if (dead || inputEnd) return;
        const bytes = typeof data === 'string' ? encoder.encode(data) : new Uint8Array(data);
        if (!bytes.length) return;
        input.push(bytes);
        inputArrived();
      },
      // the end of the input: reads answer 0 once the input is read
      eof() {
        if (dead || inputEnd) return;
        inputEnd = true;
        inputArrived();
      },
      // Stop: signal the semaphore the image registered with the WebHostPlugin
      // (WebRepl, OSWebDriver).  Answers whether there was one; when called
      // inside a slice (e.g. from a synchronous DOM bridge call), checks
      // _vm_has_interrupt(), requests an early yield, and runs _vm_interrupt()
      // right after _vm_resume() returns.
      interrupt() {
        if (dead) return false;
        if (inSlice) {
          if (M._vm_has_interrupt) {
            try { if (M._vm_has_interrupt() !== 1) return false; } catch (e) { return false; }
          }
          interruptRequested = true;
          if (M._vm_request_yield) {
            try { M._vm_request_yield(); } catch (e) { /* shutting down */ }
          }
          return true;
        }
        let registered = false;
        try { registered = M._vm_interrupt() === 1; } catch (e) { fail(e); return false; }
        runSoon();
        return registered;
      },
      // Cooperative stop: halt slice scheduling, shut down host services
      // (channel, JS bridge, fetch, sockets) and end the driver.  Between
      // slices this takes effect at once; inside a slice it cuts the slice
      // short and stops as soon as _vm_resume() returns.
      stop() {
        if (dead) return;
        stopRequested = true;
        if (inSlice) {
          if (M._vm_request_yield) {
            try { M._vm_request_yield(); } catch (e) { /* shutting down */ }
          }
          return;
        }
        finish(o.onStop ? 'onStop' : 'onExit', o.onStop ? [] : [0]);
      },
      // change the slice duration (ms) for subsequent slices
      setSliceMs(ms) {
        if (dead || !(ms > 0)) return;
        M._vm_set_slice_ms(ms);
      },
      // run a slice soon, e.g. after an event given to the VM through an export
      kick() { runSoon(); },
      // canRun() may answer true again
      resumeOutput() { if (!dead && last === BUSY) runSoon(); },
      // what the last slice reported: RUNNING before the first, EXITED once dead
      state() { return dead ? EXITED : last; },
      // whether a slice (_vm_resume) is currently on the call stack
      get inSlice() { return inSlice; },
      // the command channel (host/web-channel.js; experimental): call(bytes,
      // {timeoutMs, signal}) answers a Promise of {status, bytes};
      // web/channel-client.js speaks JSON over it.  The image opens it when
      // it loads st/web-channel.st (option channel) or saved it
      get channel() { return M.webChannel || null; },
      // the main-thread JavaScript/DOM bridge (host/web-js.js; experimental),
      // null unless explicitly enabled via config.enableWebJS
      get bridge() { return M.webJS || null; },
      // the arguments the VM got (with the channel's loader, see withChannel)
      get args() { return args.slice(); },
      get FS() { return M.FS; },
      get module() { return M; },
      get dead() { return dead; },
    };
  }

  function concat(chunks) {
    const all = new Uint8Array(chunks.reduce((n, c) => n + c.length, 0));
    let at = 0;
    for (const c of chunks) { all.set(c, at); at += c.length; }
    return all;
  }

  return { start, vmArgs, withChannel, channelLoader, channelLoaderPath, bridgeLoader, CHANNEL_FILE, BRIDGE_FILE, RUNNING, WAITING, BUSY, EXITED, SLEEPING, HOST_IMAGE_SAVED };
});
