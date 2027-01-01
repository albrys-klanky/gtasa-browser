/*! coi-serviceworker - enables Cross-Origin Isolation (COOP/COEP) on static hosts like GitHub Pages */
if (typeof window === 'undefined') {
  self.addEventListener('install', () => {
    self.skipWaiting();
  });

  self.addEventListener('activate', (event) => {
    event.waitUntil(self.clients.claim());
  });

  self.addEventListener('fetch', (event) => {
    const req = event.request;
    if (req.cache === 'only-if-cached' && req.mode !== 'same-origin') {
      return;
    }
    event.respondWith(
      fetch(req)
        .then((response) => {
          if (response.status === 0) {
            return response;
          }
          const headers = new Headers(response.headers);
          headers.set('Cross-Origin-Embedder-Policy', 'require-corp');
          headers.set('Cross-Origin-Opener-Policy', 'same-origin');
          headers.set('Cross-Origin-Resource-Policy', 'cross-origin');
          return new Response(response.body, {
            status: response.status,
            statusText: response.statusText,
            headers,
          });
        })
        .catch((err) => {
          console.error('[coi-serviceworker] fetch failed:', err);
          return new Response('Network error', { status: 503 });
        }),
    );
  });
} else {
  (() => {
    if (window.crossOriginIsolated) {
      sessionStorage.removeItem('coiReloaded');
      return;
    }
    if (!('serviceWorker' in navigator)) {
      return;
    }
    const scriptEl = document.currentScript;
    const swUrl = scriptEl && scriptEl.src ? scriptEl.src : './coi-serviceworker.js';
    navigator.serviceWorker
      .register(swUrl)
      .then((registration) => {
        const reloadOnce = () => {
          if (sessionStorage.getItem('coiReloaded')) return;
          sessionStorage.setItem('coiReloaded', '1');
          window.location.reload();
        };
        if (registration.active && !navigator.serviceWorker.controller) {
          reloadOnce();
        }
        registration.addEventListener('updatefound', () => {
          const installing = registration.installing;
          if (!installing) return;
          installing.addEventListener('statechange', () => {
            if (installing.state === 'activated' && !window.crossOriginIsolated) {
              reloadOnce();
            }
          });
        });
      })
      .catch((err) => {
        console.error('[coi-serviceworker] registration failed:', err);
      });
  })();
}
