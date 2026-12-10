// display-renderer-worker.js - dedicated drawing worker for detached Pharo World rendering
//
// Owns an OffscreenCanvas transferred from the page and receives dirty-rect RGBA
// frame patches directly from vm-worker.js over a MessagePort, keeping drawing
// detached from both the VM worker thread and the browser's main thread.
//
// Messages (controller -> worker):
//   init  { canvas: OffscreenCanvas, port?: MessagePort }
//   frame { kind: 'frame', width, height, patches, pixels }   (when not using port)
//   close
//
// Messages (worker -> controller):
//   ready
//   error { message }

'use strict';

const params = new URLSearchParams(self.location.search);
const V = params.get('v') || '';
const q = V ? '?v=' + encodeURIComponent(V) : '';
importScripts('display-worker.js' + q);

let renderer = null;
let framePort = null;

function handleFrame(m) {
  if (!renderer || !m || m.kind !== 'frame') return;
  try {
    renderer.apply(m);
  } catch (e) {
    postMessage({ type: 'error', message: String((e && e.message) || e) });
  }
}

onmessage = ({ data: m }) => {
  if (!m) return;
  if (m.type === 'init') {
    try {
      if (!m.canvas) throw new Error('display-renderer-worker: init.canvas is required');
      if (framePort) {
        framePort.onmessage = null;
        try { framePort.close(); } catch (_) {}
        framePort = null;
      }
      renderer = PharoDisplay.createRenderer(m.canvas);
      if (m.port) {
        framePort = m.port;
        framePort.onmessage = ({ data }) => handleFrame(data);
      }
      postMessage({ type: 'ready' });
    } catch (e) {
      postMessage({ type: 'error', message: String((e && e.message) || e) });
    }
    return;
  }
  if (m.type === 'close') {
    if (framePort) {
      framePort.onmessage = null;
      try { framePort.close(); } catch (_) {}
      framePort = null;
    }
    renderer = null;
    return;
  }
  if (m.kind === 'frame') {
    handleFrame(m);
  }
};
