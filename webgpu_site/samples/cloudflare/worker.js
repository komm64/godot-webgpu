// Runs only for paths without a static file: the large files are stored as
// Brotli, because one static file may not exceed 25 MiB.
const TYPES = { wasm: 'application/wasm', pck: 'application/octet-stream' };

export default {
	async fetch(request, env) {
		const url = new URL(request.url);
		const type = TYPES[url.pathname.split('.').pop()];
		if (!type) {
			return new Response('Not found', { status: 404 });
		}
		url.pathname += '.br';
		const file = await env.ASSETS.fetch(new Request(url, request));
		const headers = new Headers(file.headers);
		if (file.ok) {
			headers.set('Content-Type', type);
			headers.set('Content-Encoding', 'br');
		}
		return new Response(file.body, { status: file.status, headers, encodeBody: 'manual' });
	},
};
