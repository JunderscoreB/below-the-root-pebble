/* Local-only download helper Service Worker (HTTPS / GitHub Pages).
 * Serves the user's locally built .pbw from memory with a real HTTP
 * Content-Disposition header so Android Chrome preserves the .pbw extension.
 * Zero network requests are ever made by this worker.
 */

let pendingPbw = null;
let pendingFilename = 'below-the-root-pebble.pbw';

self.addEventListener('install', () => {
  self.skipWaiting();
});

self.addEventListener('activate', (event) => {
  event.waitUntil(self.clients.claim());
});

self.addEventListener('message', (event) => {
  const data = event.data;
  if (data && data.type === 'stage-pbw' && data.buffer) {
    pendingPbw = new Uint8Array(data.buffer);
    pendingFilename = data.filename || 'below-the-root-pebble.pbw';
    if (event.ports && event.ports[0]) {
      event.ports[0].postMessage({ ok: true });
    }
  }
});

self.addEventListener('fetch', (event) => {
  const url = new URL(event.request.url);
  if (url.pathname.endsWith('/download/' + pendingFilename) && pendingPbw) {
    const bytes = pendingPbw;
    event.respondWith(
      new Response(bytes, {
        status: 200,
        headers: {
          'Content-Type': 'application/octet-stream',
          'Content-Disposition': `attachment; filename="${pendingFilename}"`,
          'Content-Length': String(bytes.byteLength),
          'Cache-Control': 'no-store',
        },
      })
    );
  }
});
