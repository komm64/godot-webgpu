'use strict';
// Asset keys use the content hash, never the outer GitHub Pages host.
globalThis.Bench = {
  cache(root) {
    return 'godot-webgpu:startup-lab:v1:' + new URL(root).pathname;
  },
  assets(build, sample) {
    if (!Object.hasOwn(LAB.builds, build) || !Object.hasOwn(LAB.samples, sample)) return null;
    return {...LAB.builds[build].assets, 'index.pck': LAB.samples[sample].pck};
  },
  parse(scope, request) {
    if (!request.startsWith(scope)) return null;
    const parts = request.slice(scope.length).split('/');
    if (parts.length !== 4) return null;
    const [build, sample, mode, name] = parts;
    if (mode !== 'cold' && mode !== 'warm') return null;
    const assets = this.assets(build, sample);
    if (!assets || !Object.hasOwn(assets, name)) return null;
    return {asset: assets[name], name, mode};
  },
  // Rotate each build through every position; warm order mirrors fresh order.
  sequence(ids, round) {
    const position = round % ids.length;
    const order = [...ids.slice(position), ...ids.slice(0, position)];
    return [...order.map(id => [id, 'cold']), ...order.reverse().map(id => [id, 'warm'])];
  },
  async load(asset, mode, root) {
    const url = new URL(asset.file, root);
    const cache = await caches.open(this.cache(root));
    // Cold never reads the lab cache. Warm never silently falls back to a download.
    const hit = mode === 'warm';
    const response = hit ? await cache.match(url) : await fetch(url, {cache:'no-store', redirect:'error'});
    if (!response?.ok || response.status !== 200) {
      throw Error(hit ? 'Cached asset missing. Run fresh first.' : 'Download failed: ' + asset.file);
    }
    const bytes = await response.arrayBuffer();
    if (bytes.byteLength !== asset.bytes) throw Error('Size mismatch: ' + asset.file);
    const hash = Array.from(new Uint8Array(await crypto.subtle.digest('SHA-256', bytes)),
      b => b.toString(16).padStart(2,'0')).join('');
    if (hash !== asset.sha256) throw Error('Hash mismatch: ' + asset.file);
    const mime = asset.file.endsWith('.wasm') ? 'application/wasm'
      : asset.file.endsWith('.js') ? 'text/javascript' : 'application/octet-stream';
    const result = new Response(bytes, {headers: {'Content-Type':mime,'Cache-Control':'no-store'}});
    if (!hit) await cache.put(url, result.clone());
    return result;
  }
};
