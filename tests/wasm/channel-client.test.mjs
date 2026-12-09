// channel-client.test.mjs - unit tests of the command channel's loading and
// clients, without a VM
//
// usage: node tests/wasm/channel-client.test.mjs
//
// 1. vm-driver.js's withChannel(): where the image side of the channel
//    (st/web-channel.st, through its loader) goes in the arguments of the
//    VM, for every mode and for the arguments that the specs make (an st
//    file of their own in the world); the loader (channelLoader()).
// 2. channel-client.js over a driver and over a worker (a fake one): the
//    same surface (call, whenOpen, isOpen, pendingCount), rejections only,
//    never a throw, arguments that are not JSON refused before anything is
//    pending (agy's U3, U3b), whenOpen/isOpen over a worker (B2), fail()
//    and the worker's channel {gone}, and the page's own timeouts and
//    aborts.  Each of agy's checks failed on the client of the spike.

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

await check('review F1 (boot cost): the loader of the file, next to it, which files it in only when the image has not got it', async () => {
  same(Driver.channelLoaderPath(C), '/pharo/st/web-channel-boot.st', 'the loader of CHANNEL_FILE');
  same(Driver.channelLoaderPath('/pharo/lane/c'), '/pharo/lane/c-boot.st', 'a file without .st');
  const loader = Driver.channelLoader(C);
  assert(/class load: '\/pharo\/st\/web-channel\.st'/.test(loader), 'asks WebChannel class>>#load: first');
  assert(/\(CodeImporter fileNamed: '\/pharo\/st\/web-channel\.st'\) logSource: false; parseChunks; evaluate\. \(Smalltalk at: #WebChannel\) stampFile: /.test(loader), 'else files it in, quietly, and stamps it');
  assert(/!\n$/.test(loader) && loader.split('!').length === 2, 'one chunk');
  assert(/load: '\/x\/it''s\.st'/.test(Driver.channelLoader("/x/it's.st")), 'a quote in the path');
  assert(loader.split('\n').length <= 6, 'it stays short: its compilation is paid at every boot');
});

await check('agy round 2 m1: the loader catches the errors of the file (a broken web-channel.st leaves the boot alone), and doubles the ! of a path', async () => {
  const loader = Driver.channelLoader(C);
  assert(/^\[ .*\]\n\ton: Error\n\tdo: \[ :error \| .*error return: nil \]!\n$/s.test(loader.replace(/^"[^"]*"\n/, '')), 'guarded: ' + loader);
  const bang = Driver.channelLoader('/pharo/st/my!channel.st');
  // in chunk format a ! ends the chunk, !! is one !: one chunk, the path whole
  const chunks = bang.replace(/!!/g, '').split('!');
  assert(chunks.length === 2 && chunks[1] === '\n', 'one chunk: ' + JSON.stringify(bang));
  assert(bang.includes("class load: '/pharo/st/my!!channel.st'") && bang.includes("stampFile: '/pharo/st/my!!channel.st'"), 'the path: ' + bang);
});


// ---- 2. the clients (agy's M5: U3, U3b, B2; the lifecycle of a worker's)

const Channel = require(path.join(web, 'channel-client.js'));
const sleep = ms => new Promise(r => setTimeout(r, ms));
async function rejects(p, name) {
  assert(p && typeof p.then === 'function', 'not a Promise: ' + p);
  try { await p; } catch (e) { assert(e.name === name, `${e.name}: ${e.message}, not ${name}`); return e; }
  throw new Error('resolved, not ' + name);
}
// call f, which must answer a Promise and not throw
function async(f) {
  try { return f(); } catch (e) { throw new Error('threw synchronously: ' + e.name + ': ' + e.message); }
}
const settledIn = (p, ms = 30) => Promise.race([p.then(v => ({ v }), e => ({ e: e.name })), sleep(ms).then(() => 'pending')]);
// a worker's client, with the messages it posts
function worker() {
  const posted = [];
  const ch = Channel.overWorker((m, transfer) => posted.push(m));
  return { ch, posted, calls: () => posted.filter(m => m.type === 'call') };
}
const reply = (id, value) => ({ type: 'reply', id, status: 0, payload: new TextEncoder().encode(JSON.stringify(value)) });

await check('U3: overWorker: arguments that are not JSON reject (TypeError) before the call is anyone\'s: nothing pending, nothing posted', async () => {
  const { ch, calls } = worker();
  const ac = new AbortController();
  await rejects(async(() => ch.call('ping', 1n, { signal: ac.signal })), 'TypeError');
  const cycle = []; cycle.push(cycle);
  await rejects(async(() => ch.call('ping', cycle)), 'TypeError');
  assert(ch.pendingCount === 0, 'pending ' + ch.pendingCount);
  assert(calls().length === 0, 'posted ' + JSON.stringify(calls()));
});

await check('U3b: overDriver: what goes wrong is a rejection, never a throw (not JSON, no channel)', async () => {
  const fake = { channel: { call: () => Promise.resolve({ status: 0, bytes: new TextEncoder().encode('1') }),
                            whenOpen: () => Promise.resolve(), isOpen: true, pendingCount: 0 } };
  const ch = Channel.overDriver(fake);
  await rejects(async(() => ch.call('ping', 1n)), 'TypeError');
  assert(await ch.call('ping', 1) === 1, 'a call');
  let none;
  try { none = Channel.overDriver({ channel: null }); } catch (e) { throw new Error('overDriver threw: ' + e.message); }
  await rejects(async(() => none.call('ping', 1)), 'NoChannelError');
  await rejects(async(() => none.whenOpen(10)), 'NoChannelError');
  assert(none.isOpen === false && none.pendingCount === 0, 'isOpen, pendingCount');
});

await check('a post that throws (a worker that cannot take the message): the call rejects, and is not pending', async () => {
  const ch = Channel.overWorker(m => { if (m.type === 'call') throw Object.assign(new Error('could not clone'), { name: 'DataCloneError' }); });
  await rejects(async(() => ch.call('ping', 1)), 'DataCloneError');
  assert(ch.pendingCount === 0, 'pending ' + ch.pendingCount);
});

await check('B2: overWorker has whenOpen and isOpen: NoChannelError while the worker says nothing, resolved when it says the image opened it', async () => {
  const { ch, posted } = worker();
  assert(typeof ch.whenOpen === 'function', 'no whenOpen');
  assert(posted.length && posted[0].type === 'channel', 'the client asks the worker first: ' + JSON.stringify(posted));
  assert(ch.isOpen === false, 'isOpen before');
  await rejects(async(() => ch.whenOpen(20)), 'NoChannelError');
  const later = ch.whenOpen(5000), never = ch.whenOpen();
  assert(ch.handle({ type: 'channel', open: true, epoch: 7, gone: false }) === true, 'handled');
  await later;
  await never;
  assert(ch.isOpen === true && ch.epoch === 7, 'isOpen, epoch');
  await ch.whenOpen(1);
  ch.handle({ type: 'channel', open: false, epoch: 0, gone: false });
  assert(ch.isOpen === false, 'closed');
});

await check('the same surface over a driver and over a worker', async () => {
  const d = Channel.overDriver({ channel: null }), { ch: w } = worker();
  for (const c of [d, w]) {
    for (const k of ['call', 'whenOpen']) assert(typeof c[k] === 'function', k);
    for (const k of ['isOpen', 'pendingCount']) assert(k in c, k);
  }
});

await check('M5: fail() (the worker failed or ended) rejects the calls, the whenOpen()s that wait and the calls after (VMExitedError); so does channel {gone}', async () => {
  for (const how of ['fail', 'gone']) {
    const { ch } = worker();
    const a = ch.call('sleep', 1000), b = ch.call('ping', 1, { timeoutMs: 60000 }), o = ch.whenOpen(60000);
    if (how === 'fail') ch.fail('the worker failed'); else ch.handle({ type: 'channel', open: false, epoch: 0, gone: true });
    await rejects(a, 'VMExitedError');
    await rejects(b, 'VMExitedError');
    await rejects(o, 'VMExitedError');
    await rejects(async(() => ch.call('ping', 2)), 'VMExitedError');
    await rejects(async(() => ch.whenOpen(10)), 'VMExitedError');
    assert(ch.pendingCount === 0 && ch.isOpen === false, how);
  }
});

await check('overWorker: timeouts and aborts reject at once on the page (a worker that never answers), cancel in the worker, and a late reply is ignored', async () => {
  const { ch, posted, calls } = worker();
  const t = ch.call('sleep', 1000, { timeoutMs: 30 });
  const ac = new AbortController();
  const a = ch.call('sleep', 1000, { signal: ac.signal });
  ac.abort();
  await rejects(a, 'AbortError');
  await rejects(t, 'TimeoutError');
  const cancels = posted.filter(m => m.type === 'cancel').map(m => m.id).sort();
  assert(JSON.stringify(cancels) === JSON.stringify(calls().map(m => m.id).sort()), 'cancels ' + JSON.stringify(posted));
  assert(ch.handle(reply(calls()[0].id, 1)) === true && ch.pendingCount === 0, 'a late reply');
  // an aborted signal: no call at all
  await rejects(async(() => ch.call('ping', 1, { signal: AbortSignal.abort() })), 'AbortError');
  assert(calls().length === 2, 'calls ' + calls().length);
  // the timeouts that setTimeout cannot take: none (Infinity), clamped
  const inf = ch.call('ping', 1, { timeoutMs: Infinity });
  assert(await settledIn(inf, 50) === 'pending', 'Infinity is no timeout');
  assert(calls()[2].timeoutMs === 0, 'sent ' + calls()[2].timeoutMs);
  ch.handle(reply(calls()[2].id, 5));
  assert(await inf === 5, 'answered');
});

await check('overWorker: a reply resolves its call; the payload is transferred bytes', async () => {
  const { ch, calls } = worker();
  const p = ch.call('ping', { a: 'é' });
  const c = calls()[0];
  assert(c.payload instanceof Uint8Array && new TextDecoder().decode(c.payload) === '{"op":"ping","args":{"a":"é"}}', 'payload');
  ch.handle(reply(c.id, { a: 'é' }));
  assert(JSON.stringify(await p) === '{"a":"é"}', 'value');
  const q = ch.call('x', null);
  ch.handle({ type: 'reply', id: calls()[1].id, error: { name: 'BusyError', message: 'busy' } });
  await rejects(q, 'BusyError');
  assert(ch.handle({ type: 'output' }) === false, 'not the channel\'s');
});

await check('agy round 2 m3: the notebook kernel whose worker posts a message that cannot be decoded is lost, and its calls that wait reject (VMExitedError), as on the other pages', async () => {
  const Kernel = require(path.join(web, 'nb-kernel.js'));
  let w = null;
  const logs = [];
  const k = Kernel.create({
    createWorker: () => (w = { posted: [], postMessage(m) { this.posted.push(m); }, terminate() { this.terminated = true; } }),
    channel: Channel,
    schedule: f => setTimeout(f, 0),
    onLog: (kind, text) => logs.push(kind + ': ' + text),
  });
  const started = k.start().then(() => 'hello', e => 'failed: ' + ((e && e.reason) || e));
  for (let i = 0; i < 100 && !(w && k.channel); i++) await sleep(5);
  assert(w && k.channel, 'no worker');
  const waiting = k.call('sleep', 60000);
  w.onmessageerror({ type: 'messageerror' });
  assert(JSON.stringify(await settledIn(waiting, 1000)) === '{"e":"VMExitedError"}', 'the call ' + JSON.stringify(await settledIn(waiting, 10)));
  await rejects(k.call('ping', 1), 'VMExitedError');
  assert(w.terminated === true, 'the worker was not terminated');
  assert(/could not be decoded/.test(await started), 'start ' + (await started));
  assert(logs.some(l => /^protocol: .*could not be decoded/.test(l)), 'logs ' + JSON.stringify(logs));
  k.dispose();
});

console.log(`# ${passes} passed, ${failures} failed`);
process.exit(failures ? 1 : 0);
