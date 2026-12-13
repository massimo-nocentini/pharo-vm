// interpreter-setting.js - which interpreter the VMs of the pages run
//
// UMD: the global PharoInterpreter of the pages (<script>: index.html and
// world.html), a CommonJS module in node.  pharo-web.js has the fast
// interpreter of this site (WASM_LLVM_IR, unified LLVM-IR + AOT + SIMD128);
// with WASM_STOCK_INTERP the build also has pharo-web-stock.js, the same VM
// with the interpreter that VMMaker generates, as the native VMs and
// upstream have it (manifest.stockModule).  The choice is 'fast', the
// default, or 'stock': the radios #interpreter-fast and #interpreter-stock
// of the Settings dialog, which the pages show only when the manifest has a
// stockModule.
//
// It is kept in localStorage under KEY: 'stock', or absent, which is fast,
// as anything else is.  Without storage (a private window, blocked site
// data) it holds for the page, and so does one that could not be kept.  A
// page's URL may choose for that page only, never kept: ?vm=stock or
// ?vm=fast (for links and tests), as the URL was when the page loaded: the
// pages keep it in the URLs that they rewrite and in their links to each
// other (urlChoice), so a reload or the other page keeps it too.  A choice
// applies to the VMs that start
// after it (a Restart); the pages give a VM the module of the choice: the
// worker's URL says which script it imports (?vm=stock, vm-worker.js), and
// the page compiles the matching .wasm.
//
//   PharoInterpreter.KEY            'pharo-wasm.interpreter'
//   PharoInterpreter.fromUrl(search)   'fast', 'stock' or null: the ?vm= of
//                                   search (default location.search)
//   PharoInterpreter.urlChoice()    the ?vm= of the URL when the page
//                                   loaded ('fast', 'stock' or null)
//   PharoInterpreter.stored()       the kept choice: 'fast' or 'stock'
//   PharoInterpreter.read()         the choice of this page: urlChoice(),
//                                   else the kept one
//   PharoInterpreter.write(choice)  keep it; whether this browser kept it
//   PharoInterpreter.onChange(cb)   cb(stored()) when another page changed
//                                   it (storage events)
//   PharoInterpreter.effective(manifest)  the choice that a VM starting now
//                                   runs: 'stock' only when the manifest
//                                   (null while unknown: then it is
//                                   assumed) has a stockModule
//   PharoInterpreter.wasmFile(choice)    'pharo-web.wasm' or 'pharo-web-stock.wasm'
//   PharoInterpreter.workerQuery(choice) '' or 'vm=stock', for the URL of
//                                   vm-worker.js
//   PharoInterpreter.label(choice)  'fast' or 'upstream', for the notes

(function (root, factory) {
  if (typeof module === 'object' && module.exports) module.exports = factory();
  else root.PharoInterpreter = factory();
})(typeof self !== 'undefined' ? self : this, function () {
  'use strict';

  const KEY = 'pharo-wasm.interpreter', STOCK = 'stock', FAST = 'fast';

  // localStorage, or null (a getter that throws)
  function storage() {
    try { return typeof localStorage !== 'undefined' && localStorage ? localStorage : null; } catch (e) { return null; }
  }

  const normal = v => v === STOCK ? STOCK : FAST;

  function fromUrl(search) {
    try {
      const s = search !== undefined ? search : (typeof location !== 'undefined' ? location.search : '');
      const v = new URLSearchParams(s).get('vm');
      return v === STOCK || v === FAST ? v : null;
    } catch (e) { return null; }
  }

  // the URL's, as the page loaded
  const URL_CHOICE = fromUrl();
  const urlChoice = () => URL_CHOICE;

  // The choice of this page, and whether it is newer than the kept one
  let session = FAST, unkept = false;

  function stored() {
    const ls = storage();
    if (!ls || unkept) return session;
    try { return normal(ls.getItem(KEY)); } catch (e) { return session; }
  }

  function read() { return URL_CHOICE || stored(); }

  function write(choice) {
    session = normal(choice);
    unkept = true;
    const ls = storage();
    if (ls) {
      try {
        if (session === STOCK) ls.setItem(KEY, STOCK); else ls.removeItem(KEY);
        unkept = false;
      } catch (e) { /* quota, or blocked: it holds for this page */ }
    }
    return !unkept;
  }

  // Another page of the site changed it (a key of null: storage cleared)
  function onChange(cb) {
    if (typeof addEventListener !== 'function') return;
    addEventListener('storage', e => {
      if (e.key !== KEY && e.key !== null) return;
      unkept = false;
      cb(stored());
    });
  }

  function effective(manifest) {
    const choice = read();
    return choice === STOCK && (!manifest || manifest.stockModule) ? STOCK : FAST;
  }

  const wasmFile = choice => choice === STOCK ? 'pharo-web-stock.wasm' : 'pharo-web.wasm';
  const workerQuery = choice => choice === STOCK ? 'vm=stock' : '';
  const label = choice => choice === STOCK ? 'upstream' : 'fast';

  return { KEY, fromUrl, urlChoice, stored, read, write, onChange, effective, wasmFile, workerQuery, label };
});
