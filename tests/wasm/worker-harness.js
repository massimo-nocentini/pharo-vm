// worker-harness.js - run the real vm-worker.js in worker_threads, without a browser
//
// usage: node [v8 flags] worker-harness.js WEB_DIR
//
// WEB_DIR is a built web directory (build-wasm/web), served over HTTP by
// packaging/emscripten/tools/serve.mjs as by `make wasm-serve'.  Each session
// runs WEB_DIR/vm-worker.js, unmodified, in a worker_threads Worker with a
// 1 MB stack (about what browsers give workers), behind the small shim of
// tests/wasm/lib/worker-shim.js for the Web Worker globals it uses: self,
// location, importScripts (the files of WEB_DIR, through
// vm.runInThisContext), postMessage and onmessage, fetch (of the server,
// relative to the worker's URL), and a fair MessageChannel.  node has the
// rest (DecompressionStream, Blob, TextDecoder).  The storage of
// vm-storage.js is an in-memory store of this process (PharoStorage
// .memory), which outlives the workers as IndexedDB outlives a page: the
// shim makes it PharoStorage.backend.
//
// The test plays the page: it sends the messages of vm-worker.js's protocol
// and acks the output it gets.  Every session has a URL prefix of its own,
// so that the server can log its requests and serve it as asked (with
// Content-Encoding: gzip, or other contents for some files).  Besides the
// protocol, Stop, the output credit, the downloads, the persistence and
// the command channel (case 7b), it
// checks what Open gives the worker: an image with a .sources of its own,
// which the slot keeps with it, and the preparation for the world of an
// image without OSWindow-Web (init.prepare).  It also checks the versions
// of OSWindow-Web (manifest.webPackage): an image saved in the Console with
// an older version keeps it, a slot of before the versions counts as 1, the
// next world boot prepares such an image once, a current slot boots the
// world directly, and a preparation that leaves another version ends in an
// error, not in a loop.  The placeholders of the libraries of the FFI
// (manifest.libraries) are empty files of /pharo, where CairoLibrary finds
// libcairo.so.2; and an image of version 2 (OSWindow-Web without its
// AthensCairoSurface extension: Athens needs the SurfacePlugin, which the
// web VMs do not have) is prepared to version 3 on its world
// boot, and then draws Roassal; an image of version 3 (Iceberg's stock
// remotes, scp-like URLs over SSH, which a browser cannot reach) is
// prepared to version 4 on its world boot, and then has Iceberg's https://
// remotes (remoteTypeSelector #httpsUrl), which the smart-HTTP transport of
// libgit2 clones (case 26, on every build: the setting is the image's, with
// or without libgit2); and an image of version 5 whose LGitConfig frees
// with git_object_free (OSWindow-Web before #setUpLibGit, or a stock Pharo
// 13 and later) is prepared to version 6 on its world boot, and then frees
// it with config_free:, git_config_free, an extension of OSWindow-Web, which
// a second set up leaves as it is (case 27: the set up of the preparation,
// OSWebDriver class>>#setUpLibGit, gives it, since the boots of the case
// look for no web-libgit.st); and one whose config_free: and
// freeFunctionSelector were compiled by web-libgit.st in LibGit-Core, as a
// boot of the Console leaves a stock Pharo 13 or later, without
// OSWindow-Web, before the page prepares it, has them made extensions of
// OSWindow-Web by that set up (27b); and an image of version 6 whose
// Iceberg has its own provider of credentials, which would open its dialog
// inside libgit2's callback and hang the world, is prepared to version 7
// on its world boot, and then has OSWebCredentialsProvider (case 28); and an
// image of version 7 whose LGitConfig gives git_config_find_global a String
// (LibGit-Core's own config_find_global_path:), into which libgit2 writes
// its git_buf, is prepared to version 8 on its world boot, and then gives it
// an LGitBuf, an extension of OSWindow-Web, which a second set up leaves as
// it is (case 29: run whenever the staged package sets LibGit up, so that a
// package whose version stays at 7 fails there); and an image of version 7
// whose IceMergeResolutionRequest>>#webWorldDefaultAction sends itself (the
// web-libgit.st of before version 8 made it so at its second evaluation, as
// when the page prepared a stock image: its boot as the Console, then the
// set up), which recursed without end at a merge with conflicts in the
// world, is prepared to version 8 on its world boot, as the page boots it
// (web-libgit.st at the boot as the Console, then the set up), and then has
// Iceberg's own again, found through the .changes, which neither evaluation
// compiles again (case 30).  Whether the image may use the network (31):
// init.network, the message "network", before ready and while a request is
// open, and ready.network, with the primitives of the WebFetchPlugin and the
// server of lib/fetch-http.mjs; and (31b) a WebSocket of the image, with the
// primitives of the WebSocketPlugin, which "network" off fails with the kind
// off and closes with 1000 'network access is off' before the guard of the
// worker closes its sockets.
// The notebook mode (W-NB1..4, init.mode 'notebook'): the kernel of
// st/web-notebook.st, its events (output {fd: 3, bytes}), a request posted
// before ready, Stop, the credit of the events, and a worker that boots the
// slot without ever storing anything.
// The slots and the catalog (C1-C11, C7b) run on sites of their own, made in
// TEST_DIR from WEB_DIR's files with a manifest.json whose catalog has a
// second entry, px, of the same files under image/px/ (and, for the
// .sources, one whose default entry has a .sources of another name and an
// extra one): init.fresh fetches the files of its entry only; the save of
// a fresh image makes a slot of its own (never main), with its origin and
// name, which its saves then go into; two workers on two slots never
// supersede each other; resetStorage of a slot, of the VM's and of all;
// saveAs; a meta of before the slots boots as main and gets its version;
// the files of /pharo (a file with its mode and time, an empty directory,
// a link, a Unicode path) are kept with the image and come back on a boot,
// but not st/, the placeholders or the REPL's file, and too many of them
// keep the tree of before (treeError), and so does a store without room
// for them, which keeps the image all the same (C7b); init.gitProxy null
// is the site's default, through which credentials may not go
// (ready.gitCredentials false); a slot gets the .sources of its name from another
// entry or manifest.extraSources, and none (sourcesMissing) when the site
// has none of that name; a save never overwrites another image under the
// id of the slot of its VM (another createdAt: C11), a slot deleted comes
// back with its name, and a VM bound to no slot resets none; an init.slot
// or init.fresh that is not there boots the default entry.  An upload is
// kept in a slot of its own (18, 19), and prepared.slot is the slot that
// the world page then boots (19).  Prints every case and their count, and
// exits with status 1 if any fails.  Lane 70
// (tests/wasm/lanes/70-worker-harness.sh) runs it.

'use strict';
const crypto = require('crypto');
const fs = require('fs');
const os = require('os');
const path = require('path');
const zlib = require('zlib');
const WorkerShim = require('./lib/worker-shim.js');

const webDir = path.resolve(process.argv[2] || 'build-wasm/web');
const srcDir = path.join(__dirname, '..', '..');
const manifest = JSON.parse(fs.readFileSync(path.join(webDir, 'manifest.json'), 'utf8'));
const wasmModule = new WebAssembly.Module(fs.readFileSync(path.join(webDir, 'pharo-web.wasm')));
const PharoStorage = require(path.join(webDir, 'vm-storage.js'));
const ENGINE_ERRORS = /RuntimeError|RangeError|Aborted|unreachable|signature_mismatch|unsupported syscall/;
const WAITING = 1, BUSY = 2;
const sizeOf = name => manifest.files.find(f => f.path === name).size;
// The version of OSWindow-Web of the site, as vm-worker.js takes it
const webPackage = Number.isInteger(manifest.webPackage) && manifest.webPackage || 1;
const sha256 = data => crypto.createHash('sha256').update(data).digest('hex');

// What a page has in IndexedDB.  storeFails makes its writes fail, as a full
// disk; storeUnavailable fails everything, as a database that cannot be
// opened (a private window).
const memory = PharoStorage.memory();
let storeFails = null, storeUnavailable = null;
// The key of file in the slot that a worker booted or saved last (the
// store's 'last'), else in main, and the value under it: the slot of a
// case, which a save made (a slot of its own: no save makes main) or the
// case wrote (main, as a page of before)
const keyOf = PharoStorage.keyOf;
const lastKey = file => keyOf((memory.map.get('last') || {}).slot || 'main', file);
const ofLast = file => memory.map.get(lastKey(file));

// A stand-in for display-worker.js (M2), which records what the worker does
// with it in "display" messages
const displayStub = path.join(fs.mkdtempSync(path.join(process.env.TEST_DIR || os.tmpdir(), 'worker-harness-')),
                              'display-worker.js');
fs.writeFileSync(displayStub, `
var PharoDisplay = {
  create(init, post) {
    post({ type: 'display', kind: 'created', init });
    return { open() {}, present() {}, setTitle() {}, setCursor() {}, setClipboard() {}, focus() {},
             handle(m, vm) { post({ type: 'display', kind: 'handle', what: m.kind, state: vm.state(), dead: vm.dead }); } };
  },
  onMessage(m, vm) {
    vm.kick();
    self.postMessage({ type: 'display', kind: 'handled', what: m.what, state: vm.state() });
  },
};
`);

// ---- sessions

let failures = 0, passes = 0;
const now = () => performance.now();
const sleep = ms => new Promise(r => setTimeout(r, ms));
function assert(c, msg) { if (!c) throw new Error('assertion failed: ' + msg); }

async function waitFor(what, pred, ms = 30000) {
  const t0 = now();
  for (;;) {
    const v = pred();
    if (v) return v;
    if (now() - t0 > ms) throw new Error('timed out after ' + ms + ' ms waiting for ' + what);
    await sleep(5);
  }
}

let current = null, fsIds = 100000;
const sessions = [];
let shim = null;

// One worker.  `autoAck' acks every output message, as the page does after
// rendering it.
function session(init = {}, { autoAck = true, encodeGzip = false, display = false, override = null, on = shim } = {}) {
  const site = on.site({ encodeGzip, override });
  const s = { n: site.n, msgs: [], out: '', err: '', states: [], progress: [], ready: null, exit: null, crash: null,
              saved: [], prepared: null, superseded: 0, files: [], ticks: 0, error: null, diag: '', log: site.log,
              markAt: 0, errAt: 0, stateAt: 0, msgAt: 0, acked: 0, ev: [], evBytes: 0 };
  s.w = on.worker(site, { overrides: display ? { 'display-worker.js': displayStub } : {} });
  // what the worker prints (console.warn of the emscripten runtime)
  s.w.stdout.on('data', d => { s.diag += d; });
  s.w.stderr.on('data', d => { s.diag += d; });
  s.w.on('error', e => { s.error = e; });
  s.w.on('message', m => {
    s.msgs.push(m);
    switch (m.type) {
    case 'progress':
      if (s.ready) s.error = s.error || new Error('progress after ready');
      s.progress.push(m);
      break;
    case 'ready':
      if (s.states.length) s.error = s.error || new Error('ready after the first state');
      s.ready = m;
      break;
    case 'output':
      // the events of the notebook kernel are bytes, acked as such
      if (m.fd === 3) {
        s.ev.push(m.bytes);
        s.evBytes += m.bytes.length;
        if (autoAck) { s.acked += m.bytes.length; s.w.postMessage({ type: 'ack', chars: m.bytes.length }); }
        break;
      }
      s.out += m.text;
      if (m.fd === 2) s.err += m.text;
      if (autoAck) { s.acked += m.text.length; s.w.postMessage({ type: 'ack', chars: m.text.length }); }
      break;
    case 'state':    s.states.push(m.state); break;
    case 'tick':     s.ticks++; break;
    case 'saved':    s.saved.push(m); break;
    case 'git':      (s.git = s.git || []).push(m); break;
    case 'prepared': s.prepared = m; break;
    case 'superseded': s.superseded++; break;
    case 'file':     s.files.push(m); break;
    case 'exit':     s.exit = m.code; break;
    case 'crash':    s.crash = m; break;
    }
  });
  s.post = m => s.w.postMessage(m);
  s.mark = () => { s.markAt = s.out.length; s.errAt = s.err.length; s.stateAt = s.states.length; s.msgAt = s.msgs.length; };
  s.since = () => s.out.slice(s.markAt);
  s.errSince = () => s.err.slice(s.errAt);
  s.msgsSince = () => s.msgs.slice(s.msgAt);
  s.send = t => { s.mark(); s.post({ type: 'input', text: t }); };
  s.alive = () => {
    if (s.crash) throw new Error('crash: ' + s.crash.message);
    if (s.error) throw new Error('worker error: ' + s.error);
    if (s.exit !== null) throw new Error('exit ' + s.exit);
  };
  s.expectOut = (re, ms) => waitFor('output ' + re, () => { s.alive(); return re.test(s.since()); }, ms);
  s.prompt = async ms => {
    await s.expectOut(/st> $/, ms);
    await waitFor('WAITING', () => s.states.length > s.stateAt && s.states[s.states.length - 1] === WAITING, ms);
  };
  s.started = async () => {
    await waitFor('ready', () => s.ready || s.crash || s.error, 60000);
    s.alive();
    await s.prompt(60000);
  };
  s.reply = (type, id, ms) => waitFor(type + ' reply ' + id,
    () => s.msgs.find(m => m.id === id && (m.type === type || m.type === 'error')), ms);
  s.close = () => s.w.terminate();
  s.post(Object.assign({ type: 'init', wasmModule, manifestUrl: 'manifest.json?v=' + encodeURIComponent(manifest.build),
                         build: manifest.build, mode: 'console', persist: true }, init));
  s.fs = async (op, p, more = {}) => {
    const id = ++fsIds;
    s.post(Object.assign({ type: 'fs', id, op, path: p }, more));
    const r = await s.reply('fs-result', id);
    if (r.type === 'error') throw new Error(op + ' ' + p + ': ' + r.message);
    return r;
  };
  current = s;
  sessions.push(s);
  return s;
}

async function check(name, f) {
  try {
    await f();
    passes++;
    console.log('ok - ' + name);
  } catch (e) {
    failures++;
    console.log('not ok - ' + name + '\n  ' + String((e && e.message) || e));
    if (current) console.log('  output since the last input:\n  | ' +
                             current.since().slice(-600).split('\n').join('\n  | '));
  }
}

// a result line, right after the input or after the prompt of an earlier line
const val = v => new RegExp('(^|> )' + v.replace(/[.*+?^${}()|[\]\\]/g, '\\$&') + '\n', 'm');
const fetched = (s, name) => s.log.includes('/' + manifest.files.find(f => f.path === name).url);
const imageName = manifest.image, changesName = imageName.replace(/\.image$/, '.changes');
const sourcesName = manifest.files.find(f => f.path.endsWith('.sources')).path;
const PharoCatalog = require(path.join(webDir, 'catalog.js'));
const defaultEntry = PharoCatalog.defaultEntry(manifest);
// The events of a notebook worker so far, parsed: JSON lines, each one
// with "bytes": N followed by N bytes and a newline (its attachment); a
// line that does not parse fails the case
function events(s) {
  const all = Buffer.concat(s.ev), out = [];
  let at = 0;
  for (;;) {
    const lf = all.indexOf(10, at);
    if (lf < 0) return out;
    const ev = JSON.parse(all.subarray(at, lf).toString('utf8'));
    at = lf + 1;
    if (Number.isInteger(ev.bytes)) {
      if (all.length < at + ev.bytes + 1) return out;
      ev.attachment = all.subarray(at, at + ev.bytes);
      assert(all[at + ev.bytes] === 10, 'a newline after the attachment of ' + JSON.stringify(ev));
      at += ev.bytes + 1;
    }
    out.push(ev);
  }
}
// A request of the notebook kernel, as nb-kernel.js sends it
const request = (rid, code) =>
  ({ type: 'input', text: JSON.stringify({ op: 'run', rid, name: 'In[' + rid + ']', code }) + '\n' });
// a file of the manifest, inflated
const manifestFile = name => zlib.gunzipSync(fs.readFileSync(path.join(webDir, manifest.files.find(f => f.path === name).url)));

(async () => {
  const t0 = now();
  // storeFails makes the writes of the store fail, storeUnavailable all of
  // its operations
  shim = await WorkerShim.start(webDir, { memory, guard: op => {
    if (storeUnavailable) throw storeUnavailable;
    if (op === 'write' && storeFails) throw storeFails;
  } });
  let S;

  await check('1 progress, then ready before the first state; the first prompt', async () => {
    S = session();
    await S.started();
    const p = S.progress, fetches = p.filter(m => m.phase === 'fetch');
    const total = manifest.files.reduce((n, f) => n + f.size, 0);
    assert(fetches.length >= 10, fetches.length + ' fetch progress messages');
    assert(fetches.every(m => m.total === total), 'fetch total is the size of the files');
    assert(fetches.every((m, i) => !i || m.loaded >= fetches[i - 1].loaded), 'loaded grows');
    assert(fetches[fetches.length - 1].loaded === total, 'all of it loaded');
    assert(p[p.length - 1].phase === 'boot', 'boot comes last');
    const r = S.ready;
    assert(r.image === '/pharo/' + imageName && r.source === 'download' && r.persisted === false &&
           r.world === !!manifest.world && r.prepared === !!manifest.world && !r.storageError &&
           r.webPackage === (manifest.world ? webPackage : 0) && r.fonts === (manifest.fonts || null),
           'ready ' + JSON.stringify(r));
    assert(S.out === 'st> ', 'output ' + JSON.stringify(S.out));
    for (const f of manifest.files) assert(fetched(S, f.path), f.path + ' fetched');
    for (const st of manifest.st) assert(S.log.includes('/' + st), st + ' fetched');
  });
  if (!S || !S.ready) { console.log('cannot continue'); process.exit(1); }

  await check('2 3+4 gives 7; an error goes to fd 2; WebDisplay is not available', async () => {
    S.send('3+4\n');
    await S.prompt();
    assert(S.since() === '7\nst> ', 'output ' + JSON.stringify(S.since()));
    S.send('nil foo\n');
    await S.prompt();
    assert(/^Error: MessageNotUnderstood/.test(S.errSince()), 'stderr ' + JSON.stringify(S.errSince()));
    assert(S.msgsSince().some(m => m.type === 'output' && m.fd === 2), 'output {fd: 2}');
    S.send('(Smalltalk at: #OSWebDriver ifAbsent: [ nil ]) ifNil: [ #none ] ifNotNil: [ :c | c isSuitable ]\n');
    await S.prompt();
    assert(S.since() === (manifest.world ? 'false' : '#none') + '\nst> ', 'output ' + JSON.stringify(S.since()));
  });

  await check('3 input sent before ready is evaluated after it', async () => {
    const E = session({ persist: false });
    try {
      E.post({ type: 'input', text: '6 * 7\n' });
      assert(!E.ready, 'posted before ready');
      await waitFor('ready', () => E.ready || E.crash, 60000);
      await E.expectOut(val('42'), 60000);
      assert(E.out === 'st> 42\nst> ', 'output ' + JSON.stringify(E.out));
    } finally { await E.close(); }
  });

  await check('4 a busy loop ticks; interrupt stops it: interrupted {registered}, Interrupted. on fd 2', async () => {
    S.send('[true] whileTrue\n');
    await sleep(2600);
    S.alive();
    const states = S.msgsSince().filter(m => m.type === 'state').length;
    assert(S.ticks >= 2, S.ticks + ' ticks in 2.6 s');
    assert(states <= 3, states + ' state messages while busy');
    const t = now();
    S.mark();
    S.post({ type: 'interrupt' });
    await S.expectOut(/^Interrupted\.\n/, 5000);
    const reply = S.msgsSince().find(m => m.type === 'interrupted');
    assert(reply && reply.registered === true, 'interrupted ' + JSON.stringify(reply));
    console.log(`#   ${S.ticks} ticks, ${states} states; stopped in ${(now() - t).toFixed(0)} ms`);
    await S.prompt();
    S.send('3 + 4\n');
    await S.expectOut(val('7'));
    await S.prompt();
  });

  await check('5 fs: writeFile, listDir, readFile, remove; an error for a missing file', async () => {
    const data = new TextEncoder().encode('héllo from the page');
    S.post({ type: 'fs', id: 51, op: 'writeFile', path: '/pharo/up.txt', data });
    assert((await S.reply('fs-result', 51)).type === 'fs-result', 'writeFile answered');
    S.post({ type: 'fs', id: 52, op: 'listDir', path: '/pharo' });
    const d = await S.reply('fs-result', 52);
    for (const name of ['up.txt', imageName, changesName, sourcesName, 'st'])
      assert(d.entries.includes(name), name + ' listed: ' + JSON.stringify(d.entries));
    assert(!d.entries.includes('.'), 'no . entry');
    S.send("'up.txt' asFileReference contents\n");
    await S.expectOut(val("'héllo from the page'"));
    await S.prompt();
    S.send("'from-image.txt' asFileReference writeStreamDo: [ :s | s nextPutAll: 'äbc' ]. #written\n");
    await S.expectOut(val('#written'));
    await S.prompt();
    S.post({ type: 'fs', id: 53, op: 'readFile', path: '/pharo/from-image.txt' });
    const f = await S.reply('fs-result', 53);
    assert(f.type === 'fs-result' && new TextDecoder().decode(f.data) === 'äbc', 'read ' + JSON.stringify(f));
    S.post({ type: 'fs', id: 57, op: 'writeFile', path: '/pharo/text.txt', data: 'plain text' });
    await S.reply('fs-result', 57);
    S.post({ type: 'fs', id: 58, op: 'readFile', path: '/pharo/text.txt' });
    const tf = await S.reply('fs-result', 58);
    assert(tf.type === 'fs-result' && new TextDecoder().decode(tf.data) === 'plain text', 'a string written');
    S.post({ type: 'fs', id: 54, op: 'remove', path: '/pharo/up.txt' });
    assert((await S.reply('fs-result', 54)).type === 'fs-result', 'remove answered');
    S.post({ type: 'fs', id: 55, op: 'listDir', path: '/pharo' });
    assert(!(await S.reply('fs-result', 55)).entries.includes('up.txt'), 'up.txt removed');
    S.post({ type: 'fs', id: 56, op: 'readFile', path: '/pharo/no-such-file' });
    const e = await S.reply('fs-result', 56);
    assert(e.type === 'error' && e.message, 'error with a message, got ' + JSON.stringify(e));
  });

  await check('6 output pauses above 1 MiB unacked, and resumes below 512 KiB', async () => {
    const B = session({ persist: false }, { autoAck: false });
    try {
      await waitFor('ready', () => B.ready || B.crash, 60000);
      await waitFor('first prompt', () => /st> $/.test(B.out), 60000);
      B.send('1 to: 50000 do: [ :i | Stdio stdout nextPutAll: (String new: 99 withAll: $x); lf ]. #done\n');
      const settle = async () => {      // until the output stops growing
        let n = -1;
        for (let k = 0; k < 100 && n !== B.out.length; k++) { n = B.out.length; await sleep(300); }
        return n;
      };
      const stalled = await settle();
      B.alive();
      assert(!/#done/.test(B.out), 'stalled before the end');
      // The worker pauses at the end of the slice in which the output went
      // over 1 MiB: the overshoot is what one slice writes, which grows with
      // the speed of the machine (618 KB on a runner at 725M bytecodes/s).
      // The acks below need only stalled >= 1 MiB.
      assert(stalled >= (1 << 20) && stalled < (1 << 20) + (2 << 20),
             'stalled above 1 MiB unacked, within a slice of output (' + stalled + ' chars)');
      // 600 KiB still unacked: still paused
      B.post({ type: 'ack', chars: stalled - 600 * 1024 });
      await sleep(600);
      assert(B.out.length === stalled, 'still paused above 512 KiB');
      B.post({ type: 'ack', chars: 200 * 1024 });
      await waitFor('more output', () => B.out.length > stalled, 5000);
      console.log(`#   stalled at ${stalled} chars`);
      const t = setInterval(() => B.post({ type: 'ack', chars: 1 << 30 }), 20);
      try { await waitFor('done', () => /#done\nst> $/.test(B.out), 120000); } finally { clearInterval(t); }
      // 'st> ' and the first line, 49999 more, '#done', 'st> '
      const lines = B.out.split('\n');
      assert(lines.length === 50002 && lines.slice(1, 50000).every(l => l.length === 99),
             (lines.length - 2) + ' lines');
    } finally { await B.close(); }
  });

  await check('7 Smalltalk exit: 3 gives exit {code: 3}; then download still answers the files', async () => {
    const X = session({ persist: false });
    try {
      await X.started();
      X.send('Transcript show: \'bye\'; cr. Smalltalk exit: 3\n');
      await waitFor('exit', () => X.exit !== null || X.crash, 30000);
      assert(X.exit === 3, 'exit code ' + X.exit);
      assert(/bye\n/.test(X.since()), 'output before the exit: ' + JSON.stringify(X.since()));
      X.post({ type: 'download', id: 71 });
      await waitFor('two files', () => X.files.length === 2 || X.msgs.find(m => m.type === 'error'));
      const [image, changes] = X.files;
      assert(image.name === imageName && changes.name === changesName && image.count === 2,
             'names ' + image.name + ' ' + changes.name);
      assert(image.data.length === sizeOf(imageName), 'image of ' + image.data.length + ' bytes');
      assert(changes.data.length >= sizeOf(changesName), 'changes of ' + changes.data.length + ' bytes');
    } finally { await X.close(); }
  });

  await check('7b the command channel: on in the Console, channel {open} when the image opens it; calls posted before ready answer; payloads that are not bytes get TypeError; the exit says gone and rejects the call that waits', async () => {
    const C = session({ persist: false });
    const enc = o => new TextEncoder().encode(JSON.stringify(o));
    const replyOf = id => C.msgs.find(m => m.type === 'reply' && m.id === id);
    try {
      C.post({ type: 'channel' });
      C.post({ type: 'call', id: 'early', payload: enc({ op: 'ping', args: 'e' }), timeoutMs: 60000 });
      await C.started();
      await waitFor('channel open', () => C.msgs.some(m => m.type === 'channel' && m.open), 30000);
      const first = C.msgs.find(m => m.type === 'channel');
      assert(first.open === false && first.gone === false, 'the answer to the question: ' + JSON.stringify(first));
      const open = C.msgs.find(m => m.type === 'channel' && m.open);
      assert(open.epoch > 0 && !open.gone, 'open ' + JSON.stringify(open));
      await waitFor('early reply', () => replyOf('early'), 30000);
      assert(replyOf('early').status === 0 && new TextDecoder().decode(replyOf('early').payload) === '"e"', JSON.stringify(replyOf('early')));
      C.post({ type: 'call', id: 'number', payload: 1e12, timeoutMs: 0 });
      C.post({ type: 'call', id: 'missing', timeoutMs: 0 });
      C.post({ type: 'call', id: 'view', payload: new Uint8Array(enc({ op: 'ping', args: 2 }).buffer), timeoutMs: 0 });
      await waitFor('3 replies', () => replyOf('number') && replyOf('missing') && replyOf('view'), 30000);
      assert(replyOf('number').error.name === 'TypeError' && replyOf('missing').error.name === 'TypeError', 'TypeError');
      assert(replyOf('view').status === 0, 'view ' + JSON.stringify(replyOf('view')));
      C.post({ type: 'call', id: 'sleep', payload: enc({ op: 'sleep', args: 30000 }), timeoutMs: 0 });
      await sleep(200);
      C.send('Smalltalk exit: 0\n');
      await waitFor('exit', () => C.exit !== null || C.crash, 30000);
      await waitFor('sleep reply', () => replyOf('sleep'), 10000);
      assert(replyOf('sleep').error.name === 'VMExitedError', 'sleep ' + JSON.stringify(replyOf('sleep')));
      await waitFor('gone', () => C.msgs.some(m => m.type === 'channel' && m.gone), 10000);
      C.post({ type: 'call', id: 'after', payload: enc({ op: 'ping' }), timeoutMs: 0 });
      await waitFor('after reply', () => replyOf('after'), 10000);
      assert(replyOf('after').error.name === 'VMExitedError', 'after ' + JSON.stringify(replyOf('after')));
    } finally { await C.close(); }
  });

  await check('8 an upload of a truncated image: crash {message}, the slot as it was; resetStorage still answers, and deletes no other slot', async () => {
    const gz = fs.readFileSync(path.join(webDir, manifest.files.find(f => f.path === imageName).url));
    const image = zlib.gunzipSync(gz).subarray(0, 1 << 20);
    // a slot there, which the upload, that does not boot, leaves alone (an
    // upload that boots is kept in a slot of its own)
    const slot = await PharoStorage.open(memory).save(new Uint8Array(7), new Uint8Array(3), { build: 'earlier' });
    const X = session({ upload: { image, changes: new Uint8Array(0) } });
    X.crashExpected = true;
    try {
      await waitFor('crash', () => X.crash || X.exit !== null, 60000);
      const message = (X.crash ? X.crash.message : '') + X.err;
      assert(X.crash || X.exit !== 0, 'crash or a failing exit, got exit ' + X.exit);
      assert(message.trim(), 'a message');
      console.log('#   ' + (X.crash ? 'crash: ' + X.crash.message.split('\n')[0] : 'exit ' + X.exit) +
                  ' / ' + X.err.trim().split('\n').join(' / '));
      assert(!fetched(X, imageName) && fetched(X, sourcesName), 'the upload replaced the fetch of the image');
      // persisted: a slot is there; (no .sources name in the bytes of the
      // upload: the default entry's, and its id)
      assert(X.ready && X.ready.source === 'upload' && X.ready.persisted === true && X.ready.slot === null &&
             X.ready.imageId === defaultEntry.id, 'ready ' + JSON.stringify(X.ready));
      assert(!X.saved.length, 'saved ' + JSON.stringify(X.saved));
      assert(memory.map.get(keyOf(slot.slot, 'meta')).id === slot.id &&
             memory.map.get(keyOf(slot.slot, 'Pharo.image')).size === 7, 'the slot was replaced');
      // (no slot of its own: none is deleted, the one there is another image)
      X.post({ type: 'resetStorage', id: 81 });
      const r = await X.reply('reset', 81);
      assert(r.type === 'reset' && !r.error && r.slot === null, 'reset ' + JSON.stringify(r));
      assert(memory.map.get(keyOf(slot.slot, 'meta')).id === slot.id, 'the slot is there: ' + [...memory.map.keys()]);
      memory.map.clear();
    } finally { await X.close(); }
  });

  await check('9 gzip skip: files sent with Content-Encoding: gzip, inflated by fetch, boot too', async () => {
    const G = session({ persist: false }, { encodeGzip: true });
    try {
      await G.started();
      G.send('3+4\n');
      await G.prompt();
      assert(G.since() === '7\nst> ', 'output ' + JSON.stringify(G.since()));
      assert(fetched(G, imageName), 'fetched');
    } finally { await G.close(); }
  });

  let saved = null;
  await check('10 save: saved {bytes}, kept in the store; a new worker restores it without fetching it', async () => {
    S.send('Smalltalk at: #HarnessMarker put: 4242\n');
    await S.prompt();
    S.mark();
    S.post({ type: 'save' });
    await S.prompt(60000);
    assert(S.since() === 'a SnapshotOperation\nst> ', 'output ' + JSON.stringify(S.since()));
    await waitFor('saved', () => S.saved.length, 30000);
    const m = S.saved[0];
    assert(!m.error && m.bytes > 1e7 && m.prepared === !!manifest.world &&
           m.webPackage === (manifest.world ? webPackage : 0), 'saved ' + JSON.stringify(m));
    // the first save of a fresh image makes a slot of its own (never main),
    // named after its entry
    assert(m.created === true && m.slot && m.slot.slot !== 'main' && PharoStorage.SLOT_ID.test(m.slot.slot) &&
           m.slot.name === defaultEntry.label, 'saved ' + JSON.stringify(m));
    assert(![...memory.map.keys()].some(k => !k.startsWith('slot/') && k !== 'last'), 'no key of main');
    const meta = memory.map.get(keyOf(m.slot.slot, 'meta'));
    assert(meta && meta.image === keyOf(m.slot.slot, 'Pharo.image') && meta.imageSize === m.bytes && meta.build === manifest.build &&
           meta.webPackage === m.webPackage && meta.prepared === m.prepared, 'meta ' + JSON.stringify(meta));
    saved = new Uint8Array(await ofLast('Pharo.image').arrayBuffer());
    assert(saved.length === m.bytes, 'the stored image');
    const R = session();
    try {
      await R.started();
      assert(R.ready.source === 'saved' && R.ready.persisted === true && R.ready.savedAt === meta.savedAt &&
             R.ready.slot && R.ready.slot.slot === m.slot.slot && R.ready.slot.name === defaultEntry.label,
             'ready ' + JSON.stringify(R.ready));
      assert(R.progress.some(p => p.phase === 'restore'), 'restore progress');
      assert(!fetched(R, imageName) && !fetched(R, changesName), 'the image and its .changes were not fetched');
      assert(fetched(R, sourcesName), 'the .sources was fetched');
      R.send('Smalltalk at: #HarnessMarker\n');
      await R.expectOut(val('4242'));
      await R.prompt();
      current = R;

      // the .changes of the slot follows: after SYNC_MS, on flush, at the exit
      const stored = () => ofLast('Pharo.changes').size;
      const before = stored();
      R.send("Object compile: 'harnessProbeA ^ 1' classified: 'harness'. #a\n");
      await R.expectOut(val('#a'));
      await R.prompt();
      const t = now();
      await waitFor('the .changes stored again', () => stored() > before, 12000);
      console.log(`#   the .changes was stored again after ${(now() - t).toFixed(0)} ms`);
      const afterA = stored();
      R.send("Object compile: 'harnessProbeB ^ 2' classified: 'harness'. #b\n");
      await R.expectOut(val('#b'));
      await R.prompt();
      R.post({ type: 'flush' });
      await waitFor('flush', () => stored() > afterA, 1500);
      const afterB = stored();
      R.send("Object compile: 'harnessProbeC ^ 3' classified: 'harness'. #c\n");
      await R.expectOut(val('#c'));
      R.post({ type: 'eof' });
      await waitFor('exit', () => R.exit !== null || R.crash, 30000);
      assert(R.exit === 0, 'exit ' + R.exit);
      assert(stored() > afterB, 'the .changes was stored before exit');
      const changes = new TextDecoder().decode(new Uint8Array(await ofLast('Pharo.changes').arrayBuffer()));
      assert(['harnessProbeA', 'harnessProbeB', 'harnessProbeC'].every(p => changes.includes(p)), 'the methods are in it');
    } finally { await R.close(); current = S; }
  });

  // ---- the notebook kernel (st/web-notebook.st; nb-kernel.js is its client)
  const nb = (init = {}, opts) => session(Object.assign({ mode: 'notebook' }, init), opts);
  const doneOf = (s, rid, ms) => waitFor('done ' + rid, () => {
    s.alive();
    return events(s).find(e => e.ev === 'done' && e.rid === rid);
  }, ms || 60000);

  let N = null;
  await check('W-NB1 a request posted before ready is served after hello; ready < hello < WAITING; nothing on fds 1 and 2', async () => {
    N = nb();
    current = N;
    N.post(request(1, '6 * 7'));
    assert(!N.ready, 'posted before ready');
    const done = await doneOf(N, 1);
    assert(done.status === 'ok' && JSON.stringify(done.values) === '["42"]', 'done ' + JSON.stringify(done));
    const r = N.ready;
    assert(r.mode === 'notebook' && r.source === (ofLast('meta') ? 'saved' : 'download') &&
           typeof r.gitHttp === 'boolean', 'ready ' + JSON.stringify(r));
    // the kernel says hello before it first waits for a request
    const iReady = N.msgs.indexOf(r);
    const iHello = N.msgs.findIndex(m => m.type === 'output' && m.fd === 3);
    const iWaiting = N.msgs.findIndex(m => m.type === 'state' && m.state === WAITING);
    assert(iReady >= 0 && iReady < iHello && iHello < iWaiting, `ready ${iReady} < hello ${iHello} < WAITING ${iWaiting}`);
    const hello = events(N)[0];
    assert(hello.ev === 'hello' && hello.proto === 1 && /^1[2-9]\.\d+$/.test(hello.version), 'hello ' + JSON.stringify(hello));
    assert(events(N).map(e => e.ev).join() === 'hello,start,done', 'events ' + events(N).map(e => e.ev));
    await waitFor('WAITING', () => N.states[N.states.length - 1] === WAITING);
    assert(!N.msgs.some(m => m.type === 'output' && m.fd !== 3), 'no output on fds 1 and 2: ' + JSON.stringify(N.out));
    console.log(`#   hello after ${N.msgs.filter(m => m.type === 'state').length} states, ${N.evBytes} bytes of events`);
  });

  if (N && N.ready) await check('W-NB2 interrupt stops an endless loop: interrupted {registered}, done interrupted; the next request answers', async () => {
    current = N;
    N.post(request(2, '[ true ] whileTrue'));
    await waitFor('start 2', () => { N.alive(); return events(N).find(e => e.ev === 'start' && e.rid === 2); });
    await sleep(500);
    N.mark();
    const t = now();
    N.post({ type: 'interrupt' });
    const done = await doneOf(N, 2, 5000);
    const reply = N.msgs.find(m => m.type === 'interrupted');
    assert(reply && reply.registered === true, 'interrupted ' + JSON.stringify(reply));
    assert(done.status === 'interrupted', 'done ' + JSON.stringify(done));
    console.log(`#   stopped in ${(now() - t).toFixed(0)} ms`);
    N.post(request(3, '3 + 4'));
    const next = await doneOf(N, 3);
    assert(next.status === 'ok' && JSON.stringify(next.values) === '["7"]', 'done ' + JSON.stringify(next));
    assert(!N.msgs.some(m => m.type === 'output' && m.fd !== 3), 'no output on fds 1 and 2: ' + JSON.stringify(N.out));
  });
  if (N && N.ready) await check('W-NB2b file-in: the files are filed in, an error is reported, and interrupt stops a file-in that does not end', async () => {
    current = N;
    const fileIn = (rid, files) => N.post({ type: 'input', text: JSON.stringify({ op: 'file-in', rid, files }) + '\n' });
    const filedIn = (rid, ms) => waitFor('filed-in ' + rid, () => { N.alive(); return events(N).find(e => e.ev === 'filed-in' && e.rid === rid); }, ms || 60000);
    const enc = t => new TextEncoder().encode(t);
    await N.fs('writeFile', '/pharo/nb-a.st', { data: enc('Smalltalk at: #NbFiledInA put: 61!\n') });
    await N.fs('writeFile', '/pharo/nb-b.st', { data: enc('Smalltalk at: #NbFiledInB put: (Smalltalk at: #NbFiledInA) + 1!\n') });
    fileIn(0x20000001, ['/pharo/nb-a.st', '/pharo/nb-b.st']);
    const ok = await filedIn(0x20000001);
    assert(ok.error === null && JSON.stringify(ok.files) === '["/pharo/nb-a.st","/pharo/nb-b.st"]', 'filed-in ' + JSON.stringify(ok));
    N.post(request(4, 'Smalltalk at: #NbFiledInB'));
    const v = await doneOf(N, 4);
    assert(v.status === 'ok' && JSON.stringify(v.values) === '["62"]', 'done ' + JSON.stringify(v));
    // a missing file: the error, and the kernel goes on
    fileIn(0x20000002, ['/pharo/nb-missing.st']);
    const bad = await filedIn(0x20000002);
    assert(typeof bad.error === 'string' && /nb-missing\.st/.test(bad.error), 'filed-in ' + JSON.stringify(bad));
    // a file-in that does not end: interrupt terminates it, as a cell's
    await N.fs('writeFile', '/pharo/nb-loop.st', { data: enc('[ true ] whileTrue!\n') });
    fileIn(0x20000003, ['/pharo/nb-loop.st']);
    await sleep(1000);
    assert(!events(N).some(e => e.ev === 'filed-in' && e.rid === 0x20000003), 'the loop runs');
    N.post({ type: 'interrupt' });
    const stopped = await filedIn(0x20000003, 5000);
    assert(stopped.error === 'interrupted', 'filed-in ' + JSON.stringify(stopped));
    N.post(request(5, '3 + 4'));
    const next = await doneOf(N, 5);
    assert(next.status === 'ok' && JSON.stringify(next.values) === '["7"]', 'done ' + JSON.stringify(next));
    // a malformed file-in is a bad request
    N.post({ type: 'input', text: JSON.stringify({ op: 'file-in', rid: 0x20000004, files: [] }) + '\n' });
    await waitFor('bad-request', () => events(N).some(e => e.ev === 'bad-request' && /file-in/.test(e.text)));
  });
  if (N) await N.close();
  current = S;

  await check('W-NB3 the events pause above 1 MiB of unacked bytes and resume below 512 KiB; an event of 300 KB and an attachment across messages are reassembled', async () => {
    const B = nb({ persist: false }, { autoAck: false });
    try {
      current = B;
      await waitFor('hello', () => { B.alive(); return B.ev.length; }, 60000);
      B.post({ type: 'ack', chars: B.evBytes });
      let acked = B.evBytes;
      // 200 displays of 50000 characters: 10 MB of events, far more than
      // a few slices write, so the cell cannot end before the pause
      B.post(request(1, '1 to: 200 do: [ :i | Notebook show: (Notebook text: (String new: 50000 withAll: $x)) ]. 1'));
      const settle = async () => {      // until the events stop growing
        let n = -1;
        for (let k = 0; k < 100 && n !== B.evBytes; k++) { n = B.evBytes; await sleep(300); }
        return n;
      };
      const stalled = await settle() - acked;
      B.alive();
      const early = events(B);
      assert(!early.some(e => e.ev === 'done'), 'stalled before the end');
      // (the worker pauses the VM only between slices, and how many events
      // of 50 KB a slice writes depends on the speed of the machine: it
      // stalled at 1.05 to 3.2 MB in 14 runs, and once not before the end of
      // 4 MB, so no bound above but the end, which is far beyond)
      assert(stalled >= (1 << 20), 'stalled above 1 MiB unacked (' + stalled + ' bytes)');
      assert(early.filter(e => e.ev === 'display').length < 200, 'stalled before the last display');
      // 600 KiB still unacked: still paused
      B.post({ type: 'ack', chars: stalled - 600 * 1024 });
      acked += stalled - 600 * 1024;
      const at = B.evBytes;
      await sleep(600);
      assert(B.evBytes === at, 'still paused above 512 KiB');
      B.post({ type: 'ack', chars: 200 * 1024 });
      await waitFor('more events', () => B.evBytes > at, 5000);
      console.log(`#   stalled at ${stalled} unacked bytes`);
      const timer = setInterval(() => B.post({ type: 'ack', chars: 1 << 30 }), 20);
      try {
        const done = await doneOf(B, 1, 120000);
        assert(done.status === 'ok', 'done ' + JSON.stringify(done));
        const shown = events(B).filter(e => e.ev === 'display');
        assert(shown.length === 200 && shown.every(e => e.rid === 1 && e.data === 'x'.repeat(50000)),
               shown.length + ' displays of 50000 x');
        // an event of 300 KB, and an attachment of 360000 bytes, which the
        // worker posts in more than one message (it coalesces up to 64 KB)
        B.post(request(2, 'Notebook text: (String new: 300000 withAll: $y)'));
        const big = await doneOf(B, 2, 60000);
        assert(big.status === 'ok' && big.values === null, 'done ' + JSON.stringify(big));
        const d = events(B).filter(e => e.ev === 'display' && e.rid === 2);
        assert(d.length === 1 && d[0].data === 'y'.repeat(300000), 'the display of 300000 y');
        const from = B.ev.length;
        B.post(request(3, '(Form extent: 300 @ 300 depth: 32) fillColor: Color red; yourself'));
        const form = await doneOf(B, 3, 60000);
        assert(form.status === 'ok' && form.values === null, 'done ' + JSON.stringify(form));
        const f = events(B).filter(e => e.ev === 'display' && e.rid === 3);
        assert(f.length === 1 && f[0].mime === 'image/x-pharo-bgra' && f[0].width === 300 && f[0].height === 300 &&
               f[0].attachment.length === 360000, 'the display of the Form: ' + JSON.stringify(f.map(e => e.bytes)));
        const px = f[0].attachment;
        let red = true;
        for (let i = 0; i < px.length; i += 4) red = red && px[i] === 0 && px[i + 1] === 0 && px[i + 2] === 255 && px[i + 3] === 255;
        assert(red, 'every pixel red, B G R A = 0 0 255 255: ' + Array.from(px.subarray(0, 8)));
        const messages = B.ev.length - from;
        assert(messages >= 2, 'the attachment came in ' + messages + ' message(s)');
        console.log(`#   the attachment of 360000 bytes in ${messages} messages`);
      } finally { clearInterval(timer); }
      current = S;                      // a failure shows the output of B
    } finally { await B.close(); }
  });

  await check('W-NB4 the notebook worker stores nothing: save, upload, prepare and a snapshot are ignored, resetStorage is refused', async () => {
    const before = new Map(memory.map), meta = JSON.stringify(ofLast('meta') || null);
    const gz = fs.readFileSync(path.join(webDir, manifest.files.find(f => f.path === imageName).url));
    // an upload that would not boot, which the kernel does not take
    const X = nb({ upload: { image: zlib.gunzipSync(gz).subarray(0, 1 << 20), changes: new Uint8Array(0) }, prepare: true });
    try {
      current = X;
      X.post(request(1, '3 + 4'));
      assert((await doneOf(X, 1)).status === 'ok', 'the first cell');
      assert(X.ready.source !== 'upload' && !X.ready.preparing, 'ready ' + JSON.stringify(X.ready));
      X.post({ type: 'save' });
      X.post({ type: 'resetStorage', id: 91 });
      const r = await X.reply('reset', 91);
      assert(r.type === 'reset' && r.error === 'not in notebook mode', 'reset ' + JSON.stringify(r));
      X.post(request(2, 'Smalltalk snapshot: true andQuit: false. 5'));
      const done = await doneOf(X, 2, 60000);
      assert(done.status === 'ok' && JSON.stringify(done.values) === '["5"]', 'done ' + JSON.stringify(done));
      X.post({ type: 'flush' });
      // longer than SETTLE_MS and SYNC_MS of the worker
      await sleep(6000);
      X.alive();
      const kinds = X.msgs.map(m => m.type);
      for (const k of ['storing', 'saved', 'edited', 'superseded', 'prepared'])
        assert(!kinds.includes(k), k + ' posted');
      assert(memory.map.size === before.size && [...before].every(([k, v]) => memory.map.get(k) === v) &&
             JSON.stringify(ofLast('meta') || null) === meta, 'the store changed: ' + [...memory.map.keys()]);
      assert(!X.msgs.some(m => m.type === 'output' && m.fd !== 3), 'no output on fds 1 and 2: ' + JSON.stringify(X.out));
      X.post(request(3, '6 * 7'));
      assert(JSON.stringify((await doneOf(X, 3)).values) === '["42"]', 'the kernel goes on');
    } finally { await X.close(); current = S; }
  });

  await check('11 a store that refuses: saved {error} says Download, and the REPL goes on', async () => {
    storeFails = Object.assign(new Error('the quota is exceeded'), { name: 'QuotaExceededError' });
    try {
      const n = S.saved.length;
      S.post({ type: 'save' });
      await waitFor('saved', () => S.saved.length > n, 60000);
      const m = S.saved[n];
      assert(m.error && /Download/.test(m.error) && /no room/.test(m.error), 'saved ' + JSON.stringify(m));
      await S.prompt(30000);
      S.send('3 + 4\n');
      await S.expectOut(val('7'));
      await S.prompt();
    } finally { storeFails = null; }
  });

  await check('12 upload: boots the uploaded image, which becomes the slot once it prompts', async () => {
    assert(saved, 'no saved image');
    memory.map.clear();
    const U = session({ upload: { image: saved, changes: new TextEncoder().encode('"VERSION:1.0"!') } });
    try {
      await waitFor('ready', () => U.ready || U.crash || U.error, 60000);
      U.alive();
      // (before the REPL runs, the version is the one in the bytes of the image)
      assert(U.ready.source === 'upload' && U.ready.persisted === false && U.ready.prepared === !!manifest.world &&
             U.ready.webPackage === (manifest.world ? webPackage : 0), 'ready ' + JSON.stringify(U.ready));
      assert(!memory.map.size, 'nothing stored before the first prompt');
      await U.prompt(60000);
      await waitFor('saved {upload}', () => U.saved.length, 30000);
      const m = U.saved[0];
      assert(m.upload === true && !m.error && m.bytes === saved.length && m.prepared === !!manifest.world,
             'saved ' + JSON.stringify(m));
      assert(U.msgs.indexOf(m) > U.msgs.findIndex(x => x.type === 'state' && x.state === WAITING), 'after the first WAITING');
      assert(!fetched(U, imageName) && !fetched(U, changesName), 'nothing fetched for the image');
      U.send('Smalltalk at: #HarnessMarker\n');
      await U.expectOut(val('4242'));
      await U.prompt();
      assert(sha256(new Uint8Array(await ofLast('Pharo.image').arrayBuffer())) === sha256(saved),
             'the slot holds the upload');
      // and it is this VM's own: its .changes is stored again
      const before = ofLast('Pharo.changes').size;
      U.send("Object compile: 'harnessProbeU ^ 5' classified: 'harness'. #u\n");
      await U.expectOut(val('#u'));
      await U.prompt();
      U.post({ type: 'flush' });
      await waitFor('the .changes stored', () => ofLast('Pharo.changes').size > before, 3000);
    } finally { await U.close(); }
  });

  await check('13 resetStorage empties the store; the next worker downloads the image; a damaged slot is still persisted', async () => {
    S.post({ type: 'resetStorage', id: 131 });
    const r = await S.reply('reset', 131);
    assert(r.type === 'reset' && !r.error && r.slot === S.saved[0].slot.slot, 'reset ' + JSON.stringify(r));
    assert(![...memory.map.keys()].some(k => k.startsWith('slot/' + r.slot + '/')), 'the slot of S deleted: ' +
           [...memory.map.keys()]);
    // (and the slot of the upload of 12, for the next worker)
    memory.map.clear();
    const D = session();
    try {
      await D.started();
      assert(D.ready.source === 'download' && D.ready.persisted === false, 'ready ' + JSON.stringify(D.ready));
      assert(fetched(D, imageName), 'the image was fetched');
      D.send('Smalltalk at: #HarnessMarker ifAbsent: [ #none ]\n');
      await D.expectOut(val('#none'));
    } finally { await D.close(); }
    // a slot whose image cannot be read: the image is downloaded, and
    // persisted says that there is a slot, which resetStorage deletes
    await memory.write([['Pharo.image', 'not an image'], ['Pharo.changes', new Uint8Array(1)],
                        ['meta', { id: 'damaged', image: 'Pharo.image', changes: 'Pharo.changes' }]]);
    const E = session();
    try {
      await E.started();
      assert(E.ready.source === 'download' && E.ready.persisted === true &&
             /^the saved image could not be read \(the saved image is damaged\)$/.test(E.ready.storageError),
             'ready ' + JSON.stringify(E.ready));
      assert(fetched(E, imageName), 'the image was fetched');
      E.post({ type: 'resetStorage', id: 132 });
      const e = await E.reply('reset', 132);
      assert(e.type === 'reset' && !e.error && memory.map.size === 0, 'reset ' + JSON.stringify(e));
    } finally { await E.close(); }
  });

  await check('14 init.display: PharoDisplay gives the webDisplay and handles the display messages', async () => {
    const W = session({ persist: false, display: { canvas: 'stub' } }, { display: true });
    try {
      await W.started();
      const created = W.msgs.find(m => m.type === 'display' && m.kind === 'created');
      assert(created && created.init.canvas === 'stub', 'created ' + JSON.stringify(created));
      assert(W.msgs.indexOf(created) < W.msgs.indexOf(W.ready), 'created before ready');
      // the display gets the driver before the first slice, whatever the page sends
      const attach = W.msgs.find(m => m.type === 'display' && m.kind === 'handle');
      assert(attach && attach.what === 'attach' && attach.state === 0 && attach.dead === false &&
             W.msgs.indexOf(attach) < W.msgs.indexOf(W.ready), 'attach ' + JSON.stringify(attach));
      W.mark();
      W.post({ type: 'display', what: 'ping' });
      const handled = await waitFor('handled', () => W.msgsSince().find(m => m.type === 'display' && m.kind === 'handled'));
      assert(handled.what === 'ping', 'handled ' + JSON.stringify(handled));
      W.send('(Smalltalk at: #OSWebDriver ifAbsent: [ nil ]) ifNil: [ #none ] ifNotNil: [ :c | c isSuitable ]\n');
      await W.prompt();
      assert(W.since() === (manifest.world ? 'true' : '#none') + '\nst> ', 'output ' + JSON.stringify(W.since()));
    } finally { await W.close(); }
  });

  await check('15 two workers on one slot: once one saves, the other stops storing its .changes', async () => {
    // Two tabs, or the Console and the world: the image of a slot reads its
    // sources at offsets of its own .changes, so the .changes of a VM that
    // runs an older image must not replace it
    memory.map.clear();
    const P = session();
    let Q = null;
    const stored = () => ofLast('Pharo.changes');
    const sourceOf = async (s, selector) => {
      s.send('(Object >> #' + selector + ') sourceCode\n');
      await s.prompt();
      return s.since();
    };
    try {
      await P.started();
      P.post({ type: 'save' });
      await waitFor('saved', () => P.saved.length, 60000);
      await P.prompt(60000);
      Q = session();
      await Q.started();
      assert(Q.ready.source === 'saved' && Q.ready.persisted, 'Q boots from the slot of P: ' + JSON.stringify(Q.ready));
      current = P;
      P.send("Object compile: 'tabProbeP ^ ''the source of P''' classified: 'harness'. #p\n");
      await P.expectOut(val('#p'));
      await P.prompt();
      P.post({ type: 'save' });
      await waitFor('saved again', () => P.saved.length > 1, 60000);
      await P.prompt(60000);
      assert(!P.saved[1].error, 'saved ' + JSON.stringify(P.saved[1]));
      const slot = ofLast('meta'), changes = stored();
      // Q compiles a method at the offset where P's is, in its own .changes
      current = Q;
      Q.send("Object compile: 'tabProbeQ ^ ''Q wrote this, longer than the method of P, at the same offset''' " +
             "classified: 'harness'. #q\n");
      await Q.expectOut(val('#q'));
      await Q.prompt();
      const t = now();
      await waitFor('superseded', () => Q.superseded, 12000);
      console.log(`#   Q superseded after ${(now() - t).toFixed(0)} ms`);
      Q.post({ type: 'flush' });
      await sleep(500);
      assert(ofLast('meta').id === slot.id && stored() === changes, 'the slot is still the one of P');
      assert(!P.superseded, 'P was not superseded');
      // P still owns it
      current = P;
      P.send("Object compile: 'tabProbeP2 ^ 2' classified: 'harness'. #p2\n");
      await P.expectOut(val('#p2'));
      await P.prompt();
      P.post({ type: 'flush' });
      await waitFor('the .changes of P stored', () => stored() !== changes, 3000);
      const R = session();
      try {
        await R.started();
        const got = await sourceOf(R, 'tabProbeP');
        assert(/the source of P/.test(got), 'the source in the slot: ' + JSON.stringify(got));
      } finally { await R.close(); }
      // Q saves: the slot is Q's now, and P is the one superseded
      current = Q;
      Q.post({ type: 'save' });
      await waitFor('Q saved', () => Q.saved.length, 60000);
      await Q.prompt(60000);
      assert(!Q.saved[0].error && ofLast('meta').id !== slot.id, 'the slot of Q');
      const ofQ = stored();
      current = P;
      P.send("Object compile: 'tabProbeP3 ^ 3' classified: 'harness'. #p3\n");
      await P.expectOut(val('#p3'));
      await P.prompt();
      P.post({ type: 'flush' });
      await waitFor('P superseded', () => P.superseded, 3000);
      assert(stored() === ofQ, 'the .changes of Q stays');
      const T = session();
      try {
        await T.started();
        const got = await sourceOf(T, 'tabProbeQ');
        assert(/Q wrote this/.test(got), 'the source in the slot: ' + JSON.stringify(got));
      } finally { await T.close(); }
    } finally {
      await P.close();
      if (Q) await Q.close();
      current = S;
    }
  });

  await check('16 a database that cannot be opened: ready {storageError}; Save says Download; the REPL goes on', async () => {
    storeUnavailable = Object.assign(new Error('The operation is insecure.'), { name: 'InvalidStateError', unavailable: true });
    const N = session();
    try {
      await N.started();
      const r = N.ready;
      assert(r.source === 'download' && !r.persisted &&
             /^this browser does not keep images here \(The operation is insecure\.\); use Download/.test(r.storageError),
             'ready ' + JSON.stringify(r));
      N.post({ type: 'save' });
      await waitFor('saved', () => N.saved.length, 60000);
      assert(N.saved[0].error && /Download/.test(N.saved[0].error), 'saved ' + JSON.stringify(N.saved[0]));
      await N.prompt(60000);
      N.send('3 + 4\n');
      await N.expectOut(val('7'));
      await N.prompt();
    } finally { storeUnavailable = null; await N.close(); }
  });

  await check('17 vm-storage.js: guarded writes, a fresh id per save, meta, a load during a save, an IndexedDB that fails to open', async () => {
    const m = PharoStorage.memory(), st = PharoStorage.open(m), bytes = n => new Uint8Array(n);
    assert(await st.meta() === null, 'no meta in an empty store');
    // (storage.test.mjs tests the slots: these are those of one slot)
    const a = await st.save(bytes(3), bytes(2), { build: 'x' });
    const b = await st.save(bytes(3), bytes(2), { build: 'x' }, null, a);
    const k = f => keyOf(a.slot, f);
    assert(a.id && b.id && a.id !== b.id && b.slot === a.slot, 'ids ' + a.id + ' ' + b.id);
    assert(JSON.stringify(await st.meta(a.slot)) === JSON.stringify(b), 'meta is that of the last save');
    assert(await st.syncChanges(bytes(5), a) === null, 'the slot of a is gone');
    assert(m.map.get(k('Pharo.changes')).size === 2, 'nothing written');
    const b2 = await st.syncChanges(bytes(7), b);
    assert(b2 && b2.id === b.id && b2.changesSize === 7 && m.map.get(k('meta')).changesSize === 7, 'b synced');
    await st.reset();
    assert(await st.syncChanges(bytes(9), b2) === null && !m.map.size, 'nothing after a reset');
    assert(await st.meta(a.slot) === null, 'no meta after a reset');
    // another page saves between the reads of load: it reads that slot, whole
    const r = await st.save(bytes(1), bytes(1), {});
    let raced = false;
    const racing = Object.assign({}, m, { get: async key => {
      const v = await m.get(key);
      if (key === keyOf(r.slot, 'Pharo.image') && !raced) {
        raced = true;
        await st.save(bytes(4), bytes(4), {}, null, null, { slot: r.slot });
      }
      return v;
    } });
    const got = await PharoStorage.open(racing).load();
    assert(raced && got.image.length === 4 && got.changes.length === 4 && got.meta.imageSize === 4,
           'load during a save: ' + (got && [got.image.length, got.changes.length]));
    const refused = { open() {
      const r = {};
      setTimeout(() => { r.error = Object.assign(new Error('The operation is insecure.'), { name: 'SecurityError' }); r.onerror(); });
      return r;
    } };
    let e = null;
    try { await PharoStorage.open(PharoStorage.indexedDB(refused)).load(); } catch (x) { e = x; }
    assert(e && e.unavailable === true && e.name === 'SecurityError' && /insecure/.test(e.message), 'load: ' + e);
    // the .sources of a slot: saved, loaded, kept as stored by a save of the
    // slot that has it, written again when another page saved meanwhile,
    // deleted by a save without one
    await st.reset();
    const src = { name: 'Other.sources', data: new Blob([bytes(11)]) };
    const s1 = await st.save(bytes(3), bytes(2), {}, src, null);
    const ks = f => keyOf(s1.slot, f);
    const stored = m.map.get(ks('Pharo.sources'));
    assert(s1.sources === ks('Pharo.sources') && s1.sourcesName === 'Other.sources' && s1.sourcesSize === 11 &&
           stored.size === 11, 'saved with its .sources: ' + JSON.stringify(s1));
    const l1 = await st.load();
    assert(l1.sources && l1.sources.name === 'Other.sources' && l1.sources.data.length === 11, 'loaded with it');
    const s2 = await st.save(bytes(4), bytes(2), {}, src, s1);
    assert(m.map.get(ks('Pharo.sources')) === stored && m.map.get(ks('meta')).id === s2.id && s2.sourcesSize === 11,
           'kept as stored when the slot had it');
    const other = await st.save(bytes(5), bytes(2), {}, null, null, { slot: s1.slot });
    assert(!m.map.has(ks('Pharo.sources')) && !other.sources, 'deleted by a save without one');
    const s3 = await st.save(bytes(4), bytes(2), {}, { name: 'Other.sources', data: bytes(11) }, s2);
    assert(m.map.get(ks('Pharo.sources')).size === 11 && s3.sourcesName === 'Other.sources', 'written again once superseded');
    const l3 = await st.load();
    assert(l3.image.length === 4 && l3.sources.data.length === 11, 'the slot of s3');
    m.map.delete(ks('Pharo.sources'));
    e = null;
    try { await st.load(); } catch (x) { e = x; }
    assert(e && /\.sources of the saved image is missing/.test(e.message), 'a missing .sources: ' + e);
    // the version of OSWindow-Web of a slot, and of the slots of before the versions
    const versions = [{ webPackage: 3, prepared: true }, { webPackage: 1, prepared: false }, { webPackage: 0 },
                      { prepared: true }, { prepared: false }, {}, null, { webPackage: 'x', prepared: true }]
      .map(PharoStorage.webPackage);
    assert(JSON.stringify(versions) === '[3,1,0,1,0,null,null,1]', 'webPackage ' + JSON.stringify(versions));
  });

  await check('18 an upload with a .sources of its own: in /pharo, not fetched; the slot keeps it; a save does not write it again', async () => {
    memory.map.clear();
    // the .sources of the site, with a line more: the same name, another size
    const site = manifestFile(sourcesName);
    const own = Buffer.concat([site, Buffer.from('\r"harness: a .sources of its own"\r')]);
    const image = manifestFile(imageName), changes = manifestFile(changesName);
    const sizeOfSources = '(FileLocator imageDirectory / ' + JSON.stringify(sourcesName).replace(/"/g, "'") + ') size\n';
    let ofU = null;                     // the slot of U, which R saves into too
    // Blobs, as open-image.js gives them
    const U = session({ upload: { image: new Blob([image]), changes: new Blob([changes]),
                                  sources: { name: sourcesName, data: new Blob([own]) } } });
    try {
      await U.started();
      assert(U.ready.source === 'upload' && U.ready.sources === sourcesName, 'ready ' + JSON.stringify(U.ready));
      assert(!fetched(U, sourcesName) && !fetched(U, imageName), 'nothing fetched: ' + U.log.join(' '));
      U.send(sizeOfSources);
      await U.expectOut(val(String(own.length)));
      await U.prompt();
      U.send('(Object >> #printString) sourceCode lines first\n');
      await U.expectOut(val("'printString'"));
      await U.prompt();
      await waitFor('saved {upload}', () => U.saved.length, 30000);
      assert(!U.saved[0].error, 'saved ' + JSON.stringify(U.saved[0]));
      ofU = U.saved[0].slot.slot;
      const meta = ofLast('meta');
      assert(meta.sourcesName === sourcesName && meta.sourcesSize === own.length &&
             ofLast('Pharo.sources').size === own.length, 'the slot keeps it: ' + JSON.stringify(meta));
    } finally { await U.close(); }
    const R = session();
    try {
      await R.started();
      current = R;
      assert(R.ready.source === 'saved' && R.ready.sources === sourcesName, 'ready ' + JSON.stringify(R.ready));
      assert(!fetched(R, sourcesName), 'the .sources of the site is not fetched: ' + R.log.join(' '));
      R.send(sizeOfSources);
      await R.expectOut(val(String(own.length)));
      await R.prompt();
      const stored = ofLast('Pharo.sources');
      R.post({ type: 'save' });
      await waitFor('saved', () => R.saved.length, 60000);
      await R.prompt(60000);
      const meta = ofLast('meta');
      assert(!R.saved[0].error && meta.sourcesName === sourcesName, 'saved ' + JSON.stringify(R.saved[0]));
      assert(ofLast('Pharo.sources') === stored, 'the .sources was written again');
    } finally { await R.close(); current = S; }
    // the .sources of the site, given: not fetched, and not kept in the slot,
    // a new one (an upload never replaces a slot)
    const M = session({ upload: { name: 'given.image', image, changes, sources: { name: sourcesName, data: site } } });
    try {
      await M.started();
      assert(M.ready.sources === sourcesName && !fetched(M, sourcesName), 'not fetched: ' + M.log.join(' '));
      await waitFor('saved {upload}', () => M.saved.length, 30000);
      const m = M.saved[0], k = f => PharoStorage.keyOf(m.slot.slot, f);
      assert(m.created && m.slot.slot !== ofU && m.slot.name === 'given.image', 'saved ' + JSON.stringify(m));
      assert(!memory.map.get(k('meta')).sources && !memory.map.has(k('Pharo.sources')) &&
             memory.map.get(k('meta')).origin === 'upload:given.image', 'the slot has no .sources of its own');
      assert(memory.map.get(keyOf(ofU, 'meta')).sourcesName === sourcesName &&
             memory.map.get(keyOf(ofU, 'Pharo.sources')).size === own.length, 'the slot of U stays');
    } finally { await M.close(); }
  });

  const stockDir = path.join(webDir, '..', 'image', 'stock');
  const stock = manifest.world && fs.existsSync(path.join(stockDir, 'Pharo.image'))
    ? { image: fs.readFileSync(path.join(stockDir, 'Pharo.image')), changes: fs.readFileSync(path.join(stockDir, 'Pharo.changes')) }
    : null;
  let prepared = null;
  if (!stock) console.log('# skip 19: no world image, or no stock image in ' + stockDir);
  else await check('19 init.prepare: a stock image in the world is prepared in the REPL, saved, and kept; or says why not', async () => {
    const world = { mode: 'world', prepare: true, display: { canvas: 'stub' } };
    let ofF = null;                     // the slot of F
    // an OSWindow-Web.st that defines nothing: web-bootstrap.st fails, and
    // the image is not saved (but kept, as it booted)
    memory.map.clear();
    const F = session(Object.assign({ upload: stock }, world), { display: true, override: { '/st/OSWindow-Web.st': '' } });
    try {
      await waitFor('prepared', () => F.prepared || F.crash || F.exit !== null, 120000);
      assert(F.ready.preparing === true && F.ready.prepared === false, 'ready ' + JSON.stringify(F.ready));
      assert(!F.msgs.some(m => m.type === 'display'), 'no display while preparing');
      assert(F.prepared.saved === false && /OSWebDriver/.test(F.prepared.error || ''), 'prepared ' + JSON.stringify(F.prepared));
      await waitFor('saved {upload}', () => F.saved.length, 30000);
      await sleep(500);
      assert(F.saved.length === 1 && F.saved[0].upload && !F.saved[0].prepared && ofLast('meta').prepared === false,
             'only the upload was stored: ' + JSON.stringify(F.saved));
      ofF = F.saved[0].slot.slot;
    } finally { await F.close(); }
    const t = now();
    const P = session(Object.assign({ upload: stock }, world), { display: true });
    try {
      current = P;
      await waitFor('prepared', () => P.prepared || P.crash || P.exit !== null, 300000);
      P.alive();
      assert(!P.prepared.error && P.prepared.saved === true, 'prepared ' + JSON.stringify(P.prepared));
      console.log(`#   prepared in ${((now() - t) / 1000).toFixed(1)} s`);
      const saves = P.saved.map(m => [!!m.upload, m.prepared, m.webPackage, !!m.error]);
      assert(JSON.stringify(saves) === JSON.stringify([[true, false, 0, false], [false, true, webPackage, false]]),
             'saved ' + JSON.stringify(P.saved));
      assert(P.msgs.indexOf(P.prepared) > P.msgs.indexOf(P.saved[1]), 'prepared after saved');
      assert(P.prepared.webPackage === webPackage, 'prepared ' + JSON.stringify(P.prepared));
      // (the upload is kept in a slot of its own, not F's; the image that
      // PREPARE saved goes into it, which prepared says)
      const slot = P.saved[0].slot.slot;
      assert(slot !== ofF && P.saved[1].slot.slot === slot && P.prepared.slot === slot,
             'prepared.slot ' + JSON.stringify(P.prepared) + ' ' + JSON.stringify(P.saved));
      prepared = slot;
      const meta = memory.map.get(PharoStorage.keyOf(slot, 'meta'));
      assert(meta.prepared === true && meta.webPackage === webPackage, 'the slot is prepared: ' + JSON.stringify(meta));
      assert(memory.map.get(keyOf(ofF, 'meta')).prepared === false, 'F\'s is not');
    } finally { await P.close(); current = S; }
    // the page then boots prepared.slot (world.js onPrepared), as the last one does too
    for (const init of [{ slot: prepared }, {}]) {
      const W = session(Object.assign({}, world, init), { display: true });
      try {
        await waitFor('ready', () => W.ready || W.crash, 60000);
        assert(W.ready.source === 'saved' && W.ready.prepared === true && W.ready.preparing === false &&
               W.ready.slot.slot === prepared, 'ready ' + JSON.stringify(W.ready));
        assert(W.msgs.some(m => m.type === 'display' && m.kind === 'created'), 'a display');
      } finally { await W.close(); }
    }
  });

  // ---- the versions of OSWindow-Web (manifest.webPackage)
  const versions = manifest.world && webPackage >= 2;
  if (!versions) console.log('# skip 20-23: ' + (manifest.world ? 'manifest.webPackage is ' + manifest.webPackage
                                                                : 'no world image'));
  const world = { mode: 'world', prepare: true, display: { canvas: 'stub' } };
  // the image of the site, made what an earlier site saved: OSWindow-Web
  // without the versions, and bitmap fonts
  const OLDER = 'OSWebDriver class removeSelector: #packageVersion; removeSelector: #packageMarker. ' +
                'FreeTypeSystemSettings loadFt2Library: false. StandardFonts setSmallBitmapFonts. #older\n';
  const FONT = '| f | f := StandardFonts defaultFont. ((f respondsTo: #realFont) ifTrue: [ f realFont ] ' +
               'ifFalse: [ f ]) class name\n';
  // the class of the default font that a preparation gives
  const fontClass = manifest.fonts === 'freetype' ? '#FreeTypeFont' : '#StrikeFont';
  // a slot of version 1, the one of case 20
  let older = null;

  if (versions) await check('20 a Console save of an image with an older OSWindow-Web keeps its version (1): not prepared', async () => {
    memory.map.clear();
    const C = session();
    try {
      current = C;
      await C.started();
      assert(C.ready.webPackage === webPackage && C.ready.prepared === true, 'ready ' + JSON.stringify(C.ready));
      C.send(OLDER);
      await C.expectOut(val('#older'));
      await C.prompt();
      C.post({ type: 'save' });
      await waitFor('saved', () => C.saved.length, 60000);
      await C.prompt(60000);
      const m = C.saved[0];
      assert(!m.error && m.webPackage === 1 && m.prepared === false, 'saved ' + JSON.stringify(m));
      const meta = ofLast('meta');
      assert(meta.webPackage === 1 && meta.prepared === false, 'meta ' + JSON.stringify(meta));
      older = new Map(memory.map);
    } finally { await C.close(); current = S; }
    // the Console boots it as it is, and does not prepare it
    const R = session();
    try {
      current = R;
      await R.started();
      assert(R.ready.source === 'saved' && R.ready.webPackage === 1 && R.ready.prepared === false &&
             R.ready.preparing === false, 'ready ' + JSON.stringify(R.ready));
      R.send('OSWebDriver class canUnderstand: #packageVersion\n');
      await R.expectOut(val('false'));
      await R.prompt();
      R.send(FONT);
      await R.expectOut(val('#StrikeFont'));
      await R.prompt();
    } finally { await R.close(); current = S; }
  });

  if (versions) await check('21 a preparation that leaves another version: prepared {error, webPackage}, once, and the REPL goes on', async () => {
    assert(older, 'no slot of version 1');
    memory.map.clear();
    for (const [k, v] of older) memory.map.set(k, v);
    // a web-bootstrap.st that leaves the package as it is
    const F = session(world, { display: true, override: { '/st/web-bootstrap.st': "'harness: left as it is' size" } });
    try {
      current = F;
      await waitFor('prepared', () => F.prepared || F.crash || F.exit !== null, 120000);
      F.alive();
      assert(F.ready.source === 'saved' && F.ready.preparing === true && F.ready.prepared === false &&
             F.ready.webPackage === 1, 'ready ' + JSON.stringify(F.ready));
      const p = F.prepared;
      assert(p.saved === true && p.webPackage === 1 &&
             p.error === 'web-bootstrap.st left version 1 of OSWindow-Web in the image, but this site has version ' +
                         webPackage, 'prepared ' + JSON.stringify(p));
      // no loop: it is said once, nothing is typed again, and the VM waits
      await sleep(2000);
      F.alive();
      assert(F.msgs.filter(m => m.type === 'prepared').length === 1, 'prepared once');
      assert(F.saved.length === 1 && F.saved[0].webPackage === 1 && !F.saved[0].prepared, 'saved ' + JSON.stringify(F.saved));
      assert(!F.msgs.some(m => m.type === 'display'), 'no display');
      assert(F.states[F.states.length - 1] === WAITING, 'the REPL waits: ' + F.states.slice(-3));
      const meta = ofLast('meta');
      assert(meta.webPackage === 1 && meta.prepared === false, 'meta ' + JSON.stringify(meta));
      F.send('3 + 4\n');
      await F.expectOut(val('7'));
    } finally { await F.close(); current = S; }
  });

  if (versions) await check('22 a slot of before the versions (prepared, no webPackage) is prepared once on the world boot, with its fonts', async () => {
    assert(older, 'no slot of version 1');
    memory.map.clear();
    for (const [k, v] of older) memory.map.set(k, v);
    // the meta that the site wrote before the versions
    const meta = Object.assign({}, ofLast('meta'), { prepared: true });
    delete meta.webPackage;
    memory.map.set(lastKey('meta'), meta);
    const t = now();
    const P = session(world, { display: true });
    try {
      current = P;
      await waitFor('prepared', () => P.prepared || P.crash || P.exit !== null, 300000);
      P.alive();
      console.log(`#   prepared again in ${((now() - t) / 1000).toFixed(1)} s`);
      assert(P.ready.source === 'saved' && P.ready.preparing === true && P.ready.prepared === false &&
             P.ready.webPackage === 1 && P.ready.fonts === (manifest.fonts || null), 'ready ' + JSON.stringify(P.ready));
      assert(!P.prepared.error && P.prepared.saved === true && P.prepared.webPackage === webPackage,
             'prepared ' + JSON.stringify(P.prepared));
      assert(P.saved.length === 1 && P.saved[0].prepared === true && P.saved[0].webPackage === webPackage,
             'saved ' + JSON.stringify(P.saved));
      const now2 = ofLast('meta');
      assert(now2.prepared === true && now2.webPackage === webPackage, 'meta ' + JSON.stringify(now2));
    } finally { await P.close(); current = S; }
    // the image has the package of the site, and the fonts of the preparation
    const R = session();
    try {
      current = R;
      await R.started();
      assert(R.ready.source === 'saved' && R.ready.webPackage === webPackage && R.ready.prepared === true,
             'ready ' + JSON.stringify(R.ready));
      R.send('OSWebDriver packageVersion\n');
      await R.expectOut(val(String(webPackage)));
      await R.prompt();
      R.send(FONT);
      await R.expectOut(val(fontClass));
      await R.prompt();
    } finally { await R.close(); current = S; }
  });

  if (versions) await check('23 a current slot opens the world directly', async () => {
    const W = session(world, { display: true });
    try {
      current = W;
      await waitFor('ready', () => W.ready || W.crash, 60000);
      W.alive();
      assert(W.ready.source === 'saved' && W.ready.prepared === true && W.ready.preparing === false &&
             W.ready.webPackage === webPackage, 'ready ' + JSON.stringify(W.ready));
      assert(W.msgs.some(m => m.type === 'display' && m.kind === 'created'), 'a display');
      await sleep(1000);
      W.alive();
      assert(!W.prepared && !W.saved.length, 'not prepared again: ' + JSON.stringify(W.saved));
    } finally { await W.close(); current = S; }
  });

  // ---- the libraries of the FFI
  const libraries = manifest.libraries || [];
  if (!libraries.length) console.log('# skip 24: manifest.libraries is ' + JSON.stringify(manifest.libraries));
  else await check(`24 the placeholders of the FFI, ${libraries.join(', ')}: empty files of /pharo; ` +
                    'CairoLibrary finds libcairo.so.2 there', async () => {
    const L = session({ persist: false });
    try {
      current = L;
      await L.started();
      L.post({ type: 'fs', id: 2401, op: 'listDir', path: '/pharo' });
      const d = await L.reply('fs-result', 2401);
      for (const [i, name] of libraries.entries()) {
        assert(d.entries.includes(name), name + ' listed: ' + JSON.stringify(d.entries));
        L.post({ type: 'fs', id: 2410 + i, op: 'readFile', path: '/pharo/' + name });
        const f = await L.reply('fs-result', 2410 + i);
        assert(f.type === 'fs-result' && f.data.length === 0, name + ' is empty: ' + JSON.stringify(f).slice(0, 200));
      }
      if (libraries.includes('libcairo.so.2')) {
        L.send('CairoLibrary uniqueInstance libraryName\n');
        await L.expectOut(val("'/pharo/libcairo.so.2'"));
        await L.prompt();
      }
    } finally { await L.close(); current = S; }
  });

  // ---- version 2 of OSWindow-Web to 3: the AthensCairoSurface extension
  const athens = versions && webPackage >= 3 && libraries.includes('libcairo.so.2') && stock;
  if (!athens) console.log('# skip 25: ' + (!versions ? 'no versions (see 20-23)'
                                           : webPackage < 3 ? 'manifest.webPackage is ' + webPackage
                                           : !stock ? 'no stock image in ' + stockDir : 'no libcairo.so.2'));
  // The methods of AthensCairoSurface in OSWindow-Web, one per line of
  // <file>: the selector, after 'class ' on the class side; answers how many
  const EXTENSION = file => '| out | out := OrderedCollection new. { AthensCairoSurface. AthensCairoSurface class } do: ' +
    '[ :c | (c methods select: [ :m | m protocolName asString asLowercase = \'*oswindow-web\' ]) do: [ :m | ' +
    'out add: (c isMeta ifTrue: [ \'class \' ] ifFalse: [ \'\' ]) , m selector ] ]. ' +
    `'${file}' asFileReference writeStreamDo: [ :s | out sorted do: [ :l | s nextPutAll: l; nextPut: Character lf ] ]. ` +
    'out size\n';
  // Athens on its own, and a blue Roassal box, whose centre is the centre
  // of its canvas: the red and yellow of an error morph cannot pass for it
  const SURFACE = '[ AthensCairoSurface extent: 4 @ 4. #drawn ] on: Error do: [ :e | e messageText ]\n';
  const ROASSAL = '| c f p | c := RSCanvas new. c add: (RSBox new size: 40; color: Color blue; yourself). ' +
    'f := (c createMorph extent: 100 @ 100; yourself) imageForm. p := f colorAt: 50 @ 50. ' +
    '{ p red. p green. p blue } collect: [ :x | (x * 255) rounded ]\n';
  if (athens) await check('25 an image of version 2, whose Athens needs the SurfacePlugin, is prepared to 3 on the world boot; then Roassal draws', async () => {
    memory.map.clear();
    // the site's image in the Console: which methods the extension has
    const C = session();
    let extension = null;
    try {
      current = C;
      await C.started();
      C.send(EXTENSION('/pharo/extension.txt'));
      await C.expectOut(/(^|> )[1-9][0-9]*\n/m);
      await C.prompt();
      C.post({ type: 'fs', id: 2501, op: 'readFile', path: '/pharo/extension.txt' });
      extension = new TextDecoder().decode((await C.reply('fs-result', 2501)).data);
      const methods = extension.split('\n').filter(l => l);
      assert(methods.includes('class registerSurface:') && methods.includes('asForm'), 'the extension: ' + methods);
      // their stock versions, from the stock image
      const K = session({ persist: false, upload: stock });
      const stockFiles = [];
      try {
        current = K;
        await K.started();
        for (const [i, method] of methods.entries()) {
          const [cls, selector] = method.startsWith('class ')
            ? ['AthensCairoSurface class', method.slice(6)] : ['AthensCairoSurface', method];
          K.send(`| m | m := ${cls} compiledMethodAt: #${selector} ifAbsent: [ nil ]. m ifNotNil: [ ` +
                 `'/pharo/stock-${i}.st' asFileReference writeStreamDo: [ :s | s nextPutAll: m sourceCode ]. ` +
                 `'/pharo/stock-${i}.protocol' asFileReference writeStreamDo: [ :s | s nextPutAll: m protocolName asString ] ]. ` +
                 `m isNil\n`);
          await K.expectOut(/(^|> )(true|false)\n/m);
          const absent = /(^|> )true\n/m.test(K.since());
          await K.prompt();
          const file = { cls, selector, absent, source: null, protocol: null };
          if (!absent) {
            for (const [key, ext] of [['source', 'st'], ['protocol', 'protocol']]) {
              K.post({ type: 'fs', id: 2510 + 2 * i + (key === 'source' ? 0 : 1), op: 'readFile', path: `/pharo/stock-${i}.${ext}` });
              file[key] = (await K.reply('fs-result', 2510 + 2 * i + (key === 'source' ? 0 : 1))).data;
            }
          }
          stockFiles.push(file);
        }
      } finally { await K.close(); current = C; }
      assert(stockFiles.some(f => !f.absent), 'the stock image has none of ' + methods);
      console.log(`#   the extension: ${methods.join(', ')}; the stock image lacks ` +
                  (stockFiles.filter(f => f.absent).map(f => f.selector).join(', ') || 'none of them'));
      // the image made what a site of version 2 saved: the stock methods
      // back in their package, and version 2
      for (const [i, f] of stockFiles.entries()) {
        if (f.absent) {
          C.send(`${f.cls} removeSelector: #${f.selector}. #removed\n`);
          await C.expectOut(val('#removed'));
        } else {
          for (const [key, ext] of [['source', 'st'], ['protocol', 'protocol']]) {
            C.post({ type: 'fs', id: 2550 + 2 * i + (key === 'source' ? 0 : 1), op: 'writeFile',
                     path: `/pharo/stock-${i}.${ext}`, data: f[key] });
            await C.reply('fs-result', 2550 + 2 * i + (key === 'source' ? 0 : 1));
          }
          C.send(`${f.cls} compile: '/pharo/stock-${i}.st' asFileReference contents ` +
                 `classified: '/pharo/stock-${i}.protocol' asFileReference contents. #restored\n`);
          await C.expectOut(val('#restored'));
        }
        await C.prompt();
      }
      C.send("OSWebDriver class compile: 'packageVersion ^ 2'; compile: 'packageMarker ^ #OSWindowWebPackage2'. " +
             'OSWebDriver packageVersion\n');
      await C.expectOut(val('2'));
      await C.prompt();
      C.send(EXTENSION('/pharo/extension-2.txt'));
      await C.expectOut(val('0'));
      await C.prompt();
      // (the web VMs have no SurfacePlugin, cmake/plugins.cmake)
      C.send(SURFACE);
      await C.prompt();
      assert(/(^|> )'Unable to register surface with SurfacePlugin'\n/m.test(C.since()),
             'Athens of version 2: ' + JSON.stringify(C.since() + C.errSince()).slice(0, 400));
      C.post({ type: 'save' });
      await waitFor('saved', () => C.saved.length, 60000);
      await C.prompt(60000);
      const m = C.saved[0];
      assert(!m.error && m.webPackage === 2 && m.prepared === false, 'saved ' + JSON.stringify(m));
      const meta = ofLast('meta');
      assert(meta.webPackage === 2 && meta.prepared === false, 'meta ' + JSON.stringify(meta));
    } finally { await C.close(); current = S; }
    // the world boot prepares it
    const t = now();
    const P = session(world, { display: true });
    try {
      current = P;
      await waitFor('prepared', () => P.prepared || P.crash || P.exit !== null, 300000);
      P.alive();
      console.log(`#   prepared from version 2 in ${((now() - t) / 1000).toFixed(1)} s`);
      assert(P.ready.source === 'saved' && P.ready.preparing === true && P.ready.prepared === false &&
             P.ready.webPackage === 2, 'ready ' + JSON.stringify(P.ready));
      assert(!P.prepared.error && P.prepared.saved === true && P.prepared.webPackage === webPackage,
             'prepared ' + JSON.stringify(P.prepared));
      assert(P.saved.length === 1 && P.saved[0].prepared === true && P.saved[0].webPackage === webPackage,
             'saved ' + JSON.stringify(P.saved));
      const meta = ofLast('meta');
      assert(meta.prepared === true && meta.webPackage === webPackage, 'meta ' + JSON.stringify(meta));
    } finally { await P.close(); current = S; }
    // the extension is back, and Athens and Roassal draw
    const R = session();
    try {
      current = R;
      await R.started();
      assert(R.ready.source === 'saved' && R.ready.webPackage === webPackage && R.ready.prepared === true,
             'ready ' + JSON.stringify(R.ready));
      R.send('OSWebDriver packageVersion\n');
      await R.expectOut(val(String(webPackage)));
      await R.prompt();
      R.send(EXTENSION('/pharo/extension-3.txt'));
      await R.expectOut(/(^|> )[0-9]+\n/m);
      await R.prompt();
      R.post({ type: 'fs', id: 2590, op: 'readFile', path: '/pharo/extension-3.txt' });
      const again = new TextDecoder().decode((await R.reply('fs-result', 2590)).data);
      assert(again === extension, 'the extension after the preparation: ' + JSON.stringify(again));
      R.send(SURFACE);
      await R.prompt();
      assert(val('#drawn').test(R.since()), 'Athens: ' + JSON.stringify(R.since() + R.errSince()).slice(0, 400));
      R.send(ROASSAL);
      await R.prompt(60000);
      assert(val('#(0 0 255)').test(R.since()),
             'the centre of the Roassal canvas: ' + JSON.stringify(R.since() + R.errSince()).slice(0, 400));
    } finally { await R.close(); current = S; }
  });

  // ---- version 3 of OSWindow-Web to 4: Iceberg's https:// remotes
  const iceberg = versions && webPackage >= 4;
  if (!iceberg) console.log('# skip 26: ' + (!versions ? 'no versions (see 20-23)' : 'manifest.webPackage is ' + webPackage));
  if (iceberg) await check('26 an image of version 3, whose Iceberg clones over SSH, is prepared to 4 on the world boot; then its remotes are https:// ones', async () => {
    memory.map.clear();
    // the site's image, made what a site of version 3 saved: the stock
    // remote type of Iceberg (scp-like URLs, SSH, which a browser cannot
    // reach), and version 3
    const C = session();
    try {
      current = C;
      await C.started();
      C.send('Iceberg remoteTypeSelector\n');
      await C.expectOut(val('#httpsUrl'));
      await C.prompt();
      C.send("Iceberg remoteTypeSelector: #scpUrl. OSWebDriver class compile: 'packageVersion ^ 3'; " +
             "compile: 'packageMarker ^ #OSWindowWebPackage3'. { OSWebDriver packageVersion. Iceberg remoteTypeSelector }\n");
      await C.expectOut(val('#(3 #scpUrl)'));
      await C.prompt();
      C.post({ type: 'save' });
      await waitFor('saved', () => C.saved.length, 60000);
      await C.prompt(60000);
      const m = C.saved[0];
      assert(!m.error && m.webPackage === 3 && m.prepared === false, 'saved ' + JSON.stringify(m));
      const meta = ofLast('meta');
      assert(meta.webPackage === 3 && meta.prepared === false, 'meta ' + JSON.stringify(meta));
    } finally { await C.close(); current = S; }
    // the world boot prepares it
    const t = now();
    const P = session(world, { display: true });
    try {
      current = P;
      await waitFor('prepared', () => P.prepared || P.crash || P.exit !== null, 300000);
      P.alive();
      console.log(`#   prepared from version 3 in ${((now() - t) / 1000).toFixed(1)} s`);
      assert(P.ready.source === 'saved' && P.ready.preparing === true && P.ready.prepared === false &&
             P.ready.webPackage === 3, 'ready ' + JSON.stringify(P.ready));
      assert(!P.prepared.error && P.prepared.saved === true && P.prepared.webPackage === webPackage,
             'prepared ' + JSON.stringify(P.prepared));
      assert(P.saved.length === 1 && P.saved[0].prepared === true && P.saved[0].webPackage === webPackage,
             'saved ' + JSON.stringify(P.saved));
      const meta = ofLast('meta');
      assert(meta.prepared === true && meta.webPackage === webPackage, 'meta ' + JSON.stringify(meta));
    } finally { await P.close(); current = S; }
    // the image has the package of the site, and Iceberg's https:// remotes
    const R = session();
    try {
      current = R;
      await R.started();
      assert(R.ready.source === 'saved' && R.ready.webPackage === webPackage && R.ready.prepared === true,
             'ready ' + JSON.stringify(R.ready));
      R.send('{ OSWebDriver packageVersion. Iceberg remoteTypeSelector }\n');
      await R.expectOut(val(`#(${webPackage} #httpsUrl)`));
      await R.prompt();
    } finally { await R.close(); current = S; }
  });

  // ---- version 5 of OSWindow-Web to 6: the free function of LGitConfig
  // (run whenever the staged package sets it up, so that a package that
  // does without its version being raised above 5 fails here)
  const stagedPackage = path.join(webDir, 'st', 'OSWindow-Web.st');
  const libgit = versions && fs.existsSync(stagedPackage) && /setUpLibGit/.test(fs.readFileSync(stagedPackage, 'latin1'));
  if (!libgit) console.log('# skip 27, 27b, 29, 30: ' + (!versions ? 'no versions (see 20-23)' : 'the staged OSWindow-Web.st has no setUpLibGit'));
  // what LGitConfig frees with: its free function, the C functions that the
  // method of it names in its callout, and the package of that method
  const FREES = "| m | m := LGitConfig class lookupSelector: LGitConfig freeFunctionSelector. { OSWebDriver packageVersion. " +
    "LGitConfig freeFunctionSelector. ' ' join: ((m ast allChildren select: [ :n | n isLiteralNode and: [ n value isArray ] ]) " +
    "flatCollect: [ :n | (n value select: [ :e | e isSymbol and: [ e beginsWith: 'git_' ] ]) collect: [ :e | e asString ] ]). " +
    "m package name asString }\n";
  // The Console's boot evaluates st/web-libgit.st too (web-repl.st), and the
  // preparation boots the image as the Console does: so that only the set up
  // of the preparation (web-bootstrap.st, OSWebDriver class>>#setUpLibGit)
  // can give LGitConfig its free function here, the sessions of 27 and 27b
  // get a web-repl.st whose boot looks for another file, which is not there
  const replFile = path.join(webDir, 'st', 'web-repl.st');
  const repl = libgit ? fs.readFileSync(replFile, 'latin1') : '';
  const bootLibgit = "/ 'st' / 'web-libgit.st'.";
  const noBoot = { override: { '/st/web-repl.st': repl.replace(bootLibgit, "/ 'st' / 'web-libgit.st-not-at-boot'.") } };
  // 27 and 27b: make the site's image what a site of version 5 saved, with
  // LGitConfig made so by `edit` (a line of the REPL whose value `made`
  // matches), boot it for the world, which prepares it, and check that
  // LGitConfig then frees with git_config_free, through an extension of
  // OSWindow-Web, which a second set up leaves as it is
  const version5 = async (edit, made) => {
    assert(repl.includes(bootLibgit), replFile + ' has no ' + bootLibgit + ', which the case takes out of its boot');
    memory.map.clear();
    const C = session({}, noBoot);
    try {
      current = C;
      await C.started();
      C.send(edit);
      await C.expectOut(made);
      await C.prompt();
      C.send("OSWebDriver class compile: 'packageVersion ^ 5'; compile: 'packageMarker ^ #OSWindowWebPackage5'. " +
             "OSWebDriver packageVersion\n");
      await C.expectOut(val('5'));
      await C.prompt();
      C.post({ type: 'save' });
      await waitFor('saved', () => C.saved.length, 60000);
      await C.prompt(60000);
      const m = C.saved[0];
      assert(!m.error && m.webPackage === 5 && m.prepared === false, 'saved ' + JSON.stringify(m));
    } finally { await C.close(); current = S; }
    // the world boot prepares it
    const t = now();
    const P = session(world, Object.assign({ display: true }, noBoot));
    try {
      current = P;
      await waitFor('prepared', () => P.prepared || P.crash || P.exit !== null, 300000);
      P.alive();
      console.log(`#   prepared from version 5 in ${((now() - t) / 1000).toFixed(1)} s`);
      assert(P.ready.source === 'saved' && P.ready.preparing === true && P.ready.webPackage === 5, 'ready ' + JSON.stringify(P.ready));
      assert(!P.prepared.error && P.prepared.saved === true && P.prepared.webPackage === webPackage,
             'prepared ' + JSON.stringify(P.prepared));
    } finally { await P.close(); current = S; }
    // the image has the package of the site, and LGitConfig frees with
    // git_config_free, an extension of OSWindow-Web, which a second set up
    // leaves as it is (that LibGit-Core stays unmodified for Monticello is
    // lane 66's to check, on stock images: here `edit` modified it, on
    // Pharo 12, whose LibGit-Core has the two methods)
    const R = session({}, noBoot);
    try {
      current = R;
      await R.started();
      assert(R.ready.source === 'saved' && R.ready.webPackage === webPackage && R.ready.prepared === true,
             'ready ' + JSON.stringify(R.ready));
      R.send(FREES);
      await R.expectOut(val(`#(${webPackage} #config_free: 'git_config_free' 'OSWindow-Web')`));
      await R.prompt();
      R.send("| m | m := LGitConfig class >> #config_free:. OSWebDriver setUpImage. { (LGitConfig class >> #config_free:) == m. " +
             "m protocolName asString. m isExtension }\n");
      await R.expectOut(val("#(true '*OSWindow-Web' true)"));
      await R.prompt();
    } finally { await R.close(); current = S; }
  };
  if (libgit) await check('27 an image of version 5, whose LGitConfig frees with git_object_free, is prepared to 6 on the world boot; then it frees with git_config_free', async () => {
    // LGitConfig without the free function of its own that the set up gives
    // it (or that Pharo 12 has), so that it inherits #object_free:
    await version5("LGitConfig class removeSelector: #config_free:; removeSelector: #freeFunctionSelector. " +
                   "LGitConfig freeFunctionSelector\n", val('#object_free:'));
  });
  // As the boot of the Console or of the notebook leaves a stock Pharo 13 or
  // later, which has no OSWindow-Web: web-libgit.st compiled the two methods
  // in protocols of LibGit-Core.  The page prepares a stock image after such
  // a boot, so it has them there before web-bootstrap.st files the package
  // in: the set up must make them extensions of OSWindow-Web (here
  // web-libgit.st compiles them so by taking the package for absent)
  if (libgit) await check('27b an image of version 5 whose config_free: of web-libgit.st is in LibGit-Core is prepared to 6; then it is an extension of OSWindow-Web', async () => {
    await version5("LGitConfig class removeSelector: #config_free:; removeSelector: #freeFunctionSelector. " +
                   "Smalltalk compiler evaluate: ((FileLocator imageDirectory / 'st' / 'web-libgit.st') contents " +
                   "copyReplaceAll: 'hasPackage: ''OSWindow-Web''' with: 'hasPackage: ''OSWindow-Web-absent'''). " +
                   "{ LGitConfig freeFunctionSelector. (LGitConfig class >> #config_free:) package name asString. " +
                   "(LGitConfig class >> #config_free:) isExtension }\n",
                   val("#(#config_free: 'LibGit-Core' false)"));
  });

  // ---- version 6 of OSWindow-Web to 7: Iceberg's credentials, which
  // OSWebCredentialsProvider asks for outside libgit2's callback
  const credentials = versions && webPackage >= 7;
  if (credentials) await check('28 an image of version 6, whose Iceberg asks for credentials inside the callback, is prepared to 7 on the world boot; then OSWebCredentialsProvider gives them', async () => {
    memory.map.clear();
    // the site's image, made what a site of version 6 saved: Iceberg's own
    // provider (the default, which opens its dialog inside the callback),
    // and version 6
    const C = session();
    try {
      current = C;
      await C.started();
      C.send('IceCredentialsProvider providerType name\n');
      await C.expectOut(val('#OSWebCredentialsProvider'));
      await C.prompt();
      C.send("IceCredentialsProvider providerType: IceTipInteractiveCredentialsProvider. OSWebDriver class compile: 'packageVersion ^ 6'; " +
             "compile: 'packageMarker ^ #OSWindowWebPackage6'. { OSWebDriver packageVersion. IceCredentialsProvider providerType name }\n");
      await C.expectOut(val('#(6 #IceTipInteractiveCredentialsProvider)'));
      await C.prompt();
      C.post({ type: 'save' });
      await waitFor('saved', () => C.saved.length, 60000);
      await C.prompt(60000);
      const m = C.saved[0];
      assert(!m.error && m.webPackage === 6 && m.prepared === false, 'saved ' + JSON.stringify(m));
    } finally { await C.close(); current = S; }
    // the world boot prepares it
    const P = session(world, { display: true });
    try {
      current = P;
      await waitFor('prepared', () => P.prepared || P.crash || P.exit !== null, 300000);
      P.alive();
      assert(P.ready.preparing === true && P.ready.webPackage === 6, 'ready ' + JSON.stringify(P.ready));
      assert(!P.prepared.error && P.prepared.saved === true && P.prepared.webPackage === webPackage,
             'prepared ' + JSON.stringify(P.prepared));
    } finally { await P.close(); current = S; }
    // the image has the package of the site, and its provider of credentials
    const R = session();
    try {
      current = R;
      await R.started();
      assert(R.ready.source === 'saved' && R.ready.webPackage === webPackage && R.ready.prepared === true,
             'ready ' + JSON.stringify(R.ready));
      R.send('{ OSWebDriver packageVersion. IceCredentialsProvider providerType name }\n');
      await R.expectOut(val(`#(${webPackage} #OSWebCredentialsProvider)`));
      await R.prompt();
    } finally { await R.close(); current = S; }
  });

  // ---- version 7 of OSWindow-Web to 8: the git_buf of
  // git_config_find_global, which LibGit-Core gives a String
  // (LGitConfig>>#config_find_global_path:, #globalConfigurationPath); as in
  // 27, only the set up of the preparation may compile them, so the
  // sessions look for no web-libgit.st at their boot.  Run whenever the
  // staged package sets LibGit up (as 27): a package left at version 7 fails
  // here, since the page would never prepare again an image saved at 7, which
  // would keep the String
  // the methods of the global configuration: their package, and whether the
  // callout gives git_config_find_global an LGitBuf
  const FIND = "{ (LGitConfig >> #config_find_global_path:) package name asString. " +
    "(LGitConfig >> #globalConfigurationPath) package name asString. " +
    "(LGitConfig >> #config_find_global_path:) sourceCode includesSubstring: 'LGitBuf' }";
  if (libgit) await check('29 an image of version 7, whose LGitConfig gives git_config_find_global a String, is prepared to 8 on the world boot; then it gives an LGitBuf, an extension of OSWindow-Web', async () => {
    assert(webPackage >= 8, 'manifest.webPackage is ' + webPackage + ': OSWindow-Web was not raised to 8, so the page would not prepare ' +
           'an image saved at version 7 again, and its LGitConfig would keep giving git_config_find_global a String');
    memory.map.clear();
    // the site's image, made what a site of version 7 saved: the two methods
    // of the stock LibGit-Core, in its protocols, and version 7
    const C = session({}, noBoot);
    try {
      current = C;
      await C.started();
      C.send("LGitConfig compile: 'config_find_global_path: out ^ self ffiCallSafely: #(int git_config_find_global(String* out))' " +
             "classified: 'libgit - calls'; compile: 'globalConfigurationPath | outHandle | outHandle := ByteString new: 256. " +
             "self config_find_global_path: outHandle. ^ outHandle' classified: 'accessing'. " +
             "OSWebDriver class compile: 'packageVersion ^ 7'; compile: 'packageMarker ^ #OSWindowWebPackage7'. " +
             "{ OSWebDriver packageVersion } , " + FIND + "\n");
      await C.expectOut(val("#(7 'LibGit-Core' 'LibGit-Core' false)"));
      await C.prompt();
      C.post({ type: 'save' });
      await waitFor('saved', () => C.saved.length, 60000);
      await C.prompt(60000);
      const m = C.saved[0];
      assert(!m.error && m.webPackage === 7 && m.prepared === false, 'saved ' + JSON.stringify(m));
    } finally { await C.close(); current = S; }
    // the world boot prepares it
    const P = session(world, Object.assign({ display: true }, noBoot));
    try {
      current = P;
      await waitFor('prepared', () => P.prepared || P.crash || P.exit !== null, 300000);
      P.alive();
      assert(P.ready.preparing === true && P.ready.webPackage === 7, 'ready ' + JSON.stringify(P.ready));
      assert(!P.prepared.error && P.prepared.saved === true && P.prepared.webPackage === webPackage,
             'prepared ' + JSON.stringify(P.prepared));
    } finally { await P.close(); current = S; }
    // the image has the package of the site, and the two methods of
    // web-libgit.st, extensions of OSWindow-Web, which a second set up
    // leaves as they are
    const R = session({}, noBoot);
    try {
      current = R;
      await R.started();
      assert(R.ready.source === 'saved' && R.ready.webPackage === webPackage && R.ready.prepared === true,
             'ready ' + JSON.stringify(R.ready));
      R.send("{ OSWebDriver packageVersion } , " + FIND + "\n");
      await R.expectOut(val(`#(${webPackage} 'OSWindow-Web' 'OSWindow-Web' true)`));
      await R.prompt();
      R.send("| m | m := LGitConfig >> #config_find_global_path:. OSWebDriver setUpImage. { (LGitConfig >> #config_find_global_path:) == m. " +
             "m protocolName asString. m isExtension }\n");
      await R.expectOut(val("#(true '*OSWindow-Web' true)"));
      await R.prompt();
    } finally { await R.close(); current = S; }
  });

  // ---- version 7 of OSWindow-Web to 8: IceMergeResolutionRequest's
  // #webWorldDefaultAction, which the web-libgit.st of before 8 made a copy
  // of its own default action, which sends #webWorldDefaultAction, at its
  // second evaluation; the preparation boots the image as the page does,
  // web-libgit.st at the boot as the Console, then the set up, which must
  // make it Iceberg's own again (from the versions of the method that the
  // .changes keeps) and compile nothing more
  // (whether #webWorldDefaultAction, then #defaultAction, sends
  // #webWorldDefaultAction, and names web-libgit.st: the default action of
  // web-libgit.st does both, Iceberg's own neither)
  const MERGE = "#( #webWorldDefaultAction #defaultAction ) collect: [ :s | | m | m := IceMergeResolutionRequest >> s. " +
    "{ m ast allChildren anySatisfy: [ :n | n isMessage and: [ n selector = #webWorldDefaultAction ] ]. " +
    "m sourceCode includesSubstring: 'web-libgit.st' } ]";
  if (libgit) await check('30 an image of version 7, whose webWorldDefaultAction sends itself, is prepared to 8 on the world boot, as the page boots it; then it is Iceberg\'s own again', async () => {
    assert(webPackage >= 8, 'manifest.webPackage is ' + webPackage + ': OSWindow-Web was not raised to 8');
    memory.map.clear();
    // the site's image, made what the page saved when it prepared a stock
    // image with the web-libgit.st of before 8 (its second evaluation), and
    // version 7
    const C = session({}, noBoot);
    try {
      current = C;
      await C.started();
      C.send(MERGE + "\n");
      await C.expectOut(val('#(#(false false) #(true true))'));
      await C.prompt();
      C.send("| d | d := IceMergeResolutionRequest >> #defaultAction. SystemAnnouncer uniqueInstance suspendAllWhile: [ " +
             "IceMergeResolutionRequest compile: 'webWorldDefaultAction' , (d sourceCode allButFirst: 'defaultAction' size) " +
             "classified: d protocolName withStamp: '' notifying: nil logSource: true ]. " +
             "OSWebDriver class compile: 'packageVersion ^ 7'; compile: 'packageMarker ^ #OSWindowWebPackage7'. " +
             "{ OSWebDriver packageVersion } , (" + MERGE + ")\n");
      await C.expectOut(val('#(7 #(true true) #(true true))'));
      await C.prompt();
      C.post({ type: 'save' });
      await waitFor('saved', () => C.saved.length, 60000);
      await C.prompt(60000);
      const m = C.saved[0];
      assert(!m.error && m.webPackage === 7 && m.prepared === false, 'saved ' + JSON.stringify(m));
    } finally { await C.close(); current = S; }
    // the world boot prepares it, booting it as the Console first
    const P = session(world, { display: true });
    try {
      current = P;
      await waitFor('prepared', () => P.prepared || P.crash || P.exit !== null, 300000);
      P.alive();
      assert(P.ready.preparing === true && P.ready.webPackage === 7, 'ready ' + JSON.stringify(P.ready));
      assert(!P.prepared.error && P.prepared.saved === true && P.prepared.webPackage === webPackage,
             'prepared ' + JSON.stringify(P.prepared));
    } finally { await P.close(); current = S; }
    // Iceberg's own again, which does not send itself, and which a boot as
    // the Console, then a set up, leave as they are
    const R = session();
    try {
      current = R;
      await R.started();
      assert(R.ready.source === 'saved' && R.ready.webPackage === webPackage && R.ready.prepared === true,
             'ready ' + JSON.stringify(R.ready));
      R.send("{ OSWebDriver packageVersion } , (" + MERGE + ")\n");
      await R.expectOut(val(`#(${webPackage} #(false false) #(true true))`));
      await R.prompt();
      R.send("| m | m := IceMergeResolutionRequest >> #webWorldDefaultAction. OSWebDriver setUpImage. " +
             "{ (IceMergeResolutionRequest >> #webWorldDefaultAction) == m. m protocolName = (IceMergeResolutionRequest >> #defaultAction) protocolName }\n");
      await R.expectOut(val('#(true true)'));
      await R.prompt();
    } finally { await R.close(); current = S; }
  });

  // ---- the network of the image (init.network, "network", ready.network)

  // The primitives of the WebFetchPlugin, without its package: WFP, whose
  // fetch: answers the state, the kind of the error or the status, and the
  // body of a request
  const wfp = "((Object << #WFP slots: { }) package: 'WebFetchLane') install. " +
    "{ 'availability' -> 'primitiveFetchAvailability'. 'start: s head: h body: b window: w timeout: t flags: f' -> 'primitiveFetchStart'. " +
    "'state: i' -> 'primitiveFetchState'. 'head: i' -> 'primitiveFetchHead'. 'read: i into: b at: s count: n' -> 'primitiveFetchRead'. " +
    "'close: i' -> 'primitiveFetchClose' } do: [ :a | (Smalltalk at: #WFP) class compile: a key , ' <primitive: #' , a value , " +
    "' module: #WebFetchPlugin error: ec> ^ { ec }' ]. " +
    "(Smalltalk at: #WFP) class compile: 'fetch: url on: sem ^ self start: (Smalltalk registerExternalObject: sem) " +
    "head: (''GET'' , String lf , url) utf8Encoded body: nil window: 1000 timeout: 0 flags: 0'. " +
    "(Smalltalk at: #WFP) class compile: 'end: id on: sem | b r | [ ((self state: id) bitAnd: 7) >= 3 ] whileFalse: [ sem wait ]. " +
    "b := ByteArray new: (self state: id) >> 3. self read: id into: b at: 1 count: b size. " +
    "r := { (self state: id) bitAnd: 7. (self head: id) utf8Decoded lines first. b asString }. self close: id. ^ r'. " +
    "(Smalltalk at: #WFP) class compile: 'fetch: url | sem | sem := Semaphore new. ^ self end: (self fetch: url on: sem) on: sem'. 0\n";
  await check('31 the network: on and off from init, off and on at once, an open request fails, a message before ready', async () => {
    const { startFetchHttp } = await import('./lib/fetch-http.mjs');
    const server = await startFetchHttp();
    memory.map.clear();
    const answer = async (X, text, want) => {
      X.send(text + '\n');
      await X.prompt();
      assert(X.since() === want + '\nst> ', text + ': ' + JSON.stringify(X.since()) + ', want ' + want);
    };
    const hello = `WFP fetch: '${server.url}/hello'`;
    let X = session();
    try {
      await X.started();
      assert(X.ready.network === true, 'ready ' + JSON.stringify(X.ready));
      X.send(wfp);
      await X.prompt();
      await answer(X, 'WFP availability', '1');
      await answer(X, hello, "#(3 '200' 'hello')");
      await answer(X, `Smalltalk at: #HangSem put: Semaphore new. Smalltalk at: #Hang put: (WFP fetch: '${server.url}/hang' on: (Smalltalk at: #HangSem)). 0`, '0');
      await waitFor('the request', () => server.requests.some(r => r.path === '/hang'));
      X.post({ type: 'network', network: false });
      await waitFor('its end', () => server.requests.find(r => r.path === '/hang').closed);
      await answer(X, 'WFP end: (Smalltalk at: #Hang) on: (Smalltalk at: #HangSem)', "#(4 'off' '')");
      await answer(X, 'WFP availability', '2');
      const n = server.requests.length;
      await answer(X, `WFP fetch: '${server.url}/hello' on: Semaphore new`, "#(#'unsupported operation')");
      X.post({ type: 'network', network: true });
      await answer(X, hello, "#(3 '200' 'hello')");
      assert(server.requests.length === n + 1, 'one request');
      // an exit with a request open
      await answer(X, `(WFP fetch: '${server.url}/hang?2' on: Semaphore new) isInteger`, 'true');
      await waitFor('the request', () => server.requests.some(r => r.url === '/hang?2'));
      X.send('Smalltalk exit: 3\n');
      await waitFor('exit', () => X.exit !== null);
      assert(X.exit === 3, 'exit ' + X.exit);
      await waitFor('its end', () => server.requests.find(r => r.url === '/hang?2').closed);
    } finally { await X.close(); }
    for (const [init, early] of [[false, null], [true, false], [false, true], ['no', null]]) {
      X = session({ network: init });
      try {
        if (early !== null) X.post({ type: 'network', network: early });
        await X.started();
        const on = early !== null ? early : init !== false;
        assert(X.ready.network === on, `init ${init}, then ${early}: ready ` + X.ready.network);
        X.send(wfp);
        await X.prompt();
        await answer(X, 'WFP availability', on ? '1' : '2');
      } finally { await X.close(); }
    }
    await server.close();
    current = S;
  });

  // The primitives of the WebSocketPlugin: WSP, whose open: answers the id
  // of a socket on the semaphore WSS, and until:on: waits for a state
  const wsp = "((Object << #WSP slots: { }) package: 'WebSocketLane') install. " +
    "{ 'availability' -> 'primitiveWebSocketAvailability'. " +
    "'open: s read: r write: w record: b maxMessage: m maxQueued: q timeout: t' -> 'primitiveWebSocketOpen'. " +
    "'state: i' -> 'primitiveWebSocketState'. 'info: i' -> 'primitiveWebSocketInfo'. 'receive: i' -> 'primitiveWebSocketReceive'. " +
    "'send: i bytes: b isText: t' -> 'primitiveWebSocketSend'. 'release: i' -> 'primitiveWebSocketRelease' } " +
    "do: [ :a | (Smalltalk at: #WSP) class compile: a key , ' <primitive: #' , a value , ' module: #WebSocketPlugin error: ec> ^ { ec }' ]. " +
    "Smalltalk at: #WSS put: Semaphore new. " +
    "(Smalltalk at: #WSP) class compile: 'open: url ^ self open: (Smalltalk registerExternalObject: (Smalltalk at: #WSS)) " +
    "read: (Smalltalk registerExternalObject: Semaphore new) write: (Smalltalk registerExternalObject: Semaphore new) " +
    "record: url utf8Encoded maxMessage: 1000 maxQueued: 10000 timeout: 10000'. " +
    "(Smalltalk at: #WSP) class compile: 'until: aBlock on: id | t | t := Time millisecondClockValue. " +
    "[ (aBlock value: ((self state: id) bitAnd: 7)) or: [ Time millisecondClockValue - t > 10000 ] ] " +
    "whileFalse: [ (Smalltalk at: #WSS) waitTimeoutMilliseconds: 100 ]. ^ (self state: id) bitAnd: 7'. 0\n";
  await check('31b the network: a WebSocket of the image fails with off and is closed with 1000 before the guard closes it', async () => {
    const { startFetchHttp } = await import('./lib/fetch-http.mjs');
    const server = await startFetchHttp();
    const answer = async (X, text, want) => {
      X.send(text + '\n');
      await X.prompt();
      assert(X.since() === want + '\nst> ', text + ': ' + JSON.stringify(X.since()) + ', want ' + want);
    };
    const url = server.url.replace(/^http:/, 'ws:');
    const X = session();
    try {
      await X.started();
      X.send(wsp);
      await X.prompt();
      await answer(X, 'WSP availability', '1');
      await answer(X, `Smalltalk at: #WS put: (WSP open: '${url}/ws/echo?31b'). WSP until: [ :s | s >= 2 ] on: (Smalltalk at: #WS)`, '2');
      await answer(X, "WSP send: (Smalltalk at: #WS) bytes: 'kept' utf8Encoded isText: true. " +
        "[ ((WSP state: (Smalltalk at: #WS)) >> 3) = 0 ] whileTrue: [ (Delay forMilliseconds: 10) wait ]. #queued", '#queued');
      X.post({ type: 'network', network: false });
      const entry = await waitFor('its end', () => server.ws.find(e => e.url === '/ws/echo?31b' && e.ended));
      assert(entry.code === 1000 && entry.reason === 'network access is off', 'the server got ' + entry.code + ' ' + JSON.stringify(entry.reason));
      await answer(X, 'WSP until: [ :s | s >= 4 ] on: (Smalltalk at: #WS)', '5');
      await answer(X, '((WSP info: (Smalltalk at: #WS)) utf8Decoded lines first: 2) , { (WSP receive: (Smalltalk at: #WS)) second utf8Decoded }',
        "#('off' 'network access is off' 'kept')");
      await answer(X, 'WSP availability', '2');
      const n = server.ws.length;
      await answer(X, `WSP open: '${url}/ws/echo?31b-off'`, "#(#'unsupported operation')");
      X.post({ type: 'network', network: true });
      await answer(X, `WSP release: (Smalltalk at: #WS). Smalltalk at: #WS put: (WSP open: '${url}/ws/echo?31b-on'). ` +
        'WSP until: [ :s | s >= 2 ] on: (Smalltalk at: #WS)', '2');
      assert(server.ws.length === n + 1 && server.ws[n].url === '/ws/echo?31b-on', 'one more connection: ' + JSON.stringify(server.ws.slice(n)));
      await answer(X, 'WSP release: (Smalltalk at: #WS)', 'true');
    } finally { await X.close(); }
    await server.close();
    current = S;
  });

  // ---- the catalog and the slots (catalog.js, vm-storage.js)
  //
  // Sites of their own, in TEST_DIR: WEB_DIR's files (linked), with a
  // manifest.json of a catalog of two entries, the default one and px, whose
  // files are the default's, served under image/px/ (catalogSite); and one
  // whose default entry has a .sources of another name, px the real one,
  // and extraSources one more name (sourcesSite)
  const scratch = path.dirname(displayStub);
  const realSources = sourcesName;
  const siteOf = (name, edit) => {
    const dir = path.join(scratch, name);
    fs.mkdirSync(path.join(dir, 'image'), { recursive: true });
    for (const e of fs.readdirSync(webDir)) {
      if (e !== 'manifest.json' && e !== 'image') fs.symlinkSync(path.join(webDir, e), path.join(dir, e));
    }
    for (const sub of ['', 'px', 'sources']) {
      fs.mkdirSync(path.join(dir, 'image', sub), { recursive: true });
      for (const f of manifest.files) {
        const base = path.basename(f.url);
        if (!fs.existsSync(path.join(dir, 'image', sub, base)))
          fs.symlinkSync(path.join(webDir, f.url), path.join(dir, 'image', sub, base));
      }
    }
    const m = JSON.parse(JSON.stringify(manifest));
    const files = m.files.map(f => Object.assign({}, f));
    const px = files.map(f => Object.assign({}, f, { url: f.url.replace(/^image\//, 'image/px/') }));
    m.imageId = defaultEntry.id === 'default' ? 'p0' : defaultEntry.id;
    m.images = [Object.assign({}, defaultEntry, { id: m.imageId, default: true, files }),
                Object.assign({}, defaultEntry, { id: 'px', label: 'Pharo X', pharoBuild: 1, files: px, default: undefined })];
    m.gitProxyDefault = 'http://127.0.0.1:9/';
    edit(m);
    fs.writeFileSync(path.join(dir, 'manifest.json'), JSON.stringify(m, null, 2));
    return { dir, manifest: m };
  };
  const catalogSite = siteOf('catalog', () => {});
  const otherName = 'Pharo15.0-64bit-0000000.sources', legacyName = 'Pharo15.0-64bit-4e572fe.sources';
  const sourcesSite = siteOf('sources', m => {
    const def = m.images[0], src = def.files.find(f => f.path === realSources);
    src.path = otherName;
    m.files = def.files;
    const legacy = Object.assign({}, src, { path: legacyName, url: src.url.replace(/^image\//, 'image/sources/') });
    m.extraSources = [legacy];
  });
  // treeQuota: the writes of a tree fail, as a browser without room for it
  let treeQuota = false;
  const quota = Object.assign(new Error('the quota is exceeded'), { name: 'QuotaExceededError' });
  const shimOf = async site => WorkerShim.start(site.dir, { memory, guard: (op, args) => {
    if (treeQuota && op === 'write' && args[0].some(([k, v]) => /(^|\/)Pharo\.tree$/.test(k) && v !== undefined))
      throw quota;
  } });
  const C = await shimOf(catalogSite), CS = await shimOf(sourcesSite);
  const on = sh => ({ on: sh });
  const has = (s, url) => s.log.includes('/' + url);
  const px = catalogSite.manifest.images[1];
  const slotIds = () => [...memory.map.keys()].map(k => /^slot\/([^/]+)\/meta$/.exec(k)).filter(Boolean).map(x => x[1]);
  let A = null, B = null;

  await check('C1 init.fresh px: only the files of px are fetched; ready {imageId, slot: null, gitProxy}', async () => {
    memory.map.clear();
    A = session({ fresh: 'px' }, on(C));
    current = A;
    await A.started();
    for (const f of px.files) assert(has(A, f.url), f.url + ' fetched: ' + A.log.join(' '));
    for (const f of manifest.files) assert(!has(A, f.url), f.url + ' not fetched');
    const r = A.ready;
    assert(r.source === 'download' && r.slot === null && r.imageId === 'px' && r.pharo === px.pharo &&
           r.persisted === false && !r.freshMissing && !r.slotMissing && !r.sourcesMissing &&
           r.gitProxy === 'http://127.0.0.1:9/' && r.gitProxyDefault === 'http://127.0.0.1:9/', 'ready ' + JSON.stringify(r));
  });

  let ofA = null;                       // the slot of A
  await check('C2 the first save of a fresh image makes a slot (origin fresh:px, its name), never main; a second fresh one another', async () => {
    assert(A && A.ready, 'no session of C1');
    current = A;
    A.post({ type: 'save' });
    await waitFor('saved', () => A.saved.length, 60000);
    await A.prompt(60000);
    const m = A.saved[0];
    ofA = m.slot.slot;
    assert(!m.error && m.created === true && ofA !== 'main' && PharoStorage.SLOT_ID.test(ofA) && m.slot.name === 'Pharo X' &&
           m.treeFiles >= 0, 'saved ' + JSON.stringify(m));
    const meta = memory.map.get(keyOf(ofA, 'meta'));
    assert(meta.slot === ofA && meta.origin === 'fresh:px' && meta.imageId === 'px' && meta.sourcesName === realSources &&
           meta.pharo === px.pharo && memory.map.get(keyOf(ofA, 'Pharo.name')) === 'Pharo X', 'meta ' + JSON.stringify(meta));
    assert(!memory.map.has('meta') && memory.map.get('last').slot === ofA, 'last');
    B = session({ fresh: 'px', name: 'Pharo X' }, on(C));
    current = B;
    await B.started();
    B.post({ type: 'save' });
    await waitFor('saved', () => B.saved.length, 60000);
    await B.prompt(60000);
    const b = B.saved[0], sid = b.slot.slot;
    assert(!b.error && b.created && sid !== 'main' && sid !== ofA && PharoStorage.SLOT_ID.test(sid) &&
           b.slot.name === 'Pharo X (2)', 'saved ' + JSON.stringify(b));
    assert(memory.map.get(keyOf(sid, 'meta')).origin === 'fresh:px' && memory.map.get('last').slot === sid &&
           memory.map.get(keyOf(sid, 'Pharo.name')) === 'Pharo X (2)', 'slot ' + sid);
    // a save again goes into the same slot
    B.post({ type: 'save' });
    await waitFor('saved again', () => B.saved.length > 1, 60000);
    await B.prompt(60000);
    assert(B.saved[1].slot.slot === sid && B.saved[1].created === false && slotIds().length === 2,
           'saved ' + JSON.stringify(B.saved[1]));
  });

  await check('C3 two workers on two slots: their saves and .changes never supersede each other', async () => {
    assert(A && B && B.saved.length > 1, 'no sessions of C2');
    const sid = B.saved[0].slot.slot;
    const changesOf = slot => memory.map.get(keyOf(slot, 'Pharo.changes'));
    current = A;
    A.send("Object compile: 'slotProbeA ^ 1' classified: 'harness'. #a\n");
    await A.expectOut(val('#a'));
    await A.prompt();
    A.post({ type: 'save' });
    await waitFor('A saved', () => A.saved.length > 1, 60000);
    await A.prompt(60000);
    const before = changesOf(sid);
    current = B;
    B.send("Object compile: 'slotProbeB ^ 2' classified: 'harness'. #b\n");
    await B.expectOut(val('#b'));
    await B.prompt();
    B.post({ type: 'flush' });
    await waitFor('the .changes of B stored', () => changesOf(sid) !== before, 3000);
    current = A;
    const aBefore = changesOf(ofA);
    A.send("Object compile: 'slotProbeA2 ^ 3' classified: 'harness'. #a2\n");
    await A.expectOut(val('#a2'));
    await A.prompt();
    A.post({ type: 'flush' });
    await waitFor('the .changes of A stored', () => changesOf(ofA) !== aBefore, 3000);
    await sleep(600);
    assert(!A.superseded && !B.superseded, 'superseded: A ' + A.superseded + ', B ' + B.superseded);
    // a third worker on init.slot, A's
    const T = session({ slot: ofA }, on(C));
    try {
      current = T;
      await T.started();
      assert(T.ready.source === 'saved' && T.ready.slot.slot === ofA && T.ready.slot.name === 'Pharo X' &&
             T.ready.slot.origin === 'fresh:px' && T.ready.imageId === 'px', 'ready ' + JSON.stringify(T.ready));
      // (the image A saved, with the .changes A stored since)
      T.send('{ Object canUnderstand: #slotProbeA. Object canUnderstand: #slotProbeB }\n');
      await T.expectOut(val('#(true false)'));
    } finally { await T.close(); }
  });

  await check('C4 resetStorage {slot} deletes that slot only; {} the slot of the VM; {all: true} every one', async () => {
    assert(A && B, 'no sessions of C2');
    const sid = B.saved[0].slot.slot;
    current = A;
    A.post({ type: 'resetStorage', id: 401, slot: sid });
    const r1 = await A.reply('reset', 401);
    assert(r1.type === 'reset' && !r1.error && r1.slot === sid, 'reset ' + JSON.stringify(r1));
    assert(slotIds().join() === ofA && ![...memory.map.keys()].some(k => k.startsWith('slot/' + sid + '/')),
           'only B\'s: ' + [...memory.map.keys()]);
    // B's VM saves again: its slot comes back
    current = B;
    B.post({ type: 'save' });
    await waitFor('B saved', () => B.saved.length > 2, 60000);
    await B.prompt(60000);
    assert(B.saved[2].slot.slot === sid && memory.map.get(keyOf(sid, 'meta')), 'recreated: ' + JSON.stringify(B.saved[2]));
    current = A;
    A.post({ type: 'resetStorage', id: 402 });
    const r2 = await A.reply('reset', 402);
    assert(!r2.error && r2.slot === ofA && !memory.map.has(keyOf(ofA, 'meta')) && memory.map.get(keyOf(sid, 'meta')),
           'reset ' + JSON.stringify(r2) + ': ' + [...memory.map.keys()]);
    // A is bound to none now: its next save is a new slot
    A.post({ type: 'save' });
    await waitFor('A saved', () => A.saved.length > 2, 60000);
    await A.prompt(60000);
    assert(A.saved[2].created && ![ofA, sid, 'main'].includes(A.saved[2].slot.slot), 'saved ' + JSON.stringify(A.saved[2]));
    B.post({ type: 'resetStorage', id: 403, all: true });
    const r3 = await B.reply('reset', 403);
    assert(!r3.error && r3.slot === null && memory.map.size === 0, 'reset ' + JSON.stringify(r3) + ': ' + [...memory.map.keys()]);
  });
  if (A) await A.close();
  if (B) await B.close();

  await check('C5 saveAs: a new slot of that name (origin save-as:<slot>), which the next saves go into', async () => {
    memory.map.clear();
    const F = session({}, on(C));
    try {
      current = F;
      await F.started();
      F.post({ type: 'save' });
      await waitFor('saved', () => F.saved.length, 60000);
      await F.prompt(60000);
      const first = F.saved[0].slot.slot, firstMeta = memory.map.get(keyOf(first, 'meta'));
      F.post({ type: 'saveAs', name: 'My copy' });
      await waitFor('saved as', () => F.saved.length > 1, 60000);
      await F.prompt(60000);
      const m = F.saved[1], sid = m.slot.slot;
      assert(!m.error && m.created && sid !== first && sid !== 'main' && m.slot.name === 'My copy', 'saved ' + JSON.stringify(m));
      const meta = memory.map.get(keyOf(sid, 'meta'));
      assert(meta.origin === 'save-as:' + first && memory.map.get(keyOf(first, 'meta')).id === firstMeta.id,
             'meta ' + JSON.stringify(meta));
      F.post({ type: 'save' });
      await waitFor('saved again', () => F.saved.length > 2, 60000);
      await F.prompt(60000);
      assert(F.saved[2].slot.slot === sid && !F.saved[2].created && memory.map.get(keyOf(first, 'meta')).id === firstMeta.id,
             'into the copy: ' + JSON.stringify(F.saved[2]));
      // a name taken: (2)
      F.post({ type: 'saveAs', name: 'My copy' });
      await waitFor('saved as again', () => F.saved.length > 3, 60000);
      await F.prompt(60000);
      assert(F.saved[3].slot.name === 'My copy (2)' && slotIds().length === 3, 'saved ' + JSON.stringify(F.saved[3]));
    } finally { await F.close(); }
  });

  await check('C6 a slot of before the slots (a meta without slot or version) boots as main, and gets its version', async () => {
    memory.map.clear();
    const image = manifestFile(imageName), changes = manifestFile(changesName);
    await memory.write([['Pharo.image', new Blob([image])], ['Pharo.changes', new Blob([changes])],
                        ['meta', { id: 'legacy', image: 'Pharo.image', changes: 'Pharo.changes', imageSize: image.length,
                                   changesSize: changes.length, savedAt: 1, syncedAt: 1, build: 'earlier',
                                   prepared: !!manifest.world, webPackage: manifest.world ? webPackage : 0 }]]);
    const L = session({}, on(C));
    try {
      current = L;
      await L.started();
      const r = L.ready;
      assert(r.source === 'saved' && r.slot && r.slot.slot === 'main' && r.slot.name === 'Saved image' &&
             r.pharo === PharoCatalog.pharoOf(realSources) && r.sources === realSources, 'ready ' + JSON.stringify(r));
      assert(!has(L, catalogSite.manifest.files.find(f => f.path === imageName).url), 'the image not fetched');
      await waitFor('annotated', () => memory.map.get('meta').sourcesName === realSources, 5000);
      const meta = memory.map.get('meta');
      assert(meta.id === 'legacy' && meta.pharo === r.pharo && !('slot' in meta) && memory.map.get('last').slot === 'main',
             'meta ' + JSON.stringify(meta));
      // its .changes still follows, under the guard of main
      L.send("Object compile: 'legacyProbe ^ 1' classified: 'harness'. #l\n");
      await L.expectOut(val('#l'));
      await L.prompt();
      L.post({ type: 'flush' });
      await waitFor('synced', () => memory.map.get('meta').changesSize > changes.length, 3000);
      assert(memory.map.get('meta').sourcesName === realSources, 'the annotation stays');
    } finally { await L.close(); }
  });

  await check('C7 the tree: files, an empty directory and a link of /pharo survive a save and a boot; st/, the placeholders and WORLD_FILE do not', async () => {
    memory.map.clear();
    const T = session({}, on(C));
    let treeFiles = 0;
    try {
      current = T;
      await T.started();
      await T.fs('writeFile', '/pharo/pharo-local/x/y', { data: new TextEncoder().encode('kept'), mode: 0o100600,
                                                          mtime: 1700000000000 });
      await T.fs('mkdir', '/pharo/pharo-local/iceberg/r/.git/refs');
      await T.fs('symlink', '/pharo/pharo-local/link', { target: 'x/y' });
      await T.fs('writeFile', '/pharo/dir é/文件.txt', { data: 'ünïcødé' });
      T.post({ type: 'save' });
      await waitFor('saved', () => T.saved.length, 60000);
      await T.prompt(60000);
      const m = T.saved[0];
      assert(!m.error && !m.treeError && m.treeFiles >= 7 && m.treeSize > 0, 'saved ' + JSON.stringify(m));
      treeFiles = m.treeFiles;
      const tree = ofLast('Pharo.tree'), paths = tree.entries.map(e => e[0]);
      for (const p of ['pharo-local', 'pharo-local/x/y', 'pharo-local/iceberg/r/.git/refs', 'pharo-local/link', 'dir é/文件.txt'])
        assert(paths.includes(p), p + ' kept: ' + paths.join(' '));
      for (const p of paths) {
        assert(!/^st(\/|$)/.test(p) && !(manifest.libraries || []).includes(p) && p !== '.pharo-web-world' &&
               !/^[^/]*\.(image|changes|sources)$/.test(p), p + ' is not kept');
      }
      assert(ofLast('meta').treeFiles === paths.length, 'treeFiles');
    } finally { await T.close(); }
    const R = session({}, on(C));
    try {
      current = R;
      await R.started();
      const y = await R.fs('stat', '/pharo/pharo-local/x/y');
      assert((y.mode & 0o7777) === 0o600 && y.mtime === 1700000000000 && y.size === 4, 'stat ' + JSON.stringify(y));
      const read = await R.fs('readFile', '/pharo/pharo-local/x/y');
      assert(new TextDecoder().decode(read.data) === 'kept', 'its bytes');
      const d = await R.fs('stat', '/pharo/pharo-local/iceberg/r/.git/refs');
      assert((d.mode & 0o170000) === 0o040000, 'a directory: ' + JSON.stringify(d));
      const l = await R.fs('stat', '/pharo/pharo-local/link');
      assert(l.link === 'x/y', 'a link: ' + JSON.stringify(l));
      const u = await R.fs('readFile', '/pharo/dir é/文件.txt');
      assert(new TextDecoder().decode(u.data) === 'ünïcødé', 'a Unicode path');
      R.send("('pharo-local/link' asFileReference) contents\n");
      await R.expectOut(val("'kept'"));
      await R.prompt();
      // more than TREE_MAX_ENTRIES: the slot keeps the tree it has
      const n = 50001;
      for (let i = 0; i < n; i++) R.post({ type: 'fs', id: 500000 + i, op: 'mkdir', path: '/pharo/many/d' + i });
      await waitFor('the directories', () => R.msgs.some(x => x.id === 500000 + n - 1), 120000);
      assert(!R.msgs.some(x => x.type === 'error' && x.id >= 500000), 'mkdir failed');
      R.post({ type: 'save' });
      await waitFor('saved', () => R.saved.length, 120000);
      await R.prompt(60000);
      const m = R.saved[0];
      assert(!m.error && /^the files of the image \(\d+ MB, \d+ files\) are too large to keep: clones made since the last save are lost on reload$/
               .test(m.treeError || '') && m.treeFiles === treeFiles, 'saved ' + JSON.stringify(m));
      assert(ofLast('meta').treeFiles === treeFiles && ofLast('Pharo.tree').entries.length === treeFiles,
             'the tree of before stays');
    } finally { await R.close(); }
  });

  await check('C7b a store with no room for the files: the image is saved without them, the slot keeps its tree (treeError)', async () => {
    memory.map.clear();
    const T = session({ fresh: 'px' }, on(C));
    let ofT = null;
    try {
      current = T;
      await T.started();
      await T.fs('writeFile', '/pharo/pharo-local/one', { data: 'first' });
      T.post({ type: 'save' });
      await waitFor('saved', () => T.saved.length, 60000);
      await T.prompt(60000);
      const m = T.saved[0], slot = ofT = m.slot.slot;
      assert(!m.error && !m.treeError && m.treeFiles >= 2, 'saved ' + JSON.stringify(m));
      const before = memory.map.get(keyOf(slot, 'meta'));
      // a large clone: the browser has room for the image, not for the files with it
      await T.fs('writeFile', '/pharo/pharo-local/two', { data: 'second' });
      treeQuota = true;
      T.send('Smalltalk at: #NoRoomMarker put: 77\n');
      await T.prompt();
      T.post({ type: 'save' });
      await waitFor('saved again', () => T.saved.length > 1, 60000);
      await T.prompt(60000);
      const m2 = T.saved[1], meta = memory.map.get(keyOf(slot, 'meta'));
      assert(!m2.error && m2.slot.slot === slot && !m2.created && m2.treeFiles === m.treeFiles &&
             /^the files of the image \(\d+ MB, \d+ files\) could not be kept with it \(this browser has no room for them\): clones made since the last save are lost on reload$/
               .test(m2.treeError || ''), 'saved ' + JSON.stringify(m2));
      assert(meta.id !== before.id && meta.savedAt >= before.savedAt && meta.treeFiles === m.treeFiles &&
             !memory.map.get(keyOf(slot, 'Pharo.tree')).entries.some(e => e[0] === 'pharo-local/two'),
             'the image saved, the tree of before kept: ' + JSON.stringify(meta));
    } finally { treeQuota = false; await T.close(); }
    // the image saved boots, with the files of the first save
    const R = session({ slot: ofT }, on(C));
    try {
      current = R;
      await R.started();
      R.send('Smalltalk at: #NoRoomMarker ifAbsent: [ 0 ]\n');
      await R.expectOut(val('77'));
      await R.prompt();
      const one = await R.fs('readFile', '/pharo/pharo-local/one');
      assert(new TextDecoder().decode(one.data) === 'first', 'the file of the first save');
    } finally { await R.close(); }
    // a new slot, with no room for its files: made without them
    const N = session({ fresh: 'px' }, on(C));
    try {
      current = N;
      await N.started();
      await N.fs('writeFile', '/pharo/pharo-local/big', { data: 'big' });
      treeQuota = true;
      N.post({ type: 'save' });
      await waitFor('saved', () => N.saved.length, 60000);
      await N.prompt(60000);
      const m = N.saved[0];
      assert(!m.error && m.created && m.treeFiles === 0 && /no room for them/.test(m.treeError || '') &&
             memory.map.get(keyOf(m.slot.slot, 'meta')) && !memory.map.has(keyOf(m.slot.slot, 'Pharo.tree')),
             'saved ' + JSON.stringify(m));
    } finally { treeQuota = false; await N.close(); }
  });

  await check('C8 init.gitProxy: null or absent is the site\'s default, \'\' none, a URL that one; credentials not through the default', async () => {
    const cases = [[null, 'http://127.0.0.1:9/', false], [undefined, 'http://127.0.0.1:9/', false], ['', '', true],
                   ['ftp://x/', '', true], ['https://proxy.example/', 'https://proxy.example/', true]];
    for (const [given, want, credentials] of cases) {
      const init = { persist: false };
      if (given !== undefined) init.gitProxy = given;
      const G = session(init, on(C));
      try {
        current = G;
        await waitFor('ready', () => G.ready || G.crash, 60000);
        G.alive();
        assert(G.ready.gitProxy === want && G.ready.gitProxyDefault === 'http://127.0.0.1:9/' &&
               G.ready.gitCredentials === credentials, JSON.stringify(given) + ': ready ' + JSON.stringify(G.ready));
      } finally { await G.close(); }
    }
    // a site without a default: none
    const G = session({ persist: false, gitProxy: null });
    try {
      await waitFor('ready', () => G.ready || G.crash, 60000);
      assert(G.ready.gitProxy === (manifest.gitProxyDefault || '') && G.ready.gitProxyDefault === (manifest.gitProxyDefault || '') &&
             G.ready.gitCredentials === !manifest.gitProxyDefault, 'ready ' + JSON.stringify(G.ready));
    } finally { await G.close(); }
  });

  await check('C9 the .sources of a slot: another entry\'s or an extra one of its name; sourcesMissing when the site has none', async () => {
    const image = manifestFile(imageName), changes = manifestFile(changesName);
    const def = sourcesSite.manifest.images[0], pxs = sourcesSite.manifest.images[1];
    const pxSources = pxs.files.find(f => f.path === realSources), legacy = sourcesSite.manifest.extraSources[0];
    const seed = async meta => {
      memory.map.clear();
      await memory.write([['Pharo.image', new Blob([image])], ['Pharo.changes', new Blob([changes])],
                          ['meta', Object.assign({ id: 's', image: 'Pharo.image', changes: 'Pharo.changes',
                                                   imageSize: image.length, changesSize: changes.length, savedAt: 1,
                                                   prepared: !!manifest.world,
                                                   webPackage: manifest.world ? webPackage : 0 }, meta)]]);
    };
    const boot = async () => {
      const X = session({}, on(CS));
      current = X;
      await X.started();
      return X;
    };
    // the name in the image: px's file (the default's has another name)
    await seed({});
    let X = await boot();
    try {
      assert(X.ready.sources === realSources && X.ready.imageId === 'px' && !X.ready.sourcesMissing,
             'ready ' + JSON.stringify(X.ready));
      assert(has(X, pxSources.url) && !X.log.some(u => /\.sources/.test(u) && u !== '/' + pxSources.url),
             'fetched ' + X.log.join(' '));
      X.send('(Object >> #printString) sourceCode lines first\n');
      await X.expectOut(val("'printString'"));
    } finally { await X.close(); }
    // the name of the meta: the extra .sources
    await seed({ sourcesName: legacyName, pharo: '15.0' });
    X = await boot();
    try {
      assert(X.ready.sources === legacyName && X.ready.imageId === null && !X.ready.sourcesMissing,
             'ready ' + JSON.stringify(X.ready));
      assert(has(X, legacy.url), 'fetched ' + X.log.join(' '));
    } finally { await X.close(); }
    // a name that the site does not serve: none, and sourcesMissing
    await seed({ sourcesName: 'Pharo11.0-64bit-1111111.sources', pharo: '11.0' });
    X = await boot();
    try {
      assert(X.ready.sourcesMissing === 'Pharo11.0-64bit-1111111.sources' && X.ready.sources === null &&
             X.ready.pharo === '11.0', 'ready ' + JSON.stringify(X.ready));
      assert(!X.log.some(u => /\.sources/.test(u)), 'nothing fetched: ' + X.log.join(' '));
      X.send('3 + 4\n');
      await X.expectOut(val('7'));
    } finally { await X.close(); }
    assert(def.files.some(f => f.path === otherName), 'the default entry\'s .sources has another name');
  });

  await check('C10 init.slot that is not there: slotMissing; init.fresh unknown: freshMissing; both boot the default entry', async () => {
    memory.map.clear();
    for (const [init, key, value] of [[{ slot: 'zzzz-1-1' }, 'slotMissing', 'zzzz-1-1'],
                                      [{ slot: '../meta' }, 'slotMissing', '../meta'],
                                      [{ fresh: 'nope' }, 'freshMissing', 'nope']]) {
      const X = session(init, on(C));
      try {
        current = X;
        await waitFor('ready', () => X.ready || X.crash, 60000);
        X.alive();
        assert(X.ready[key] === value && X.ready.source === 'download' && X.ready.slot === null &&
               X.ready.imageId === catalogSite.manifest.imageId, JSON.stringify(init) + ': ready ' + JSON.stringify(X.ready));
        for (const f of catalogSite.manifest.files) assert(has(X, f.url), f.url + ' fetched');
      } finally { await X.close(); }
    }
  });
  await check('C11 a save never overwrites another image under the id of its slot; a slot deleted comes back named; an unbound reset deletes nothing', async () => {
    memory.map.clear();
    const st = PharoStorage.open(memory);
    const X = session({ fresh: 'px' }, on(C));
    try {
      current = X;
      await X.started();
      X.post({ type: 'save' });
      await waitFor('saved', () => X.saved.length, 60000);
      await X.prompt(60000);
      const ofX = X.saved[0].slot.slot;
      assert(ofX !== 'main', 'saved ' + JSON.stringify(X.saved[0]));
      // another image under that id (no page of this build does it: a
      // store written by others), with a createdAt of its own
      await st.remove(ofX);
      const at = Date.now() - 1000;
      await memory.write([[keyOf(ofX, 'Pharo.image'), new Blob([new Uint8Array(7)])],
                          [keyOf(ofX, 'Pharo.changes'), new Blob([new Uint8Array(3)])],
                          [keyOf(ofX, 'meta'), { id: 'other', slot: ofX, image: keyOf(ofX, 'Pharo.image'),
                                                 changes: keyOf(ofX, 'Pharo.changes'), imageSize: 7, changesSize: 3,
                                                 savedAt: at, createdAt: at, origin: 'fresh:other', pharo: '13.1' }],
                          [keyOf(ofX, 'Pharo.name'), 'Other']]);
      X.post({ type: 'save' });
      await waitFor('saved again', () => X.saved.length > 1, 60000);
      await X.prompt(60000);
      const m = X.saved[1], sid = m.slot.slot;
      assert(!m.error && m.created && sid !== ofX && sid !== 'main' && m.slot.name === 'Pharo X', 'saved ' + JSON.stringify(m));
      const main = memory.map.get(keyOf(ofX, 'meta'));
      assert(main.id === 'other' && main.imageSize === 7 && memory.map.get(keyOf(ofX, 'Pharo.name')) === 'Other',
             'the other image stays');
      const meta = memory.map.get(keyOf(sid, 'meta'));
      assert(meta.origin === 'fresh:px' && memory.map.get(keyOf(sid, 'Pharo.name')) === 'Pharo X', 'meta ' + JSON.stringify(meta));
      // its slot deleted by a page: the next save makes it again, with its name and origin
      await st.remove(sid);
      X.post({ type: 'save' });
      await waitFor('saved a third time', () => X.saved.length > 2, 60000);
      await X.prompt(60000);
      const m3 = X.saved[2], again = memory.map.get(keyOf(sid, 'meta'));
      assert(!m3.error && !m3.created && m3.slot.slot === sid && m3.slot.name === 'Pharo X' && again &&
             again.origin === 'fresh:px' && memory.map.get(keyOf(sid, 'Pharo.name')) === 'Pharo X',
             'saved ' + JSON.stringify(m3) + ', meta ' + JSON.stringify(again));
    } finally { await X.close(); }
    // a fresh VM is bound to no slot: resetStorage without a slot deletes none
    const keys = [...memory.map.keys()].sort().join();
    const F = session({ fresh: 'px' }, on(C));
    try {
      current = F;
      await F.started();
      F.post({ type: 'resetStorage', id: 1101 });
      const r = await F.reply('reset', 1101);
      assert(!r.error && r.slot === null && [...memory.map.keys()].sort().join() === keys,
             'reset ' + JSON.stringify(r) + ': ' + [...memory.map.keys()]);
    } finally { await F.close(); }
  });
  await C.close();
  await CS.close();
  current = S;

  await S.close();
  // the crashes asked for excepted
  for (const s of sessions) {
    const text = s.out + s.diag + (s.crash ? s.crash.message : '');
    if (!s.crashExpected && ENGINE_ERRORS.test(text)) {
      failures++;
      console.log(`not ok - engine error in session ${s.n}: ` + text.match(ENGINE_ERRORS)[0]);
    }
  }
  fs.rmSync(path.dirname(displayStub), { recursive: true, force: true });
  console.log(`# ${passes} passed, ${failures} failed, ${passes + failures} cases in ` +
              ((now() - t0) / 1000).toFixed(1) + ' s');
  process.exit(failures ? 1 : 0);
})();
