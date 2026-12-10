// display-worker.js - the display of the Pharo world, in the VM's worker
//
// UMD: the global PharoDisplay in the worker (vm-worker.js loads it with
// importScripts when its init has a display), a CommonJS module in node
// (tests/wasm/world-harness.mjs).
//
//   const display = PharoDisplay.create(init.display, post);
//   ... createPharoVM({ ..., webDisplay: display })   // through vm-driver.js
//   display.handle({ kind: 'attach' }, vm);          // once the VM started
//   PharoDisplay.onMessage(message, vm);             // the page's "display"
//
// The display is the Module.webDisplay of the VM: the WebDisplayPlugin
// (src/emscripten/plugins/WebDisplayPlugin.c) calls its methods inside a
// slice, so they only draw and post, and never call into the VM:
//
//   open(width, height, title)     the world's window opens
//   present(pixels, width, height, rects, count)
//                                  paint the dirty rectangles of the frame:
//                                  width * height RGBA pixels at byte address
//                                  pixels of HEAPU8, count rectangles of 4
//                                  int32 (x, y, width, height) at byte address
//                                  rects; both valid during the call only
//   setTitle(title), setCursor(rgba, width, height, hotX, hotY),
//   setClipboard(text), focus()
//
// The canvas is init.canvas, the OffscreenCanvas that the page transferred,
// drawn with putImageData through an ImageData over HEAPU8, which is made
// again when the frame moves or changes size, or when a growth of the memory
// detached the old one.  The canvas takes the size of the frame, which the
// image makes devicePixelRatio times the size of the world in CSS pixels
// (its canvasScaleFactor), and the page shows it at that size divided by the
// ratio, one frame pixel per device pixel; what was drawn in a slice shows
// when the worker's task ends.
//
// In detached mode (init.mode === 'detached' or init.port provided without
// init.canvas), the VM worker does not own a canvas at all: present() copies
// the dirty rectangles' RGBA bytes into a single transferable ArrayBuffer and
// posts {type: 'display', kind: 'frame', frame, width, height, rects, full,
// patches, pixels} either directly to init.port (e.g. a dedicated drawing
// worker owning an OffscreenCanvas) or through post (the main thread).
// PharoDisplay.createRenderer(canvas) paints those frame messages on any
// thread (an HTMLCanvasElement on the main thread, an OffscreenCanvas in a
// drawing worker, or a memory framebuffer when canvas is null).
//
// Without a canvas and outside detached mode (node), the frame is copied
// into display.frame {width, height, data}, a memory framebuffer.
//
// The page sees the display through messages {type: 'display', kind, ...},
// posted with post(message, transfer):
//
//   displayOpen {width, height, title}
//   title {title}
//   cursor {rgba (an ArrayBuffer, transferred), width, height, hotX, hotY}
//   clipboardSet {text}           the image copied text
//   focus                         the image wants the keyboard
//   frame {frame, width, height, rects}   a present was painted (count)
//
// and sends its own, which onMessage handles between slices:
//
//   event {event}          an input record of 8 integers (see OSWebDriver)
//   resize {width, height, pixelWidth, pixelHeight}
//                          the canvas has that size now, in CSS pixels and in
//                          device pixels (the CSS ones when they are not
//                          given): the extents of the plugin, then a resize
//                          record of the CSS size
//   clipboard {text}       the text of a paste, before the key that pastes
//
// Each of them kicks the VM.  The display learns its VM, whose memory
// present() reads, from the first message that comes with it: attach, which
// the worker hands it once PharoVMDriver.start answered the VM, and which
// does nothing else, or else the page's first message (world.js sends the
// size of a canvas it shows at once, before the VM boots).  When the
// plugin's ring of events is full, the records wait here, and are pushed
// again a little later; mouse moves waiting there merge into the last one.

(function (root, factory) {
  if (typeof module === 'object' && module.exports) module.exports = factory();
  else root.PharoDisplay = factory();
})(typeof self !== 'undefined' ? self : this, function () {
  'use strict';

  // The types of the event records (OSWebDriver)
  const MOVE = 1, RESIZE = 8;
  const MAX_EXTENT = 16384;             // WebDisplayPlugin's largest canvas side
  const RETRY_MS = 16;                  // a full ring is tried again after this, a frame

  const now = () => (typeof performance !== 'undefined' ? performance.now() : Date.now());
  const clamp = (n, lo, hi) => Math.max(lo, Math.min(hi, Math.floor(Number(n) || 0)));

  let current = null;

  function create(init, post) {
    init = init || {};
    post = post || (() => {});
    const canvas = init.canvas || null;
    const port = init.port || null;
    const detached = !canvas && (init.mode === 'detached' || !!port);
    const ctx = canvas ? canvas.getContext('2d', { alpha: false }) : null;
    let vm = null, image = null, retry = 0, closed = false;
    let sentWidth = 0, sentHeight = 0;
    const backlog = [];
    const pendingPort = [];
    const frame = (canvas || detached) ? null : { width: 0, height: 0, data: new Uint8ClampedArray(0), rects: [] };
    // presents, the pixels they painted, when; events pushed, and pushes the
    // full ring refused
    const stats = { presents: 0, pixels: 0, firstPresentAt: 0, lastPresentAt: 0, events: 0, refused: 0 };

    const heap = () => vm && vm.module;

    // The ImageData over the frame in the memory of the VM
    function imageOf(M, pixels, width, height) {
      const buffer = M.HEAPU8.buffer;
      if (!image || image.data.buffer !== buffer || image.data.byteOffset !== pixels ||
          image.width !== width || image.height !== height || !image.data.length)
        image = new ImageData(new Uint8ClampedArray(buffer, pixels, width * height * 4), width, height);
      return image;
    }

    function paintCanvas(M, pixels, width, height, rects) {
      let full = false;
      if (canvas.width !== width || canvas.height !== height) {
        canvas.width = width;           // which clears it
        canvas.height = height;
        full = true;
      }
      const img = imageOf(M, pixels, width, height);
      if (full) ctx.putImageData(img, 0, 0);
      else for (const [x, y, w, h] of rects) ctx.putImageData(img, 0, 0, x, y, w, h);
    }

    function paintMemory(M, pixels, width, height, rects) {
      const src = M.HEAPU8;
      if (frame.width !== width || frame.height !== height) {
        frame.width = width;
        frame.height = height;
        frame.data = new Uint8ClampedArray(width * height * 4);
        rects = [[0, 0, width, height]];
      }
      for (const [x, y, w, h] of rects) {
        for (let row = y; row < y + h; row++) {
          const at = (row * width + x) * 4;
          frame.data.set(src.subarray(pixels + at, pixels + at + w * 4), at);
        }
      }
    }

    // Pack dirty rectangles' RGBA pixels into one tight transferable ArrayBuffer
    // so the drawing thread (main thread or dedicated render worker) can blit them
    // with putImageData without sharing WASM linear memory.
    function packDetached(M, pixels, width, height, rects) {
      const base = pixels >>> 0;
      const fullBytes = width * height * 4;
      let full = width !== sentWidth || height !== sentHeight;
      const valid = [];
      let total = 0;
      if (!full) {
        for (let i = 0; i < rects.length; i++) {
          const r = rects[i];
          const x0 = Math.max(0, r[0] | 0);
          const y0 = Math.max(0, r[1] | 0);
          const x1 = Math.min(width, (r[0] | 0) + (r[2] | 0));
          const y1 = Math.min(height, (r[1] | 0) + (r[3] | 0));
          const cw = x1 - x0, ch = y1 - y0;
          if (cw <= 0 || ch <= 0) continue;
          valid.push([x0, y0, cw, ch]);
          total += cw * ch * 4;
          if (total >= fullBytes) { full = true; break; }
        }
      }
      if (full) {
        sentWidth = width;
        sentHeight = height;
        const out = new Uint8ClampedArray(fullBytes);
        out.set(M.HEAPU8.subarray(base, base + fullBytes));
        return { full: true, patches: [{ x: 0, y: 0, w: width, h: height, offset: 0 }], pixels: out.buffer };
      }
      if (!total) {
        return { full: false, patches: [], pixels: new ArrayBuffer(0) };
      }
      const out = new Uint8ClampedArray(total);
      const src = M.HEAPU8;
      const stride = width * 4;
      const patches = [];
      let off = 0;
      for (let i = 0; i < valid.length; i++) {
        const [x, y, w, h] = valid[i];
        const rowBytes = w * 4;
        patches.push({ x, y, w, h, offset: off });
        if (x === 0 && w === width) {
          const start = base + y * stride;
          out.set(src.subarray(start, start + h * stride), off);
          off += h * stride;
        } else {
          for (let row = 0; row < h; row++) {
            const start = base + (y + row) * stride + x * 4;
            out.set(src.subarray(start, start + rowBytes), off);
            off += rowBytes;
          }
        }
      }
      return { full: false, patches, pixels: out.buffer };
    }

    // Push the records waiting here, as long as the ring takes them
    function drain() {
      const M = heap();
      if (closed || !M || vm.dead) { backlog.length = 0; return; }
      while (backlog.length) {
        const e = backlog[0];
        if (!M._webdisplay_push_event(e[0], e[1], e[2], e[3], e[4], e[5], e[6], e[7])) {
          stats.refused++;
          break;
        }
        backlog.shift();
        stats.events++;
      }
      if (backlog.length && !retry) {
        retry = setTimeout(() => {
          retry = 0;
          drain();
          if (!closed && vm && !vm.dead) vm.kick();
        }, RETRY_MS);
      }
    }

    function queue(record) {
      const e = new Array(8);
      for (let i = 0; i < 8; i++) e[i] = (Number(record[i]) || 0) | 0;
      const last = backlog[backlog.length - 1];
      if (last && last[0] === MOVE && e[0] === MOVE && last[5] === e[5]) backlog[backlog.length - 1] = e;
      else backlog.push(e);
    }

    const display = {
      // ---- Module.webDisplay, inside a slice

      open(width, height, title) {
        if (closed) return;
        post({ type: 'display', kind: 'displayOpen', width, height, title });
        if (port) {
          try { port.postMessage({ type: 'display', kind: 'displayOpen', width, height, title }); } catch (_) {}
        }
      },

      present(pixels, width, height, rects, count) {
        const M = heap();
        if (closed || !M || width <= 0 || height <= 0) return;
        const H = M.HEAP32, list = [];
        for (let i = 0, r = rects >>> 2; i < count; i++, r += 4) list.push([H[r], H[r + 1], H[r + 2], H[r + 3]]);
        const t = now();
        stats.presents++;
        for (const r of list) stats.pixels += r[2] * r[3];
        if (!stats.firstPresentAt) stats.firstPresentAt = t;
        stats.lastPresentAt = t;
        if (canvas) {
          paintCanvas(M, pixels, width, height, list);
          post({ type: 'display', kind: 'frame', frame: stats.presents, width, height, rects: count });
        } else if (detached) {
          const packed = packDetached(M, pixels, width, height, list);
          if (port) {
            try {
              port.postMessage({
                type: 'display', kind: 'frame', frame: stats.presents,
                width, height, rects: count, full: packed.full, patches: packed.patches, pixels: packed.pixels,
              }, [packed.pixels]);
            } catch (_) {}
            post({ type: 'display', kind: 'frame', frame: stats.presents, width, height, rects: count, full: packed.full, detached: true });
          } else {
            post({
              type: 'display', kind: 'frame', frame: stats.presents,
              width, height, rects: count, full: packed.full, patches: packed.patches, pixels: packed.pixels,
            }, [packed.pixels]);
          }
        } else {
          paintMemory(M, pixels, width, height, list);
          frame.rects = list;
          post({ type: 'display', kind: 'frame', frame: stats.presents, width, height, rects: count });
        }
      },

      setTitle(title) {
        if (closed) return;
        post({ type: 'display', kind: 'title', title });
      },

      setCursor(rgba, width, height, hotX, hotY) {
        if (closed) return;
        post({ type: 'display', kind: 'cursor', rgba: rgba.buffer, width, height, hotX, hotY }, [rgba.buffer]);
      },

      setClipboard(text) {
        if (closed) return;
        post({ type: 'display', kind: 'clipboardSet', text });
      },

      focus() {
        if (closed) return;
        post({ type: 'display', kind: 'focus' });
      },

      // ---- the page's messages, between slices

      handle(m, driver) {
        if (closed) return;
        if (driver) vm = driver;
        const M = heap();
        if (!M || vm.dead) return;
        if (pendingPort.length) {
          const queued = pendingPort.splice(0);
          for (const pm of queued) display.handle(pm, vm);
        }
        switch (m.kind) {
        case 'attach':                  // the VM only
          return;
        case 'event':
          queue(m.event || []);
          break;
        case 'resize': {
          const width = clamp(m.width, 0, MAX_EXTENT), height = clamp(m.height, 0, MAX_EXTENT);
          M._webdisplay_set_extent(width, height);
          M._webdisplay_set_pixel_extent(clamp(m.pixelWidth == null ? width : m.pixelWidth, 0, MAX_EXTENT),
                                         clamp(m.pixelHeight == null ? height : m.pixelHeight, 0, MAX_EXTENT));
          queue([RESIZE, now(), 0, 0, width, 0, height, 0]);
          break;
        }
        case 'clipboard': {
          const bytes = new TextEncoder().encode(String(m.text || ''));
          const p = Number(M._webdisplay_clipboard_buffer(bytes.length));
          if (p) {
            M.HEAPU8.set(bytes, p);     // HEAPU8 after the call: it may have grown the memory
            M._webdisplay_clipboard_commit(bytes.length);
          }
          break;
        }
        default:
          return;
        }
        drain();
        vm.kick();
      },

      close() {
        if (closed) return;
        closed = true;
        clearTimeout(retry);
        retry = 0;
        backlog.length = 0;
        pendingPort.length = 0;
        if (port) {
          port.onmessage = null;
          try { port.close(); } catch (_) {}
        }
        if (current === display) current = null;
      },

      frame, stats,
      get backlog() { return backlog.length; },
      get detached() { return detached; },
    };

    if (port) {
      port.onmessage = ev => {
        if (closed) return;
        const msg = ev && ev.data;
        if (!msg || !msg.kind) return;
        if (!vm) {
          if (pendingPort.length < 256) pendingPort.push(msg);
          return;
        }
        if (!vm.dead) display.handle(msg, vm);
      };
    }

    current = display;
    return display;
  }

  // Reusable detached frame painter: applies {kind: 'frame', width, height,
  // patches, pixels} messages from a detached VM worker onto an HTMLCanvasElement
  // (main thread), an OffscreenCanvas (dedicated drawing worker), or a memory
  // framebuffer (when canvas is null, e.g. in Node tests).
  function createRenderer(canvas) {
    const ctx = canvas ? canvas.getContext('2d', { alpha: false }) : null;
    if (canvas && !ctx) throw new Error('PharoDisplay.createRenderer: failed to obtain 2D canvas context');
    const frame = canvas ? null : { width: 0, height: 0, data: new Uint8ClampedArray(0), rects: [] };
    let painted = 0;

    function makeImageData(view, w, h) {
      return typeof ImageData === 'function' ? new ImageData(view, w, h) : { data: view, width: w, height: h };
    }

    function apply(m) {
      if (!m || m.kind !== 'frame') return false;
      const width = m.width | 0, height = m.height | 0;
      const patches = Array.isArray(m.patches) ? m.patches : [];
      const pixelsBuf = m.pixels;
      if (width <= 0 || height <= 0 || !pixelsBuf) return false;
      const bytes = pixelsBuf instanceof ArrayBuffer ? new Uint8ClampedArray(pixelsBuf)
        : ArrayBuffer.isView(pixelsBuf) ? new Uint8ClampedArray(pixelsBuf.buffer, pixelsBuf.byteOffset, pixelsBuf.byteLength)
        : null;
      if (!bytes) return false;

      if (canvas && ctx) {
        if (canvas.width !== width || canvas.height !== height) {
          canvas.width = width;
          canvas.height = height;
        }
        for (let i = 0; i < patches.length; i++) {
          const p = patches[i];
          const x = p.x | 0, y = p.y | 0, w = p.w | 0, h = p.h | 0, off = p.offset | 0;
          const len = w * h * 4;
          if (w <= 0 || h <= 0 || x < 0 || y < 0 || x + w > width || y + h > height) continue;
          if (off < 0 || off + len > bytes.length) continue;
          const view = bytes.subarray(off, off + len);
          ctx.putImageData(makeImageData(view, w, h), x, y);
        }
      } else if (frame) {
        if (frame.width !== width || frame.height !== height) {
          frame.width = width;
          frame.height = height;
          frame.data = new Uint8ClampedArray(width * height * 4);
        }
        const stride = width * 4;
        frame.rects = [];
        for (let i = 0; i < patches.length; i++) {
          const p = patches[i];
          const x = p.x | 0, y = p.y | 0, w = p.w | 0, h = p.h | 0, off = p.offset | 0;
          const rowBytes = w * 4;
          const len = rowBytes * h;
          if (w <= 0 || h <= 0 || x < 0 || y < 0 || x + w > width || y + h > height) continue;
          if (off < 0 || off + len > bytes.length) continue;
          frame.rects.push([x, y, w, h]);
          if (x === 0 && w === width) {
            frame.data.set(bytes.subarray(off, off + len), y * stride);
          } else {
            for (let row = 0; row < h; row++) {
              const dstAt = (y + row) * stride + x * 4;
              const srcAt = off + row * rowBytes;
              frame.data.set(bytes.subarray(srcAt, srcAt + rowBytes), dstAt);
            }
          }
        }
      }
      painted++;
      return true;
    }

    return {
      apply,
      frame,
      get painted() { return painted; },
      get width() { return canvas ? canvas.width : frame.width; },
      get height() { return canvas ? canvas.height : frame.height; },
    };
  }

  // vm-worker.js passes the page's display messages here, with the driver
  function onMessage(m, vm) {
    if (current) current.handle(m, vm);
  }

  return { create, createRenderer, onMessage };
});
