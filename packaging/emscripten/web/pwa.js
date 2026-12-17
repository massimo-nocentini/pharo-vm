// pwa.js - Progressive Web App wiring for the Pharo VM for WebAssembly
//
// Loaded in <head> by world.html and index.html (strict CSP compliant: no
// inline scripts):
// - Listens for Chromium's beforeinstallprompt / appinstalled events from
//   parse time so early prompts are never missed, and wires the optional
//   #install header button once the DOM is ready.
// - Registers ./sw.js as soon as the DOM is ready so first-visit offline
//   shell precaching begins promptly without waiting for slow subresources.
// - Synchronizes the light/dark <meta name="theme-color"> tags when the user
//   overrides the theme via <html data-theme="light|dark">.

(function () {
  'use strict';

  // ---- service worker registration

  function registerServiceWorker() {
    if (location.protocol === 'file:' || !('serviceWorker' in navigator)) return;
    try {
      navigator.serviceWorker
        .register('./sw.js', { scope: './', updateViaCache: 'none' })
        .catch(() => {});
    } catch (e) {
      // Restricted or private browsing contexts may deny access synchronously.
    }
  }

  // ---- install prompt (#install)

  const standaloneQuery = window.matchMedia ? window.matchMedia('(display-mode: standalone)') : null;
  const isStandalone = () => Boolean((standaloneQuery && standaloneQuery.matches) || navigator.standalone === true);

  let deferredPrompt = null;
  let installBtn = null;

  function showInstall() {
    if (!installBtn || !deferredPrompt || isStandalone()) return;
    installBtn.hidden = false;
    installBtn.disabled = false;
  }

  function hideInstall() {
    if (!installBtn) return;
    installBtn.hidden = true;
    installBtn.disabled = false;
  }

  // Capture beforeinstallprompt and appinstalled immediately at parse time
  // before <body> finishes parsing so early browser prompts are never missed.
  window.addEventListener('beforeinstallprompt', (e) => {
    e.preventDefault();
    if (isStandalone()) return;
    deferredPrompt = e;
    showInstall();
  });

  window.addEventListener('appinstalled', () => {
    deferredPrompt = null;
    hideInstall();
  });

  if (standaloneQuery) {
    const onStandaloneChange = (e) => {
      if (!e.matches) return;
      deferredPrompt = null;
      hideInstall();
    };
    if (typeof standaloneQuery.addEventListener === 'function') {
      standaloneQuery.addEventListener('change', onStandaloneChange);
    } else if (typeof standaloneQuery.addListener === 'function') {
      standaloneQuery.addListener(onStandaloneChange);
    }
  }

  function bindInstallButton() {
    installBtn = document.getElementById('install');
    if (!installBtn) return;

    if (deferredPrompt && !isStandalone()) {
      showInstall();
    } else {
      hideInstall();
    }

    installBtn.addEventListener('click', async () => {
      if (!deferredPrompt) {
        hideInstall();
        return;
      }
      const promptEvent = deferredPrompt;
      deferredPrompt = null;
      installBtn.disabled = true;
      try {
        await promptEvent.prompt();
        await promptEvent.userChoice;
      } catch (e) {
        // Ignore prompt rejections or browser cancellations.
      } finally {
        hideInstall();
      }
    });
  }

  // ---- adaptive theme-color synchronization

  const LIGHT_COLOR = '#f4f6f8';
  const DARK_COLOR = '#0f1216';

  function setupThemeColor() {
    const lightMeta = document.querySelector('meta[name="theme-color"][media*="light"]');
    const darkMeta = document.querySelector('meta[name="theme-color"][media*="dark"]');
    if (!lightMeta && !darkMeta) return;

    function syncThemeColor() {
      const theme = document.documentElement.dataset.theme;
      if (theme === 'light') {
        if (lightMeta) lightMeta.content = LIGHT_COLOR;
        if (darkMeta) darkMeta.content = LIGHT_COLOR;
      } else if (theme === 'dark') {
        if (lightMeta) lightMeta.content = DARK_COLOR;
        if (darkMeta) darkMeta.content = DARK_COLOR;
      } else {
        if (lightMeta) lightMeta.content = LIGHT_COLOR;
        if (darkMeta) darkMeta.content = DARK_COLOR;
      }
    }

    syncThemeColor();
    if (typeof MutationObserver === 'function') {
      new MutationObserver(syncThemeColor).observe(document.documentElement, {
        attributes: true,
        attributeFilter: ['data-theme'],
      });
    }
  }

  function onReady() {
    bindInstallButton();
    setupThemeColor();
    registerServiceWorker();
  }

  if (document.readyState === 'loading') {
    document.addEventListener('DOMContentLoaded', onReady, { once: true });
  } else {
    onReady();
  }
})();
