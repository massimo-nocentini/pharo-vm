// channel-client.test.mjs - unit tests of the command channel's loading and
// clients, without a VM
//
// usage: node tests/wasm/channel-client.test.mjs
//
// 1. vm-driver.js's withChannel(): where the image side of the channel
//    (st/web-channel.st) goes in the arguments of the VM, for every mode
//    and for the arguments that the specs make (an st file of their own in
//    the world).

import path from 'node:path';
import { createRequire } from 'node:module';
import { fileURLToPath } from 'node:url';

const here = path.dirname(fileURLToPath(import.meta.url));
const require = createRequire(import.meta.url);
const web = path.join(here, '..', '..', 'packaging', 'emscripten', 'web');
const Driver = require(path.join(web, 'vm-driver.js'));

let failures = 0, passes = 0;
async function check(name, f) {
  try { await f(); passes++; console.log('ok - ' + name); }
  catch (e) { failures++; console.log('not ok - ' + name + '\n  ' + ((e && e.stack) || e)); }
}
function assert(c, msg) { if (!c) throw new Error('assertion failed: ' + msg); }
const same = (a, b, msg) => assert(JSON.stringify(a) === JSON.stringify(b), `${msg}: ${JSON.stringify(a)}, not ${JSON.stringify(b)}`);

const C = Driver.CHANNEL_FILE;

await check('withChannel: the channel first, quietly, in every mode; the specs\' world files after it', async () => {
  same(C, '/pharo/st/web-channel.st', 'CHANNEL_FILE');
  const head = ['--headless', '/pharo/Pharo.image', '--no-default-preferences'];
  same(Driver.withChannel(Driver.vmArgs('console')), head.concat(['st', '--no-source', C, '/pharo/st/web-repl.st']), 'console');
  same(Driver.withChannel(Driver.vmArgs('notebook')), head.concat(['st', '--no-source', C, '/pharo/st/web-notebook.st']), 'notebook');
  same(Driver.withChannel(Driver.vmArgs('world')), head.concat(['--interactive', 'st', '--no-source', C]), 'world');
  // world.spec.mjs, git.spec.mjs, webfetch.spec.mjs: vmArgs('world') + st FILE
  same(Driver.withChannel(Driver.vmArgs('world').concat(['st', '/pharo/st/world-probe.st'])),
       head.concat(['--interactive', 'st', '--no-source', C, '/pharo/st/world-probe.st']), 'world + a spec\'s file');
  same(Driver.withChannel(head.concat(['st', '--quit', '/x.st'])), head.concat(['st', '--quit', '--no-source', C, '/x.st']), 'st --quit');
  same(Driver.withChannel(head.concat(['st', '/x.st', '--no-source'])), head.concat(['st', C, '/x.st', '--no-source']), '--no-source after');
  // the image given elsewhere
  same(Driver.withChannel(Driver.vmArgs('console', '/pharo/slot/my.image')),
       ['--headless', '/pharo/slot/my.image', '--no-default-preferences', 'st', '--no-source', C, '/pharo/st/web-repl.st'], 'image');
});

await check('withChannel: once; another command, or another file', async () => {
  const once = Driver.withChannel(Driver.vmArgs('console'));
  same(Driver.withChannel(once), once, 'twice');
  const ev = ['--headless', '/pharo/Pharo.image', 'eval', '3 + 4'];
  same(Driver.withChannel(ev), ev, 'eval: as it is');
  same(Driver.withChannel(Driver.vmArgs('world'), '/pharo/lane/c.st').slice(-3), ['st', '--no-source', '/pharo/lane/c.st'], 'another file');
  const args = Driver.vmArgs('console');
  Driver.withChannel(args);
  same(args, Driver.vmArgs('console'), 'the arguments given are not changed');
});

console.log(`# ${passes} passed, ${failures} failed`);
process.exit(failures ? 1 : 0);
