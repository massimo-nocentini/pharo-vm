// terminate-race.test.js - terminating processes that change their priority
//
// usage: node terminate-race.test.js WEB_DIR IMAGE_DIR [KIND CTRL SLICE]
//
// A controller at priority CTRL starts, 40 times, a process at 40 that loops
// on BODY, waits 1 to 7 ms, and terminates it (Process>>#terminate, from
// another process).  The bodies change the priority of the process that runs
// them (prio: priority: 41, then 40; vu: valueUnpreemptively, which does the
// same) or yield (yield).  #priority: suspends the active process in
// ProcessorScheduler>>#interpriorityYield: while a forked process resumes it,
// and a termination that comes in between makes the stock Pharo 12 image run
// the unwinding in an order where the bottom frame of the process returns to
// nil: Context>>#cannotReturn: ('computation has been terminated', which the
// native VMs report too).  The StackInterpreter freed the stack page of that
// frame before sending cannotReturn: from it, so the next stack page it
// allocated was the page still running: frames divorced and overwritten, and
// in WebAssembly a send of a selector read as 0, whose "forwarder" (memory
// at address 0) the VM followed forever, inside one slice: the host's event
// loop (a browser tab, node) froze.
//
// PHARO_WEB_MODULE names the module (default pharo-web; pharo-web-stock, the
// interpreter without the fast one).
//
// The process gets an error handler (Process>>#errorHandler:) that records
// the error and suspends it, as the console of the site would otherwise exit
// on an unhandled error (the headless image's policy).  The VM boots as the
// Console page does (vm-driver.js, the command channel), with SLICE ms
// slices; without KIND, 1 and 20 (TERMINATE_RACE_SLICES): the race happens
// with both.
//
// Without KIND, the test runs every case in a child process of its own,
// which it stops after 60 s (TERMINATE_RACE_TIMEOUT ms): a VM that froze
// takes its event loop with it,
// so only another process can tell.  A case passes when the 40 terminations
// are done, the channel answers after them, and the only errors are
// 'computation has been terminated'.

'use strict';
const fs = require('fs');
const path = require('path');
const { spawnSync } = require('child_process');

const webDir = path.resolve(process.argv[2] || 'build-wasm/web');
const imageDir = path.resolve(process.argv[3] || path.join(webDir, '..', 'image', 'stock'));
const CASES = [['prio', 50], ['prio', 41], ['vu', 50], ['vu', 41], ['yield', 50]];

if (!process.argv[4]) {
  let failures = 0;
  const slices = (process.env.TERMINATE_RACE_SLICES || '1 20').split(/\s+/).filter(Boolean);
  for (const slice of slices) {
    for (const [kind, ctrl] of CASES) {
      const name = `${kind} at ${ctrl}, ${slice} ms slices`;
      const t0 = Date.now();
      const r = spawnSync(process.execPath, [__filename, webDir, imageDir, kind, String(ctrl), slice],
                          { encoding: 'utf8', timeout: +(process.env.TERMINATE_RACE_TIMEOUT || 60000), killSignal: 'SIGKILL' });
      const out = (r.stdout || '') + (r.stderr || '');
      const ms = Date.now() - t0;
      if (r.status === 0 && /^done 40 /m.test(r.stdout)) {
        console.log(`ok - ${name} (${ms} ms): ${r.stdout.trim().split('\n').pop()}`);
      } else {
        failures++;
        const why = r.signal ? `stopped after ${ms} ms (${r.signal}): the VM froze` : `exit ${r.status}`;
        console.log(`not ok - ${name}: ${why}\n  ${out.trim().split('\n').slice(-12).join('\n  ')}`);
      }
    }
  }
  process.exit(failures ? 1 : 0);
}

const [kind, ctrl, slice] = [process.argv[4], +process.argv[5], +(process.argv[6] || 1)];
const srcDir = path.join(__dirname, '..', '..');
const MODULE = process.env.PHARO_WEB_MODULE || 'pharo-web';
const createPharoVM = require(path.join(webDir, MODULE + '.js'));
const Driver = require(path.join(srcDir, 'packaging', 'emscripten', 'web', 'vm-driver.js'));
const Channel = require(path.join(srcDir, 'packaging', 'emscripten', 'web', 'channel-client.js'));
const st = name => fs.readFileSync(path.join(srcDir, 'packaging', 'emscripten', 'st', name));
const only = ext => {
  const names = fs.readdirSync(imageDir).filter(f => f.endsWith(ext));
  if (names.length !== 1) throw new Error(`expected one ${ext} in ${imageDir}, found ${names.length}`);
  return names[0];
};
const image = only('.image'), sources = only('.sources');
const body = {
  prio: 'Processor activeProcess priority: 41; priority: 40',
  vu: '[ 3 + 4 ] valueUnpreemptively',
  yield: 'Processor yield',
}[kind];
if (!body || !(ctrl > 40 && ctrl < 80) || !(slice > 0)) throw new Error('usage: KIND (prio, vu, yield) CTRL (41..79) SLICE (ms)');
const sleep = ms => new Promise(r => setTimeout(r, ms));

(async () => {
  let output = '', ended = null;
  const dec = new TextDecoder();
  const drv = await Driver.start(createPharoVM, {
    args: Driver.vmArgs('console'), channel: true, sliceMs: slice,
    wasmModule: new WebAssembly.Module(fs.readFileSync(path.join(webDir, MODULE + '.wasm'))),
    files: [
      { path: '/pharo/Pharo.image', data: fs.readFileSync(path.join(imageDir, image)) },
      { path: '/pharo/Pharo.changes', data: fs.readFileSync(path.join(imageDir, image.replace(/\.image$/, '.changes'))) },
      { path: '/pharo/' + sources, data: fs.readFileSync(path.join(imageDir, sources)) },
      { path: '/pharo/st/web-repl.st', data: st('web-repl.st') },
      { path: '/pharo/st/web-channel.st', data: st('web-channel.st') },
    ],
    schedule: f => setImmediate(f),
    onOutput: (fd, bytes) => { output += dec.decode(bytes, { stream: true }); },
    onExit: code => { ended = 'exit ' + code; },
    onCrash: m => { ended = 'crash ' + m; },
  });
  drv.begin();
  const ch = Channel.overDriver(drv);
  await ch.whenOpen(60000);
  const t0 = Date.now();
  await ch.call('eval', `| handler |
    Smalltalk at: #TerminateRaceDone put: OrderedCollection new.
    Smalltalk at: #TerminateRaceErrors put: OrderedCollection new.
    handler := Object newAnonymousSubclass.
    handler compile: 'handleError: anError
      (Smalltalk at: #TerminateRaceErrors) add: anError messageText asString.
      Processor activeProcess suspend'.
    handler := handler new.
    [ 1 to: 40 do: [ :trial | | p |
        p := [ [ true ] whileTrue: [ ${body} ] ] newProcess.
        p priority: 40; errorHandler: handler; resume.
        (Delay forMilliseconds: 1 + (trial \\\\ 7)) wait.
        p terminate.
        (Smalltalk at: #TerminateRaceDone) add: trial ] ] forkAt: ${ctrl}.
    true`, { timeoutMs: 30000 });
  let done = 0;
  while (Date.now() - t0 < 30000 && !ended) {
    await sleep(100);
    done = await ch.call('eval', '(Smalltalk at: #TerminateRaceDone) size', { timeoutMs: 20000 });
    if (done === 40) break;
  }
  const errors = await ch.call('eval', `(Smalltalk at: #TerminateRaceErrors) asArray`, { timeoutMs: 20000 });
  const unexpected = errors.filter(e => e !== 'computation has been terminated');
  console.log(`done ${done} in ${Date.now() - t0} ms, ${errors.length} cannotReturn: errors` +
              (unexpected.length ? `, unexpected: ${JSON.stringify(unexpected)}` : ''));
  if (ended) console.log('the VM ended: ' + ended + '\n' + output.slice(-2000));
  process.exit(done === 40 && !unexpected.length && !ended ? 0 : 1);
})().catch(e => { console.error(String((e && e.stack) || e)); process.exit(1); });
