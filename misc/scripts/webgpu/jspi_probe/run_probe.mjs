import http from 'node:http';
import fs from 'node:fs/promises';
import path from 'node:path';
import { spawn, spawnSync } from 'node:child_process';
import { chromium } from 'playwright';

const outDir = path.resolve(process.env.OUT || process.argv[2] || './out');
const probePage = (process.env.PROBE_PAGE || 'probe.html').replace(/^\/+/, '');
const customPage = Boolean(process.env.PROBE_PAGE);
const defaultArgs = ['--enable-unsafe-webgpu', '--enable-features=Vulkan'];
const browserArgs = process.env.PROBE_BROWSER_ARGS
  ? process.env.PROBE_BROWSER_ARGS.trim().split(/\s+/).filter(Boolean)
  : defaultArgs;

const mimeTypes = {
  '.html': 'text/html; charset=utf-8',
  '.js': 'application/javascript; charset=utf-8',
  '.mjs': 'application/javascript; charset=utf-8',
  '.wasm': 'application/wasm',
  '.so': 'application/wasm',
  '.data': 'application/octet-stream',
  '.json': 'application/json; charset=utf-8',
};

let resolvePosted;
const posted = new Promise((resolve) => { resolvePosted = resolve; });

const server = http.createServer(async (req, res) => {
  try {
    if (req.method === 'POST') {
      let body = '';
      for await (const chunk of req) body += chunk;
      res.writeHead(204);
      res.end();
      resolvePosted(JSON.parse(body));
      return;
    }
    const reqUrl = new URL(req.url || '/', 'http://127.0.0.1');
    const relPath = decodeURIComponent(reqUrl.pathname).replace(/^\/+/, '') || probePage;
    const filePath = path.resolve(outDir, relPath);
    if (!filePath.startsWith(outDir + path.sep) && filePath !== outDir) {
      res.writeHead(403);
      res.end('Forbidden');
      return;
    }
    const data = await fs.readFile(filePath);
    const ext = path.extname(filePath).toLowerCase();
    res.writeHead(200, { 'Content-Type': mimeTypes[ext] || 'application/octet-stream' });
    res.end(data);
  } catch (err) {
    res.writeHead(err && err.code === 'ENOENT' ? 404 : 500);
    res.end(err && err.code === 'ENOENT' ? 'Not found' : 'Internal error');
  }
});

let browser;
let exitCode = 1;

try {
  await new Promise((resolve, reject) => {
    server.once('error', reject);
    server.listen(Number(process.env.PROBE_PORT || 0), process.env.PROBE_HOST || '127.0.0.1', resolve);
  });
  const addr = server.address();
  const url = `http://${process.env.PROBE_HOST || '127.0.0.1'}:${addr.port}/${probePage}`;

  // PROBE_EXE=<browser executable> opens the page there; PROBE_EXE=manual prints
  // the URL to open by hand (with PROBE_HOST set to a reachable address).
  // Either way the page POSTs its result back.
  if (process.env.PROBE_EXE) {
    let child;
    if (process.env.PROBE_EXE === 'manual') {
      console.log(`open ${url}`);
    } else {
      const extra = process.env.PROBE_BROWSER_ARGS ? process.env.PROBE_BROWSER_ARGS.trim().split(/\s+/) : [];
      // Firefox relaunches itself, so stop the whole process tree afterwards.
      child = spawn(process.env.PROBE_EXE, [...extra, url], { stdio: 'ignore', detached: process.platform !== 'win32' });
    }
    const timeoutMs = Number(process.env.PROBE_TIMEOUT_MS || 30000);
    const TIMEOUT = Symbol('timeout');
    const result = await Promise.race([posted, new Promise((r) => setTimeout(() => r(TIMEOUT), timeoutMs))]);
    if (child && process.platform === 'win32') {
      spawnSync('taskkill', ['/T', '/F', '/PID', String(child.pid)], { stdio: 'ignore' });
    } else if (child) {
      process.kill(-child.pid, 'SIGKILL');
    }
    const output = result === TIMEOUT ? null : result;
    console.log(JSON.stringify(output));
    exitCode = customPage
      ? (result !== TIMEOUT ? 0 : 1)
      : (output && output.ok === true ? 0 : 1);
    throw null; // Skip the Playwright path; the finally block cleans up.
  }

  // PROBE_CHANNEL=chrome uses the installed Chrome instead of Playwright's Chromium.
  const channel = process.env.PROBE_CHANNEL || undefined;
  browser = await chromium.launch({ headless: true, channel, args: browserArgs });
  const page = await browser.newPage();

  page.on('console', (msg) => {
    if (msg.type() === 'error') {
      console.error(`[browser console.error] ${msg.text()}`);
    }
  });
  page.on('pageerror', (err) => {
    console.error(`[browser pageerror] ${err.message}`);
  });

  await page.goto(url, { waitUntil: 'domcontentloaded' });
  if (customPage) {
    const timeoutMs = Number(process.env.PROBE_TIMEOUT_MS || 30000);
    const TIMEOUT = Symbol('timeout');
    const result = await Promise.race([posted, new Promise((r) => setTimeout(() => r(TIMEOUT), timeoutMs))]);
    console.log(JSON.stringify(result === TIMEOUT ? null : result));
    exitCode = result !== TIMEOUT ? 0 : 1;
  } else {
    const handle = await page.waitForFunction(
      () => globalThis.JSPI_PROBE_RESULT !== undefined,
      { timeout: 30000 }
    );
    await handle.dispose();

    const result = await page.evaluate(() => globalThis.JSPI_PROBE_RESULT);
    console.log(JSON.stringify(result));
    exitCode = result && result.ok === true ? 0 : 1;
  }
} catch (err) {
  if (err === null) {
    // PROBE_EXE path finished.
  } else {
  console.error(`run_probe failed: ${err && err.message ? err.message : err}`);
  exitCode = 1;
  }
} finally {
  if (browser) {
    await browser.close();
  }
  await new Promise((resolve) => server.close(resolve));
  process.exit(exitCode);
}
