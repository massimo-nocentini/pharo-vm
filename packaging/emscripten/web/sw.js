// sw.js - service worker for the Pharo VM WebAssembly PWA
//
// Registered by pwa.js at the site root so GitHub Pages subpaths
// (e.g. /pharo-vm/) stay scoped to the deployment.  stage.mjs substitutes
// @BUILD@ with the deterministic build id on every build, so updating the
// site rotates CACHE_NAME and purges stale caches on activate.
//
// Install precaches the complete offline shell for both world.html and
// index.html (scripts, workers, pharo-web.{js,wasm}, manifest.json, the
// manifest.st Smalltalk scripts, and the default .sources.gz) so that a
// saved IndexedDB slot can boot offline after a single first visit.
// Heavy catalog images (*.image.gz, *.changes.gz), optional stock VM
// modules, and embed demos are intentionally excluded from precache.
//
// Fetch strategy: network-first with cache fallback strictly restricted to
// an explicit allowlist of same-origin GET app-shell assets within the
// registration scope (skipping Range requests, sw.js, *.image.gz,
// *.changes.gz, embed*, and any non-allowlisted paths).

'use strict';

const BUILD = '@BUILD@';
const CACHE_PREFIX = 'pharo-vm-';
const CACHE_NAME = CACHE_PREFIX + BUILD;

// Complete offline shell needed to boot both world.html and index.html from
// a saved IndexedDB slot after a single visit.  Do not add pharo-web-stock.*,
// embed*, pharo-embed.js, image/*.image.gz, or image/*.changes.gz here.
const REQUIRED_PAGES = [
  './',
  './world.html',
  './index.html',
];

const REQUIRED_ASSETS = [
  './app.webmanifest?v=' + BUILD,
  './favicon.png?v=' + BUILD,
  './pharo-logo.png?v=' + BUILD,
  './icon-192.png?v=' + BUILD,
  './icon-512.png?v=' + BUILD,
  './pwa.js?v=' + BUILD,
  './keymap.js?v=' + BUILD,
  './open-image.js?v=' + BUILD,
  './vm-storage.js?v=' + BUILD,
  './catalog.js?v=' + BUILD,
  './git-proxy.js?v=' + BUILD,
  './network-setting.js?v=' + BUILD,
  './interpreter-setting.js?v=' + BUILD,
  './images.js?v=' + BUILD,
  './channel-client.js?v=' + BUILD,
  './world.js?v=' + BUILD,
  './page.js?v=' + BUILD,
  './notebook-lib.js?v=' + BUILD,
  './notebook-st.js?v=' + BUILD,
  './nb-kernel.js?v=' + BUILD,
  './notebook.js?v=' + BUILD,
  './vm-worker.js?v=' + BUILD,
  './vm-driver.js?v=' + BUILD,
  './display-worker.js?v=' + BUILD,
  './display-renderer-worker.js?v=' + BUILD,
  './pharo-web.js?v=' + BUILD,
  './pharo-web.wasm?v=' + BUILD,
];

const BUILD_META_RE = /<meta\s+name="pharo-build"\s+content="([^"]+)"/i;

const ALLOWED_EXACT = new Set([
  '',
  'world.html',
  'index.html',
  'app.webmanifest',
  'manifest.json',
  'favicon.png',
  'pharo-logo.png',
  'icon-192.png',
  'icon-512.png',
  'icon-maskable-512.png',
  'THIRD-PARTY-NOTICES.txt',
  'pwa.js',
  'keymap.js',
  'open-image.js',
  'vm-storage.js',
  'catalog.js',
  'git-proxy.js',
  'network-setting.js',
  'interpreter-setting.js',
  'images.js',
  'channel-client.js',
  'world.js',
  'page.js',
  'notebook-lib.js',
  'notebook-st.js',
  'nb-kernel.js',
  'notebook.js',
  'vm-worker.js',
  'vm-driver.js',
  'display-worker.js',
  'display-renderer-worker.js',
  'pharo-web.js',
  'pharo-web.wasm',
  'pharo-web-stock.js',
  'pharo-web-stock.wasm',
]);

const ALLOWED_ST = /^st\/[^/]+\.st$/;
const ALLOWED_SOURCES = /^image\/(?:[^/]+\/)?[^/]+\.sources\.gz$/;

function isCacheablePath(relPath) {
  return (
    ALLOWED_EXACT.has(relPath) ||
    ALLOWED_ST.test(relPath) ||
    ALLOWED_SOURCES.test(relPath)
  );
}

function isPagePath(relPath) {
  return relPath === '' || relPath === 'world.html' || relPath === 'index.html';
}

function isIgnoreSearchFallbackPath(relPath) {
  return isPagePath(relPath) || relPath === 'manifest.json';
}

function isCacheableResponse(response, url) {
  if (!response || response.status !== 200 || response.type !== 'basic') return false;
  const cc = (response.headers.get('cache-control') || '').toLowerCase();
  if (/\b(?:no-store|private)\b/.test(cc)) return false;
  const ct = (response.headers.get('content-type') || '').toLowerCase();
  if (ct.includes('text/event-stream')) return false;
  if (url.searchParams.has('v') && url.searchParams.get('v') !== BUILD) return false;
  return true;
}

async function htmlMatchesBuild(response) {
  try {
    const text = await response.text();
    const m = BUILD_META_RE.exec(text);
    return !!m && m[1] === BUILD;
  } catch (e) {
    return false;
  }
}

function defaultSourcesUrls(manifest) {
  if (!manifest || typeof manifest !== 'object') return [];
  const entries = [];
  if (Array.isArray(manifest.images) && manifest.images.length) {
    const defaultEntry =
      (typeof manifest.imageId === 'string' &&
        manifest.images.find((e) => e && e.id === manifest.imageId)) ||
      manifest.images.find((e) => e && e.default) ||
      manifest.images[0];
    if (defaultEntry) entries.push(defaultEntry);
    if (typeof manifest.worldImageId === 'string') {
      const worldEntry = manifest.images.find((e) => e && e.id === manifest.worldImageId);
      if (worldEntry && worldEntry !== defaultEntry) entries.push(worldEntry);
    }
  } else if (Array.isArray(manifest.files)) {
    entries.push({ files: manifest.files });
  }

  const seen = new Set();
  const urls = [];
  for (const entry of entries) {
    const files = entry && Array.isArray(entry.files) ? entry.files : [];
    for (const f of files) {
      if (
        f &&
        typeof f.path === 'string' &&
        f.path.endsWith('.sources') &&
        typeof f.url === 'string' &&
        f.url.length > 0 &&
        !seen.has(f.url)
      ) {
        seen.add(f.url);
        urls.push('./' + f.url.replace(/^\.?\//, '') + '?v=' + BUILD);
      }
    }
  }
  return urls;
}

async function installCache() {
  const cache = await caches.open(CACHE_NAME);
  // Bypass browser HTTP cache (e.g. GitHub Pages' max-age=600) for unversioned
  // HTML pages and verify each page matches this worker's BUILD before storing.
  await Promise.all(REQUIRED_PAGES.map(async (u) => {
    const res = await fetch(new Request(u, { cache: 'reload' }));
    if (!res.ok) throw new Error('Failed to fetch ' + u + ': ' + res.status);
    if (!(await htmlMatchesBuild(res.clone()))) {
      throw new Error('Build mismatch while precaching ' + u);
    }
    await cache.put(u, res);
  }));
  await cache.addAll(REQUIRED_ASSETS);

  const manifestUrl = './manifest.json?v=' + BUILD;
  const manifestRes = await fetch(manifestUrl);
  if (!manifestRes.ok) {
    throw new Error('Failed to fetch manifest.json: ' + manifestRes.status);
  }
  await cache.put(manifestUrl, manifestRes.clone());
  const manifest = await manifestRes.json();

  const stUrls = Array.isArray(manifest.st)
    ? manifest.st
        .filter((p) => typeof p === 'string' && p.length > 0)
        .map((p) => './' + p.replace(/^\.?\//, '') + '?v=' + BUILD)
    : [];
  if (stUrls.length) {
    await cache.addAll(stUrls);
  }

  const sourcesUrls = defaultSourcesUrls(manifest);
  if (sourcesUrls.length) {
    await Promise.allSettled(sourcesUrls.map((u) => cache.add(u)));
  }
}

self.addEventListener('install', (event) => {
  // Do not call self.skipWaiting() unconditionally: on first install there is
  // no active worker so activation is immediate; on subsequent build updates,
  // waiting until open tabs close avoids deleting ?v=<old-build> caches out
  // from under live tabs.
  event.waitUntil(installCache());
});

self.addEventListener('activate', (event) => {
  event.waitUntil(
    caches.keys()
      .then((keys) => Promise.all(
        keys
          .filter((key) => key.startsWith(CACHE_PREFIX) && key !== CACHE_NAME)
          .map((key) => caches.delete(key))
      ))
      .then(() => self.clients.claim())
  );
});

async function networkFirst(request, url, relPath, onWriteDone) {
  try {
    const response = await fetch(request);
    if (isCacheableResponse(response, url)) {
      try {
        const copy = response.clone();
        const isPage = isPagePath(relPath);
        const checkCopy = isPage ? response.clone() : null;
        const cacheKey = isPage
          ? new URL(relPath || './', self.registration.scope).href
          : request;
        (async () => {
          // Do not overwrite an active worker's cache with HTML from a newer
          // deploy whose ?v= assets this worker will not cache.
          if (checkCopy && !(await htmlMatchesBuild(checkCopy))) return;
          const cache = await caches.open(CACHE_NAME);
          await cache.put(cacheKey, copy);
        })()
          .catch(() => {})
          .then(onWriteDone, onWriteDone);
      } catch (e) {
        onWriteDone();
      }
    } else {
      onWriteDone();
    }
    return response;
  } catch (err) {
    onWriteDone();
    let cache;
    try {
      cache = await caches.open(CACHE_NAME);
    } catch (e) {
      throw err;
    }
    let cached = await cache.match(request);
    if (!cached && isIgnoreSearchFallbackPath(relPath)) {
      cached = await cache.match(request, { ignoreSearch: true });
      if (!cached && relPath === '') {
        cached = await cache.match('./index.html');
      }
    }
    if (cached) return cached;
    throw err;
  }
}

self.addEventListener('fetch', (event) => {
  const { request } = event;
  if (request.method !== 'GET') return;
  if (request.headers.has('range')) return;

  let url;
  try {
    url = new URL(request.url);
  } catch (e) {
    return;
  }
  if (url.origin !== self.location.origin) return;
  if (!url.href.startsWith(self.registration.scope)) return;

  const relPath = url.href.slice(self.registration.scope.length).split(/[?#]/)[0];
  if (!isCacheablePath(relPath)) return;

  let onWriteDone;
  const writeDone = new Promise((resolve) => { onWriteDone = resolve; });
  event.waitUntil(writeDone);
  event.respondWith(networkFirst(request, url, relPath, onWriteDone));
});
