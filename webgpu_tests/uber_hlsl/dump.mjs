// Node 22+. Attach to a fresh about:blank page on an existing CDP endpoint,
// optionally inject a probe script, navigate, and record console/log events.
// Usage: node dump.mjs CDP_HTTP_URL PAGE_URL NEW_EVENTS_JSONL [SECONDS] [PROBE_JS]
// With PROBE_JS, window.__probeWgsl is read at the end into NEW_EVENTS_JSONL.wgsl.json.
import { openSync, closeSync, writeSync, readFileSync, writeFileSync } from 'node:fs';
import { once } from 'node:events';
import { setTimeout as delay } from 'node:timers/promises';

const [endpoint, url, output, seconds = '60', probe] = process.argv.slice(2);
if (!output || !(Number(seconds) > 0 && Number(seconds) <= 540)) {
  throw Error('Usage: node dump.mjs CDP_HTTP_URL PAGE_URL NEW_EVENTS_JSONL [SECONDS] [PROBE_JS]');
}
const response = await fetch(new URL('/json/list', endpoint), { signal: AbortSignal.timeout(5000) });
if (!response.ok) throw Error(`CDP target list: HTTP ${response.status}`);
const page = (await response.json()).find(t => t.type === 'page' && t.url === 'about:blank');
if (!page) throw Error('Start with a fresh about:blank tab');
const file = openSync(output, 'wx');
const pending = new Map();
let sequence = 0;
let lastEvent = Date.now();
let events = 0;
const ws = new WebSocket(page.webSocketDebuggerUrl);
function command(method, params = {}, timeoutMs = 10000) {
  return new Promise((resolve, reject) => {
    const id = ++sequence;
    const timeout = setTimeout(() => {
      pending.delete(id);
      reject(Error(`${method} timed out`));
    }, timeoutMs);
    pending.set(id, msg => {
      clearTimeout(timeout);
      if (msg.error) reject(Error(msg.error.message));
      else resolve(msg.result);
    });
    ws.send(JSON.stringify({ id, method, params }));
  });
}
ws.addEventListener('message', ({ data }) => {
  const msg = JSON.parse(data);
  if (pending.has(msg.id)) {
    pending.get(msg.id)(msg);
    pending.delete(msg.id);
  } else if (['Runtime.consoleAPICalled', 'Log.entryAdded', 'Runtime.exceptionThrown'].includes(msg.method)) {
    writeSync(file, data + '\n');
    lastEvent = Date.now();
    events++;
  }
});
try {
  await once(ws, 'open', { signal: AbortSignal.timeout(5000) });
  await command('Runtime.enable');
  await command('Log.enable');
  await command('Page.enable');
  if (probe) await command('Page.addScriptToEvaluateOnNewDocument', { source: readFileSync(probe, 'utf8') });
  const result = await command('Page.navigate', { url });
  if (result.errorText) throw Error(result.errorText);
  const end = Date.now() + Number(seconds) * 1000;
  while (Date.now() < end) {
    await delay(5000);
    // Responsiveness probe: a page stuck in a synchronous wait cannot answer.
    const t0 = Date.now();
    let alive = 'timeout';
    try {
      await command('Runtime.evaluate', { expression: '1', returnByValue: true }, 4000);
      alive = `${Date.now() - t0}ms`;
    } catch {}
    console.log(`[dump] t=${Math.round((Date.now() - end) / 1000 + Number(seconds))}s events=${events} idle=${Date.now() - lastEvent}ms eval=${alive}`);
  }
  if (ws.readyState !== WebSocket.OPEN) throw Error('CDP disconnected during capture');
  if (probe) {
    // Optional: Dawn's own "// Dumped WGSL" messages also carry module sources.
    try {
      const r = await command('Runtime.evaluate', { expression: 'JSON.stringify(window.__probeWgsl || {})', returnByValue: true }, 20000);
      writeFileSync(output + '.wgsl.json', r.result.value);
    } catch (e) {
      console.log(`[dump] probe WGSL not read: ${e.message}`);
    }
  }
} finally {
  ws.close();
  closeSync(file);
}
