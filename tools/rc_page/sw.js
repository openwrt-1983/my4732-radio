/* MyRadio 遥控 PWA 壳缓存（docs/远程控制方案.md §15）：
 *  - 壳资源 network-first（在线拿最新，离线回退缓存）——保证部署后刷新即新版；
 *  - /api/*（设备端点）与一切跨源（设备 IP）请求永不拦截；
 *  - 平台对 sw.js 发 no-store，浏览器每次导航自动检查更新。 */
const SHELL = 'myradio-shell-v3';
const ASSETS = [
  './',
  './index.html',
  './app.js',
  './manifest.json',
  './icon-192.png',
  './icon-512.png',
];

self.addEventListener('install', (e) => {
  e.waitUntil(
    caches.open(SHELL).then((c) => c.addAll(ASSETS)).then(() => self.skipWaiting())
  );
});

self.addEventListener('activate', (e) => {
  e.waitUntil(
    caches.keys()
      .then((ks) => Promise.all(ks.filter((k) => k !== SHELL).map((k) => caches.delete(k))))
      .then(() => self.clients.claim())
  );
});

self.addEventListener('fetch', (e) => {
  if (e.request.method !== 'GET') return;               /* 写请求直通 */
  const url = new URL(e.request.url);
  if (url.pathname.startsWith('/api/')) return;          /* 设备 API 直通 */
  if (url.origin !== location.origin) return;            /* 跨源（设备 IP）直通 */
  e.respondWith(
    fetch(e.request)
      .then((r) => {
        if (r && r.ok) {
          const copy = r.clone();
          caches.open(SHELL).then((c) => c.put(e.request, copy));
        }
        return r;
      })
      .catch(() => caches.match(e.request).then((c) => c || Response.error()))
  );
});
