#!/usr/bin/env node
// CDP page runner for webgpu_tests/demo_sweep (Node 22+, built-in WebSocket & fetch).

import fs from 'node:fs';
import path from 'node:path';

const INIT_SCRIPT = `(() => {
  const sweep = { gpu: [], frames: 0, firstFrame: null, live: {} };
  window.__sweep = sweep;
  // Count presents by the engine, not page animation callbacks.
  // performance.now() in this document is relative to navigation.
  sweep.stableFrames = 0;
  // Keep fallback PNGs out of the once-per-second CDP stats snapshots.
  const backup = {};
  Object.defineProperty(sweep, 'backup', { value: backup });
  let warmSampled = false;

  // A software GPU can take longer than a frame interval to render one frame,
  // and a readback sits behind all frames in the GPU queue. The engine waits
  // once frame_queue_size frames (2 by default) are unfinished. Hold the next
  // frame back in projects that allow more.
  const MAX_UNFINISHED_FRAMES = 2;
  sweep.unfinished = 0;
  const trackPresent = (queue) => {
    if (!queue || typeof queue.onSubmittedWorkDone !== 'function') return;
    sweep.unfinished++;
    const done = () => { sweep.unfinished--; };
    queue.onSubmittedWorkDone().then(done, done);
  };
  if (window.requestAnimationFrame && window.cancelAnimationFrame) {
    const raf = window.requestAnimationFrame.bind(window);
    const caf = window.cancelAnimationFrame.bind(window);
    const pending = new Map();
    let nextId = 1;
    window.requestAnimationFrame = (callback) => {
      const id = nextId++;
      const run = (time) => {
        if (sweep.unfinished > MAX_UNFINISHED_FRAMES) {
          pending.set(id, raf(run));
          return;
        }
        pending.delete(id);
        callback(time);
      };
      pending.set(id, raf(run));
      return id;
    };
    window.cancelAnimationFrame = (id) => {
      if (pending.has(id)) caf(pending.get(id));
      pending.delete(id);
    };
  }

  // The driver acquires the canvas texture, submits the frame and only then
  // returns to JavaScript or waits. A microtask queued by the acquisition runs
  // after that last submission and before the browser expires the texture.
  let acquired = false;
  const present = () => {
    acquired = false;
    trackPresent(sweep.device?.queue);
    const now = performance.now();
    if (sweep.firstFrame === null) sweep.firstFrame = now;
    sweep.frames++;
    if (now - sweep.firstFrame >= 1000) sweep.stableFrames++;
    // An idle scene may never draw twice. A busy software GPU may still be
    // draining its startup queue when we request the end-of-run screenshot.
    // Keep the first present and one later sample, not a copy of every frame.
    if (!sweep.device) return;
    const source = sweep.grabWanted ? 'requested' : sweep.frames === 1 ? 'first' :
      !warmSampled && now - sweep.firstFrame >= 200 ? 'warm' : null;
    if (!source) return;
    if (source !== 'first') warmSampled = true;
    sweep.grabWanted = false;
    sweep.grabId = (sweep.grabId || 0) + 1;
    grabCanvas(sweep.texture, sweep.device).catch((err) => ({ error: String(err) })).then((image) => {
      image.source = source;
      if (source === 'requested') sweep.canvas = image;
      else backup[source] = image;
    });
  };

  // Live GPU objects per type (created minus destroyed). Releasing a WebGPU
  // object only drops the JS reference; its memory waits for the garbage
  // collector, which does not keep up with per-frame churn (#80). So every
  // freed buffer, texture and query set must be destroy()ed, and a live count
  // that keeps growing is a leak.
  if (typeof GPUDevice !== 'undefined') {
    for (const [type, create] of [['buffer', 'createBuffer'], ['texture', 'createTexture'], ['querySet', 'createQuerySet']]) {
      const cls = { buffer: globalThis.GPUBuffer, texture: globalThis.GPUTexture, querySet: globalThis.GPUQuerySet }[type];
      const origCreate = GPUDevice.prototype[create];
      if (!cls || !origCreate) continue;
      sweep.live[type] = 0;
      const destroyed = new WeakSet();
      GPUDevice.prototype[create] = function (...a) {
        const o = origCreate.apply(this, a);
        sweep.live[type]++;
        return o;
      };
      const origDestroy = cls.prototype.destroy;
      cls.prototype.destroy = function (...a) {
        if (!destroyed.has(this)) {
          destroyed.add(this);
          sweep.live[type]--;
        }
        return origDestroy.apply(this, a);
      };
    }
  }

  if (navigator.gpu && typeof navigator.gpu.requestAdapter === 'function') {
    const origRequestAdapter = navigator.gpu.requestAdapter.bind(navigator.gpu);
    navigator.gpu.requestAdapter = async function (...args) {
      const adapter = await origRequestAdapter(...args);
      if (adapter && typeof adapter.requestDevice === 'function' && !adapter.__sweepWrapped) {
        adapter.__sweepWrapped = true;
        const origRequestDevice = adapter.requestDevice.bind(adapter);
        adapter.requestDevice = async function (...dArgs) {
          // Exercise the minimum WebGPU texture budget even on a higher-tier adapter.
          if (window.__sweepMinTextureLimit) {
            const desc = dArgs[0] ?? {};
            dArgs[0] = { ...desc, requiredLimits: { ...desc.requiredLimits, maxSampledTexturesPerShaderStage: 16 } };
          }
          const device = await origRequestDevice(...dArgs);
          if (window.__sweepMinTextureLimit && device.limits.maxSampledTexturesPerShaderStage !== 16) {
            throw new Error('The minimum-texture-limit test requires exactly 16 sampled textures per stage');
          }
          if (device && !device.__sweepWrapped) {
            device.__sweepWrapped = true;
            device.addEventListener('uncapturederror', (e) => {
              const msg = e && e.error ? (e.error.message ?? String(e.error)) : String(e);
              sweep.gpu.push(String(msg).slice(0, 300));
            });
          }
          return device;
        };
      }
      return adapter;
    };
  }

  // Headless Chrome can composite a WebGPU canvas as black. Remember the
  // acquired texture and copy it at the engine present. A frame may have
  // many intermediate submissions; none should replace a pending readback.
  if (typeof GPUCanvasContext !== 'undefined') {
    const C = GPUCanvasContext.prototype;
    const origConfigure = C.configure;
    C.configure = function (cfg) {
      this.__sweepDevice = cfg.device;
      return origConfigure.call(this, { ...cfg, usage: (cfg.usage ?? GPUTextureUsage.RENDER_ATTACHMENT) | GPUTextureUsage.COPY_SRC });
    };
    const origGet = C.getCurrentTexture;
    C.getCurrentTexture = function () {
      const t = origGet.call(this);
      // Without JSPI the driver also reads buffers through a detached canvas.
      if (!this.canvas.isConnected) return t;
      sweep.texture = t;
      sweep.device = this.__sweepDevice;
      if (!acquired) {
        acquired = true;
        queueMicrotask(present);
      }
      return t;
    };
  }

  async function grabCanvas(t, dev) {
    const w = t.width, h = t.height, bpr = Math.ceil((w * 4) / 256) * 256;
    let buf;
    try {
      // Scope only the probe's own work, not any subsequent engine commands.
      dev.pushErrorScope('validation');
      let mapped;
      try {
        buf = dev.createBuffer({ size: bpr * h, usage: GPUBufferUsage.COPY_DST | GPUBufferUsage.MAP_READ });
        const enc = dev.createCommandEncoder();
        enc.copyTextureToBuffer({ texture: t }, { buffer: buf, bytesPerRow: bpr }, [w, h]);
        dev.queue.submit([enc.finish()]);
        // Enqueue the map now, before more frames land behind the copy.
        mapped = buf.mapAsync(GPUMapMode.READ);
      } finally {
        const [error] = await Promise.all([dev.popErrorScope(), mapped]);
        if (error) throw new Error(error.message);
      }
      const bgra = String(t.format).startsWith('bgra');
      const src = new Uint8Array(buf.getMappedRange());
      const img = new ImageData(w, h);
      let s = 0, s2 = 0, n = 0;
      for (let y = 0; y < h; y++) {
        for (let x = 0; x < w; x++) {
          const i = y * bpr + x * 4, o = (y * w + x) * 4;
          img.data[o] = src[i + (bgra ? 2 : 0)];
          img.data[o + 1] = src[i + 1];
          img.data[o + 2] = src[i + (bgra ? 0 : 2)];
          img.data[o + 3] = 255;
          if ((x + y) % 7 === 0) {
            const l = (src[i] + src[i + 1] + src[i + 2]) / 3;
            s += l; s2 += l * l; n++;
          }
        }
      }
      const o = document.createElement('canvas');
      o.width = w;
      o.height = h;
      o.getContext('2d').putImageData(img, 0, 0);
      const m = s / n;
      return { sd: Math.sqrt(Math.max(0, s2 / n - m * m)), png: o.toDataURL('image/png') };
    } finally {
      buf?.destroy();
    }
  }
})();`;

function parseArgs(argv) {
  const args = { seconds: 15, maxSeconds: 120, expectResult: false };
  for (let i = 0; i < argv.length; i += 1) {
    const flag = argv[i];
    if (flag === '--help' || flag === '-h') {
      console.log(
        'Usage: node check.mjs --cdp-port <port> --url <url> --shot <png> [--seconds 15] [--max-seconds 120] [--expect-result]'
      );
      process.exit(0);
    }
    if (flag === '--expect-result') {
      args.expectResult = true;
      continue;
    }
    const val = argv[i + 1];
    if (flag === '--cdp-port') {
      args.cdpPort = Number(val);
      i += 1;
    } else if (flag === '--url') {
      args.url = val;
      i += 1;
    } else if (flag === '--seconds') {
      args.seconds = Number(val);
      i += 1;
    } else if (flag === '--max-seconds') {
      args.maxSeconds = Number(val);
      i += 1;
    } else if (flag === '--shot') {
      args.shot = val;
      i += 1;
    } else {
      throw new Error(`Unknown argument: ${flag}`);
    }
  }
  if (!args.cdpPort || !args.url || !args.shot) {
    throw new Error('Required arguments: --cdp-port, --url, --shot');
  }
  return args;
}

// Console messages that are not engine or driver failures. Godot prints warnings
// (and the "at:" line under each one) through console.error, and a headless page
// cannot get pointer lock, media or MIDI permissions.
const WARNING_RE = /^(WARNING:|USER WARNING:|SHADER WARNING:)/;
const ENV_RE =
  /(status of 404|WrongDocumentError|NotAllowedError|Error getting user media|pointer lock|^Canvas not read:)/;
// CDP calls that time out while the page's main thread is busy (translating
// shaders). A demo that never draws still fails on frames == 0.
const STALL_RE = /^(Failed to read window\.__sweep|Screenshot failed): CDP .* timed out/;
// The engine loader logs each uncaptured GPU error too; those are counted as GPU errors.
const GPU_LOG_RE = /^WebGPU error: /;
// Only a warning for the engine, which says it when a page asked for Forward+
// and the adapter has too few textures per stage. The wrong renderer ran.
const FALLBACK_RE = /Defaulting to Mobile renderer/;
const ENGINE_ERROR_RE = /^ERROR:/;
const RESULT_RE = / check: (passed|FAILED)/;
const FAILED_LINE_RE = /^FAILED:/;
// Checks, or parts of one, that a check project left out. They are no failures.
const SKIPPED_LINE_RE = /^skipped( part)?:/;

function classify(messages, downgradeBefore = 0) {
  const out = { errors: [], warnings: [], env: [], gpu: [] };
  let prev = null;
  for (let i = 0; i < messages.length; i++) {
    const text = messages[i];
    let kind;
    if (/^\s*at: /.test(text) && prev) {
      kind = prev; // location line of the previous message
    } else if (GPU_LOG_RE.test(text)) {
      kind = 'gpu';
    } else if (FALLBACK_RE.test(text)) {
      kind = 'errors';
    } else if (WARNING_RE.test(text) || (i < downgradeBefore && ENGINE_ERROR_RE.test(text))) {
      kind = 'warnings';
    } else if (ENV_RE.test(text) || STALL_RE.test(text)) {
      kind = 'env';
    } else {
      kind = 'errors';
    }
    if (!/^\s*at: /.test(text)) out[kind].push(text);
    prev = kind;
  }
  return out;
}

function evaluateErrors({
  gpuErrors = [],
  jsErrors = [],
  uncaughtErrors = [],
  expectResult = false,
  resultLine = null,
  resultErrorIdx = 0,
  failedLines = [],
  skippedLines = [],
}) {
  const match = expectResult && resultLine ? RESULT_RE.exec(resultLine) : null;
  const passed = Boolean(match && match[1] === 'passed');
  const failed = Boolean(match && match[1] === 'FAILED');
  const missing = Boolean(expectResult && !match);

  // Check projects may trigger engine ERROR: lines on purpose while testing
  // invalid calls; only downgrade those before a passed line, never uncaught JS
  // exceptions or uncaptured WebGPU errors.
  const js = classify(jsErrors, passed ? resultErrorIdx : 0);
  const uncaught = classify(uncaughtErrors, 0);
  const gpuFromLogs = [...js.gpu, ...uncaught.gpu];
  // Without the device hook (for example a device created before the init
  // script), the driver's own log is the only record of GPU errors.
  const gpuCount = gpuErrors.length || gpuFromLogs.length;
  const gpuShown = gpuErrors.length ? gpuErrors : gpuFromLogs;

  const checkHead = failed
    ? [resultLine, ...failedLines]
    : missing
      ? ['No result line from the check project']
      : [];
  const checkSet = new Set(checkHead);
  const otherErrors = [...js.errors, ...uncaught.errors].filter((m) => !checkSet.has(m));
  const envErrors = [...js.env, ...uncaught.env];
  const warnings = [...js.warnings, ...uncaught.warnings];

  const firstErrors = [
    ...checkHead,
    ...gpuShown.map((m) => `[gpu] ${m}`),
    ...otherErrors.map((m) => `[js] ${m}`),
    ...envErrors.map((m) => `[env] ${m}`),
    ...warnings.map((m) => `[warn] ${m}`),
  ].slice(0, 5);

  return {
    gpu_errors: gpuCount,
    js_errors: (failed || missing ? 1 : 0) + otherErrors.length,
    env_errors: envErrors.length,
    warnings: warnings.length,
    first_errors: firstErrors,
    result: expectResult ? resultLine : null,
    skipped_checks: expectResult ? skippedLines : [],
  };
}

// A leak: some type's live count grew by LEAK_MIN or more over the sampled
// half of the run and went up on most samples (a cache filling up once stops).
const LEAK_MIN = 100;
function findLeak(samples) {
  if (samples.length < 3) return null;
  const first = samples[0], last = samples[samples.length - 1];
  for (const type of Object.keys(last.live)) {
    const growth = (last.live[type] ?? 0) - (first.live[type] ?? 0);
    if (growth < LEAK_MIN) continue;
    let ups = 0;
    for (let i = 1; i < samples.length; i++) {
      if ((samples[i].live[type] ?? 0) > (samples[i - 1].live[type] ?? 0)) ups++;
    }
    if (ups * 4 >= (samples.length - 1) * 3) {
      const secs = Math.max(1, (last.t - first.t) / 1000);
      return `GPU ${type} leak: ${growth} more live (created, never destroy()ed) in ${secs.toFixed(0)} s, ${last.live[type]} live`;
    }
  }
  return null;
}

function sleep(ms) {
  return new Promise((resolve) => setTimeout(resolve, ms));
}

function formatRemoteArg(arg) {
  if (!arg) return '';
  if (arg.value !== undefined) return String(arg.value);
  if (arg.description) return String(arg.description);
  return String(arg.type || '');
}

function connectCdp(wsUrl, timeoutMs = 15000) {
  return new Promise((resolve, reject) => {
    const ws = new WebSocket(wsUrl);
    let nextId = 1;
    const pending = new Map();
    const listeners = new Map();
    let settled = false;

    const timer = setTimeout(() => {
      if (!settled) {
        settled = true;
        try {
          ws.close();
        } catch {}
        reject(new Error(`CDP WebSocket connect timed out after ${timeoutMs}ms`));
      }
    }, timeoutMs);

    ws.addEventListener('open', () => {
      clearTimeout(timer);
      settled = true;
      resolve({
        on(method, fn) {
          if (!listeners.has(method)) listeners.set(method, []);
          listeners.get(method).push(fn);
        },
        send(method, params = {}, cmdTimeoutMs = 15000) {
          const id = nextId++;
          return new Promise((res, rej) => {
            const cmdTimer = setTimeout(() => {
              pending.delete(id);
              rej(new Error(`CDP ${method} timed out after ${cmdTimeoutMs}ms`));
            }, cmdTimeoutMs);
            pending.set(id, {
              resolve(val) {
                clearTimeout(cmdTimer);
                res(val);
              },
              reject(err) {
                clearTimeout(cmdTimer);
                rej(err);
              },
            });
            ws.send(JSON.stringify({ id, method, params }));
          });
        },
        close() {
          for (const [, p] of pending) {
            p.reject(new Error('CDP socket closed'));
          }
          pending.clear();
          try {
            ws.close();
          } catch {}
        },
      });
    });

    ws.addEventListener('message', (event) => {
      let msg;
      try {
        msg = JSON.parse(typeof event.data === 'string' ? event.data : String(event.data));
      } catch {
        return;
      }
      if (msg.id && pending.has(msg.id)) {
        const entry = pending.get(msg.id);
        pending.delete(msg.id);
        if (msg.error) {
          entry.reject(new Error(msg.error.message || JSON.stringify(msg.error)));
        } else {
          entry.resolve(msg.result || {});
        }
      } else if (msg.method && listeners.has(msg.method)) {
        for (const fn of listeners.get(msg.method)) {
          try {
            fn(msg.params || {});
          } catch {}
        }
      }
    });

    ws.addEventListener('error', (err) => {
      if (!settled) {
        clearTimeout(timer);
        settled = true;
        reject(new Error(`CDP WebSocket error: ${err.message || 'connection failed'}`));
      }
    });

    ws.addEventListener('close', () => {
      for (const [, p] of pending) {
        p.reject(new Error('CDP socket closed'));
      }
      pending.clear();
    });
  });
}

async function main() {
  const args = parseArgs(process.argv.slice(2));
  const base = `http://127.0.0.1:${args.cdpPort}`;

  // Open a blank tab first so addScriptToEvaluateOnNewDocument runs BEFORE the demo loads.
  const newRes = await fetch(`${base}/json/new?about:blank`, { method: 'PUT' });
  if (!newRes.ok) {
    throw new Error(`Failed to open CDP tab: HTTP ${newRes.status}`);
  }
  const target = await newRes.json();
  if (!target.webSocketDebuggerUrl) {
    throw new Error('CDP target missing webSocketDebuggerUrl');
  }

  const jsErrors = [];
  const uncaughtErrors = [];
  const failedLines = [];
  const skippedLines = [];
  let resultLine = null;
  let resultAt = null;
  let resultErrorIdx = 0;
  let cdp = null;
  let shotWritten = null;
  let canvasSource = null;
  let sweep = { gpu: [], frames: 0, firstFrame: null };

  try {
    cdp = await connectCdp(target.webSocketDebuggerUrl);

    cdp.on('Runtime.consoleAPICalled', (params) => {
      const text = (params.args || []).map(formatRemoteArg).join(' ').trim();
      if (!text) return;
      if (args.expectResult) {
        if (resultLine === null && RESULT_RE.test(text)) {
          resultLine = text.slice(0, 300);
          resultAt = Date.now();
          resultErrorIdx = jsErrors.length;
        } else if (FAILED_LINE_RE.test(text)) {
          failedLines.push(text.slice(0, 300));
        } else if (SKIPPED_LINE_RE.test(text)) {
          skippedLines.push(text.slice(0, 300));
        }
      }
      if (params.type === 'error' || params.type === 'assert') {
        jsErrors.push(text.slice(0, 300));
      }
    });

    cdp.on('Runtime.exceptionThrown', (params) => {
      const details = params.exceptionDetails || {};
      const text =
        (details.exception && details.exception.description) ||
        details.text ||
        'Uncaught exception';
      uncaughtErrors.push(String(text).slice(0, 300));
    });

    cdp.on('Log.entryAdded', (params) => {
      const entry = params.entry || {};
      if (entry.level === 'error' && entry.text) {
        jsErrors.push(String(entry.text).slice(0, 300));
      }
    });

    await cdp.send('Page.enable');
    await cdp.send('Runtime.enable');
    await cdp.send('Log.enable');
    const init = process.env.SWEEP_MIN_TEXTURE_LIMIT === '1' ? 'window.__sweepMinTextureLimit = true;\n' + INIT_SCRIPT : INIT_SCRIPT;
    await cdp.send('Page.addScriptToEvaluateOnNewDocument', { source: init });
    await cdp.send('Page.navigate', { url: args.url });

    // Run for --seconds after the first frame. A page that is still loading or
    // translating shaders (main thread busy, so CDP calls time out) or waiting
    // for pipelines gets up to --max-seconds in total before it counts as stuck.
    // With --expect-result, stop shortly after the result line arrives instead
    // of waiting --seconds, or fail after --max-seconds + --seconds.
    const deadline = Date.now() + (args.expectResult
      ? args.maxSeconds + args.seconds
      : Math.max(args.seconds, args.maxSeconds)) * 1000;
    let firstFrameAt = null;
    let lastError = null;
    const liveSamples = [];
    let graceDone = false;
    if (!args.expectResult) {
      await sleep(Math.min(args.seconds, 5) * 1000);
    }
    for (;;) {
      if (args.expectResult && resultAt !== null && !graceDone) {
        // Leave a short moment after the result line so late GPU errors land.
        const wait = resultAt + 1000 - Date.now();
        if (wait > 0) await sleep(wait);
        graceDone = true;
      }
      const now = Date.now();
      try {
        const evalTimeout = args.expectResult && graceDone
          ? 15000
          : Math.max(1000, Math.min(15000, deadline - now));
        const evalRes = await cdp.send(
          'Runtime.evaluate',
          { expression: 'window.__sweep', returnByValue: true },
          evalTimeout
        );
        if (evalRes.result && evalRes.result.value && typeof evalRes.result.value === 'object') {
          sweep = evalRes.result.value;
        }
        lastError = null;
      } catch (err) {
        lastError = `Failed to read window.__sweep: ${err.message}`;
      }
      if (firstFrameAt === null && sweep.frames > 0) firstFrameAt = Date.now();
      // Live object counts from the second half of the run on: loading is over.
      if (firstFrameAt !== null && Date.now() - firstFrameAt >= (args.seconds * 1000) / 2) {
        liveSamples.push({ t: Date.now(), live: { ...(sweep.live || {}) } });
      }
      if (args.expectResult) {
        if (graceDone || (resultAt === null && Date.now() >= deadline)) break;
        if (resultAt !== null) continue;
      } else {
        const ran = firstFrameAt !== null && Date.now() >= firstFrameAt + args.seconds * 1000;
        if (ran || Date.now() >= deadline) break;
      }
      await sleep(1000);
    }
    if (lastError) jsErrors.push(lastError.slice(0, 300));
    const leak = findLeak(liveSamples);
    if (leak) jsErrors.push(leak);

    // The canvas image read in the page (see INIT_SCRIPT) is the screenshot.
    // A canvas of one color counts as an error: nothing was drawn.
    //
    // Keep the old total polling budget (6 x 10 x 400 ms), but let a
    // slow readback use it without issuing a second request over the first.
    // Retry a completed blank/error sample on another present.
    let canvas = null;
    try {
      let polls = args.expectResult ? 5 : 60;
      const maxAttempts = args.expectResult ? 1 : 6;
      for (let attempt = 0; attempt < maxAttempts && polls > 0; attempt++) {
        await cdp.send(
          'Runtime.evaluate',
          { expression: 'window.__sweep.canvas = null; window.__sweep.grabWanted = true' },
          15000
        );
        let got = null;
        // Reading the texture back can take seconds on a software driver.
        while (polls > 0 && !got) {
          polls--;
          await sleep(400);
          const res = await cdp.send(
            'Runtime.evaluate',
            { expression: 'window.__sweep.canvas || (window.__sweep.frames === 1 ? window.__sweep.backup.first : null)',
              returnByValue: true },
            15000
          );
          got = res.result ? res.result.value : null;
        }
        if (!got) break;
        if (got.error) {
          if (!canvas) canvas = got;
          continue;
        }
        if (!canvas || !canvas.png || got.sd > canvas.sd) canvas = got;
        if (args.expectResult || got.sd >= 0.5) break;
      }
    } catch (err) {
      // Preserve a completed blank frame: an earlier image must not mask it.
    }
    if (!canvas || !canvas.png) {
      // Not an engine error: say why the canvas could not be read.
      let why = canvas && canvas.error ? canvas.error : 'no canvas image';
      try {
        const st = await cdp.send(
          'Runtime.evaluate',
          { expression: `(() => {
            const s = window.__sweep;
            const image = s.canvas?.png ? s.canvas :
              [s.backup.warm, s.backup.first].find(i => i?.png && (${Boolean(args.expectResult)} || i.sd >= 0.5));
            return { grabs: s.grabId || 0, wanted: !!s.grabWanted, image };
          })()`, returnByValue: true },
          15000
        );
        const { image, grabs, wanted } = st.result?.value || {};
        if (image) {
          canvas = image;
          why += '; using ' + image.source + ' present';
        }
        why += ' ' + JSON.stringify({ grabs, wanted });
      } catch (err) {
        why += ` (${err.message})`;
      }
      if (!args.expectResult || !canvas || !canvas.png) {
        jsErrors.push(`Canvas not read: ${why}`.slice(0, 300));
      }
    }
    if (canvas && canvas.png) {
      fs.mkdirSync(path.dirname(args.shot), { recursive: true });
      fs.writeFileSync(args.shot, Buffer.from(canvas.png.split(',')[1], 'base64'));
      shotWritten = args.shot;
      canvasSource = canvas.source;
      if (!args.expectResult && canvas.sd < 0.5) {
        jsErrors.push(`Canvas is blank (one color) after the run (sd=${canvas.sd.toFixed(2)})`);
      }
    }

    if (!shotWritten) try {
      const shotRes = await cdp.send('Page.captureScreenshot', { format: 'png' }, 30000);
      if (shotRes.data) {
        fs.mkdirSync(path.dirname(args.shot), { recursive: true });
        fs.writeFileSync(args.shot, Buffer.from(shotRes.data, 'base64'));
        shotWritten = args.shot;
      }
    } catch (err) {
      jsErrors.push(`Screenshot failed: ${err.message}`.slice(0, 300));
    }
  } finally {
    if (cdp) cdp.close();
    if (target.id) {
      await fetch(`${base}/json/close/${target.id}`).catch(() => {});
    }
  }

  const gpuErrors = Array.isArray(sweep.gpu) ? sweep.gpu.map((m) => String(m).slice(0, 300)) : [];
  const verdict = evaluateErrors({
    gpuErrors,
    jsErrors,
    uncaughtErrors,
    expectResult: args.expectResult,
    resultLine,
    resultErrorIdx,
    failedLines,
    skippedLines,
  });

  const output = {
    first_frame_ms: typeof sweep.firstFrame === 'number' ? Math.round(sweep.firstFrame) : null,
    stable_frames: sweep.stableFrames || 0,
    frames: typeof sweep.frames === 'number' ? sweep.frames : 0,
    gpu_errors: verdict.gpu_errors,
    js_errors: verdict.js_errors,
    env_errors: verdict.env_errors,
    warnings: verdict.warnings,
    first_errors: verdict.first_errors,
    result: verdict.result,
    skipped_checks: verdict.skipped_checks,
    shot: shotWritten,
    shot_source: shotWritten ? (canvasSource || 'compositor') : null,
    gpu_live: sweep.live || null,
  };
  process.stdout.write(`${JSON.stringify(output)}\n`);
}

main().catch((err) => {
  process.stderr.write(`${err && err.stack ? err.stack : String(err)}\n`);
  process.exit(1);
});
