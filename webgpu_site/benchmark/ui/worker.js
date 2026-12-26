'use strict';
importScripts('./catalog.js', './common.js');
const scope = self.registration.scope;
const root = new URL('../../', scope).href;
// A worker controls only the immutable play/<revision>/ subtree, never the site root.
self.addEventListener('fetch', event => {
  if (event.request.method !== 'GET') return;
  const task = Bench.parse(scope, event.request.url);
  if (!task) return;
  event.respondWith((async () => {
    const client = await self.clients.get(event.clientId);
    const report = (error = '') => client?.postMessage({type:'lab-asset', name:task.name, mode:task.mode, error});
    try {
      const response = await Bench.load(task.asset, task.mode, root);
      report();
      return response;
    } catch (error) {
      report(error.message);
      return Response.error();
    }
  })());
});
