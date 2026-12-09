// channel-example.mjs - call into Pharo from node through the command channel
// (experimental: the API may change until the mailbox between VMs has used it)
//
// usage: node channel-example.mjs [WEB_DIR]
//
// Boots the default image of the site WEB_DIR (default: web/ next to this
// script; its manifest.json names the image) in the VM of the pages,
// pharo-web.js, driven by vm-driver.js in this process, with the REPL of
// the Console page on its stdin and the image side of the channel,
// st/web-channel.st, filed in first (the driver's option channel).  Then it
// calls into the image with channel-client.js, as the pages do with
// PharoWorld.call and PharoConsole.call: the built-in handlers, a handler of
// its own, an error and a timeout, and ends the REPL.  Needs node 24.15 or
// later (memory64).  Exits 1 when a call does not answer what it expects.

import fs from 'node:fs';
import path from 'node:path';
import zlib from 'node:zlib';
import { createRequire } from 'node:module';
import { fileURLToPath } from 'node:url';

const here = path.dirname(fileURLToPath(import.meta.url));
const webDir = path.resolve(process.argv[2] || path.join(here, 'web'));
const require = createRequire(import.meta.url);
const Driver = require(path.join(webDir, 'vm-driver.js'));
const PharoChannel = require(path.join(webDir, 'channel-client.js'));
const createPharoVM = require(path.join(webDir, 'pharo-web.js'));

// The files of the site's default image (gzipped on the site), and the two
// st files: the REPL, and the channel's image side
const manifest = JSON.parse(fs.readFileSync(path.join(webDir, 'manifest.json'), 'utf8'));
const entry = (manifest.images || []).find(i => i.default) || manifest.images[0];
const read = url => {
  const data = fs.readFileSync(path.join(webDir, url));
  return url.endsWith('.gz') ? zlib.gunzipSync(data) : data;
};
const files = entry.files.map(f => ({ path: '/pharo/' + f.path, data: read(f.url) }))
  .concat(['web-repl.st', 'web-channel.st'].map(name => ({ path: '/pharo/st/' + name, data: read('st/' + name) })));

let exited;
const exit = new Promise(resolve => { exited = resolve; });
const drv = await Driver.start(createPharoVM, {
  args: Driver.vmArgs('console', '/pharo/' + entry.files.find(f => f.path.endsWith('.image')).path),
  channel: true,                        // file st/web-channel.st in at boot
  files,
  wasmModule: new WebAssembly.Module(fs.readFileSync(path.join(webDir, 'pharo-web.wasm'))),
  schedule: f => setImmediate(f),
  onOutput: (fd, bytes) => { if (fd === 2) process.stderr.write(bytes); },   // (the REPL's prompts are fd 1)
  onExit: code => exited('exit ' + code),
  onCrash: message => exited('crash: ' + message),
});
if (!drv) process.exit(1);
drv.begin();

const vm = PharoChannel.overDriver(drv);
let failed = 0;
async function show(what, promise, expected) {
  let got;
  try { got = await promise; } catch (e) { got = e.name + ': ' + e.message; }
  const ok = JSON.stringify(got) === JSON.stringify(expected);
  if (!ok) failed++;
  console.log((ok ? 'ok   ' : 'FAIL ') + what + ' -> ' + JSON.stringify(got) + (ok ? '' : ', expected ' + JSON.stringify(expected)));
}

const t0 = performance.now();
await vm.whenOpen(120000);              // NoChannelError if the image never opens it
console.log(`the image (${entry.label || entry.id}) opened the channel in ${Math.round(performance.now() - t0)} ms`);

// the built-in handlers: ping (#now, in the dispatcher), eval (the page's only)
await show("call('ping', {hello: 'world'})", vm.call('ping', { hello: 'world' }), { hello: 'world' });
await show("call('eval', '3 + 4')", vm.call('eval', '3 + 4'), 7);
// a handler of our own, registered by name (#fork: a process of its own)
await show('register sum', vm.call('eval', "WebChannel at: 'sum' put: [ :xs | xs inject: 0 into: [ :a :b | a + b ] ]. true"), true);
await show("call('sum', [1, 2, 3, 4])", vm.call('sum', [1, 2, 3, 4]), 10);
// errors are rejections named after the Smalltalk error, and so on
await show("call('eval', '1/0')", vm.call('eval', '1/0').catch(e => e.name), 'ZeroDivide');
await show("call('nope')", vm.call('nope').catch(e => e.name), 'NoHandler');
// a timeout rejects, and terminates the call's process in the image
await show("call('sleep', 5000, {timeoutMs: 100})", vm.call('sleep', 5000, { timeoutMs: 100 }).catch(e => e.name), 'TimeoutError');

drv.eof();                              // the end of the REPL's input: the image quits
await show('the end of the REPL', exit, 'exit 0');
await show('a call after the exit', vm.call('ping', 1).catch(e => e.name), 'VMExitedError');
process.exit(failed ? 1 : 0);
