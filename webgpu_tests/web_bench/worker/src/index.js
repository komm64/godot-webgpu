// Cloudflare Worker for the Godot web bench (webgpu_tests/web_bench/SPEC.md, section 3).
// Plain JS, no dependencies. Aggregation is a pure function so the D1 path and the
// tests in test/ share the same code.

const MAX_BODY = 64 * 1024;
const UA_MAX = 512;
const LOG_LINE_MAX = 500;
const LOG_MAX = 50;
const RUN_MAX = 100;
const GPU_KEY_MAX = 120;
const SHARE_D_MAX = 60;
const SHARE_B_MAX = 40;
const ADMIN_LIMIT_MAX = 200;
const STATS_CACHE_SECONDS = 300;

const INSERT_COLUMNS = [
  "id", "ts", "build", "complete", "consent_version", "ua", "browser", "os",
  "gpu_key", "adapter_json", "webgpu_score", "webgl_score", "ratio",
  "runs_json", "logs_json", "env_json",
];

export default {
  async fetch(request, env) {
    const url = new URL(request.url);
    const path = url.pathname.replace(/\/+$/, "") || "/";
    const method = request.method.toUpperCase();
    const cors = corsHeaders(env, request);

    if (method === "OPTIONS") return preflight(env, request);

    try {
      if (path === "/report") {
        if (method !== "POST") return json({ ok: false, error: "method not allowed" }, 405, cors);
        return await handleReport(request, env, cors);
      }
      if (path === "/stats") {
        if (method !== "GET") return json({ ok: false, error: "method not allowed" }, 405, cors);
        return await handleStats(env, cors);
      }
      if (path === "/s") {
        if (method !== "GET") return json({ ok: false, error: "method not allowed" }, 405, cors);
        return handleShare(url, env, cors);
      }
      if (path === "/admin/reports") {
        if (method !== "GET") return json({ ok: false, error: "method not allowed" }, 405, cors);
        return await handleAdmin(url, env, cors);
      }
    } catch {
      return json({ ok: false, error: "internal error" }, 500, cors);
    }
    return json({ ok: false, error: "not found" }, 404, cors);
  },
};

// --- report intake -------------------------------------------------------

async function handleReport(request, env, cors) {
  let text;
  try {
    text = await request.text();
  } catch {
    return json({ ok: false, error: "unreadable body" }, 400, cors);
  }
  if (new TextEncoder().encode(text).length > MAX_BODY) {
    return json({ ok: false, error: "body too large", limit: MAX_BODY }, 400, cors);
  }

  let body;
  try {
    body = JSON.parse(text);
  } catch {
    return json({ ok: false, error: "invalid json" }, 400, cors);
  }
  if (!isObject(body)) return json({ ok: false, error: "invalid json" }, 400, cors);
  // v2 is WebGPU only; v1 (WebGPU vs WebGL2) is still accepted.
  if (body.v !== 1 && body.v !== 2) {
    return json({ ok: false, error: "unsupported version" }, 400, cors);
  }

  const bad = invalidFields(body);
  if (bad.length) {
    return json({ ok: false, error: "missing or invalid fields", fields: bad }, 400, cors);
  }

  const id = body.id.slice(0, 64);
  const { browser, os } = parseUA(body.ua);
  const logs = cappedLogs(body.logs);
  const runs = body.runs.slice(0, RUN_MAX);

  const row = {
    id,
    ts: Date.now(),
    build: capStr(body.build, 64),
    complete: body.complete === true ? 1 : 0,
    consent_version: Number.isFinite(body.consent_version) ? Math.trunc(body.consent_version) : 0,
    ua: capStr(body.ua, UA_MAX),
    browser,
    os,
    gpu_key: gpuKey(body),
    adapter_json: JSON.stringify(body.webgpu),
    webgpu_score: toScore(body.scores.webgpu),
    webgl_score: toScore(body.scores.webgl),
    ratio: toNumber(body.scores.ratio),
    runs_json: JSON.stringify(runs),
    logs_json: JSON.stringify(logs),
    env_json: JSON.stringify(body.env),
  };

  try {
    await env.DB.prepare(
      `INSERT INTO reports (${INSERT_COLUMNS.join(", ")}) VALUES (${INSERT_COLUMNS.map(() => "?").join(", ")})`
    ).bind(...INSERT_COLUMNS.map((column) => row[column])).run();
  } catch {
    return json({ ok: false, error: "storage failed" }, 500, cors);
  }

  return json({ ok: true, id }, 200, cors);
}

function invalidFields(body) {
  const bad = [];
  if (typeof body.id !== "string" || body.id.length === 0) bad.push("id");
  if (typeof body.build !== "string") bad.push("build");
  if (typeof body.complete !== "boolean") bad.push("complete");
  if (!Number.isFinite(body.consent_version)) bad.push("consent_version");
  if (typeof body.ua !== "string") bad.push("ua");
  const required = body.v === 1 ? ["env", "webgpu", "webgl", "scores"] : ["env", "webgpu", "scores"];
  for (const key of required) {
    if (!isObject(body[key])) bad.push(key);
  }
  if (!Array.isArray(body.runs)) bad.push("runs");
  if (!Array.isArray(body.logs)) bad.push("logs");
  return bad;
}

function cappedLogs(logs) {
  return logs.slice(0, LOG_MAX).map((line) => ({
    driver: capStr(line && line.driver, 32),
    scene: capStr(line && line.scene, 32),
    level: capStr(line && line.level, 16),
    msg: capStr(line && line.msg, LOG_LINE_MAX),
  }));
}

// Normalized device name used to group stats.
export function gpuKey(report) {
  const adapter = isObject(report.webgpu?.adapter) ? report.webgpu.adapter : {};
  const pick = (value) => (typeof value === "string" ? value.trim() : "");
  const description = pick(adapter.description);
  const vendor = pick(adapter.vendor);
  const architecture = pick(adapter.architecture);
  const device = pick(adapter.device);
  let name = description || [vendor, architecture].filter(Boolean).join(" ") || device;
  if (!name && typeof report.webgl?.renderer === "string") name = report.webgl.renderer;
  return normalizeGpu(name);
}

export function normalizeGpu(name) {
  return String(name || "")
    .replace(/[®™©]/g, " ")
    .replace(/\((?:r|tm)\)/gi, " ")
    .toLowerCase()
    .replace(/\s+/g, " ")
    .trim()
    .slice(0, GPU_KEY_MAX);
}

// --- user agent ----------------------------------------------------------

export function parseUA(ua) {
  const value = String(ua || "");
  const grab = (re) => {
    const match = value.match(re);
    return match ? match[1] : "";
  };

  let browser = "Other";
  let major = "";

  if (/SamsungBrowser\//i.test(value)) {
    // Samsung Internet is reported as Other on purpose.
  } else if ((major = grab(/\bEdg(?:e|A|iOS)?\/(\d+)/)) !== "") {
    browser = "Edge";
  } else if (/\b(?:OPR|Opera)\//.test(value)) {
    // Opera is its own Chromium build; keep it out of the Chrome family.
  } else if ((major = grab(/\b(?:Firefox|FxiOS)\/(\d+)/)) !== "") {
    browser = "Firefox";
  } else if ((major = grab(/\b(?:Chrome|CriOS)\/(\d+)/)) !== "") {
    browser = "Chrome";
  } else if ((major = grab(/\bVersion\/(\d+)[^ ]* .*Safari\//)) !== "") {
    browser = "Safari";
  } else if (/\bSafari\//.test(value)) {
    browser = "Safari";
  }

  return { browser: major ? `${browser} ${major}` : browser, os: parseOS(value) };
}

export function parseOS(ua) {
  const value = String(ua || "");
  if (/Windows NT|Windows Phone/i.test(value)) return "Windows";
  if (/Android/i.test(value)) return "Android";
  if (/iPhone|iPad|iPod/i.test(value)) return "iOS";
  if (/CrOS/i.test(value)) return "ChromeOS";
  if (/Macintosh/i.test(value) && /Mobile\//.test(value)) return "iOS";
  if (/Mac OS X|Macintosh/i.test(value)) return "macOS";
  if (/Linux|X11/i.test(value)) return "Linux";
  return "Other";
}

// --- stats ---------------------------------------------------------------

// Pure: takes rows as stored in D1 (complete reports) and returns the /stats body.
// Only the WebGPU score is aggregated; the old webgl_score / ratio columns stay
// in the schema (nullable) but are ignored.
export function aggregate(rows) {
  const complete = (Array.isArray(rows) ? rows : []).filter((row) => Number(row.complete) === 1);
  const groups = new Map();
  const browsers = new Map();
  let webgpuFailures = 0;

  for (const row of complete) {
    const browser = browserFamily(row.browser);
    const gpu = String(row.gpu_key || "");

    let group = groups.get(browser + "\u0000" + gpu);
    if (!group) {
      group = { gpu, browser, count: 0, webgpu: [] };
      groups.set(browser + "\u0000" + gpu, group);
    }
    let summary = browsers.get(browser);
    if (!summary) {
      summary = { browser, count: 0, webgpu_failures: 0 };
      browsers.set(browser, summary);
    }

    group.count += 1;
    summary.count += 1;

    const webgpu = positiveNumber(row.webgpu_score);
    if (webgpu === null) {
      webgpuFailures += 1;
      summary.webgpu_failures += 1;
    } else {
      group.webgpu.push(webgpu);
    }
  }

  const groupList = [...groups.values()]
    .map((group) => ({
      gpu: group.gpu,
      browser: group.browser,
      count: group.count,
      webgpu: round(median(group.webgpu), 1),
    }))
    .sort((a, b) => b.count - a.count || compareStrings(a.gpu, b.gpu));

  const browserList = [...browsers.values()]
    .sort((a, b) => b.count - a.count || compareStrings(a.browser, b.browser));

  return {
    total: complete.length,
    failures: { webgpu: webgpuFailures },
    groups: groupList,
    browsers: browserList,
  };
}

async function handleStats(env, cors) {
  let rows;
  try {
    const result = await env.DB.prepare("SELECT complete, browser, gpu_key, webgpu_score FROM reports WHERE complete = 1").all();
    rows = result?.results || [];
  } catch {
    return json({ ok: false, error: "storage failed" }, 500, cors);
  }
  return json(aggregate(rows), 200, {
    ...cors,
    "Cache-Control": `public, max-age=${STATS_CACHE_SECONDS}`,
  });
}

function browserFamily(browser) {
  const value = String(browser || "").trim();
  return value ? value.split(/\s+/)[0] : "Other";
}

function median(values) {
  const sorted = values.slice().sort((a, b) => a - b);
  if (sorted.length === 0) return null;
  const middle = sorted.length >> 1;
  return sorted.length % 2 ? sorted[middle] : (sorted[middle - 1] + sorted[middle]) / 2;
}

function round(value, digits) {
  if (value === null) return null;
  const factor = 10 ** digits;
  return Math.round(value * factor) / factor;
}

function positiveNumber(value) {
  const number = Number(value);
  return Number.isFinite(number) && number > 0 ? number : null;
}

// --- share page ----------------------------------------------------------

function handleShare(url, env, cors) {
  return new Response(shareHtml(url, env), {
    status: 200,
    headers: { ...cors, "content-type": "text/html; charset=utf-8" },
  });
}

function shareHtml(url, env) {
  const site = siteUrl(env);
  // v2 (the current share URL) carries a single WebGPU score; v1 still has
  // the WebGPU vs WebGL2 pair.
  const version = url.searchParams.get("v") === "1" ? 1 : 2;
  const gpu = scoreParam(url.searchParams.get("g"));
  const gl = scoreParam(url.searchParams.get("l"));
  const device = capStr((url.searchParams.get("d") || "").trim(), SHARE_D_MAX);
  const browser = capStr((url.searchParams.get("b") || "").trim(), SHARE_B_MAX);
  const numeric = version === 1 ? gpu !== null && gl !== null : gpu !== null;

  let title = "Godot WebGPU benchmark";
  let description = "Results from the Godot WebGPU browser benchmark.";
  if (numeric && version === 1) {
    title = `WebGPU ${gpu} vs WebGL2 ${gl} — ${device || "a device"}`;
    description = `${device || "A device"}${browser ? ` (${browser})` : ""} in the Godot WebGPU vs WebGL2 browser benchmark.`;
  } else if (numeric) {
    title = `WebGPU ${gpu} — ${device || "a device"}`;
    description = `${device || "A device"}${browser ? ` (${browser})` : ""} in the Godot WebGPU browser benchmark.`;
  }

  return `<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>${escapeHtml(title)}</title>
<meta property="og:title" content="${escapeHtml(title)}">
<meta property="og:description" content="${escapeHtml(description)}">
<meta property="og:image" content="${escapeHtml(site + "og.png")}">
<meta property="og:type" content="website">
<meta name="twitter:card" content="summary_large_image">
<meta http-equiv="refresh" content="0; url=${escapeHtml(site)}">
</head>
<body>
<h1>${escapeHtml(title)}</h1>
<p>${escapeHtml(description)}</p>
<p><a href="${escapeHtml(site)}">Run the Godot WebGPU benchmark</a></p>
</body>
</html>`;
}

function scoreParam(value) {
  return typeof value === "string" && /^\d{1,9}$/.test(value) ? value : null;
}

function siteUrl(env) {
  const site = String(env.SITE_URL || "/");
  return site.endsWith("/") ? site : site + "/";
}

// --- admin ---------------------------------------------------------------

async function handleAdmin(url, env, cors) {
  const key = url.searchParams.get("key") || "";
  if (!env.ADMIN_KEY || !(await constantTimeEqual(key, env.ADMIN_KEY))) {
    return json({ ok: false, error: "forbidden" }, 403, cors);
  }

  const requested = Number(url.searchParams.get("limit"));
  const limit = Number.isFinite(requested) && requested > 0
    ? Math.min(Math.floor(requested), ADMIN_LIMIT_MAX)
    : 50;

  let rows;
  try {
    const result = await env.DB
      .prepare("SELECT * FROM reports ORDER BY ts DESC LIMIT ?")
      .bind(limit)
      .all();
    rows = result?.results || [];
  } catch {
    return json({ ok: false, error: "storage failed" }, 500, cors);
  }

  return json({ ok: true, count: rows.length, reports: rows }, 200, cors);
}

async function constantTimeEqual(a, b) {
  const encoder = new TextEncoder();
  const [left, right] = await Promise.all([
    crypto.subtle.digest("SHA-256", encoder.encode(String(a))),
    crypto.subtle.digest("SHA-256", encoder.encode(String(b))),
  ]);
  const x = new Uint8Array(left);
  const y = new Uint8Array(right);
  let difference = 0;
  for (let i = 0; i < x.length; i += 1) difference |= x[i] ^ y[i];
  return difference === 0;
}

// --- CORS ----------------------------------------------------------------

function corsHeaders(env, request) {
  const origin = request.headers.get("Origin");
  const allowed = String(env.ALLOWED_ORIGINS || "")
    .split(",")
    .map((value) => value.trim())
    .filter(Boolean);

  const headers = { Vary: "Origin" };
  if (origin && allowed.includes(origin)) {
    headers["Access-Control-Allow-Origin"] = origin;
    headers["Access-Control-Allow-Methods"] = "GET, POST, OPTIONS";
    headers["Access-Control-Allow-Headers"] = "Content-Type";
    headers["Access-Control-Max-Age"] = "300";
  }
  return headers;
}

function preflight(env, request) {
  const headers = corsHeaders(env, request);
  if (!headers["Access-Control-Allow-Origin"]) {
    return json({ ok: false, error: "origin not allowed" }, 403, { Vary: "Origin" });
  }
  return new Response(null, { status: 204, headers });
}

// --- helpers -------------------------------------------------------------

function json(data, status, headers) {
  return new Response(JSON.stringify(data), {
    status,
    headers: { "content-type": "application/json; charset=utf-8", ...headers },
  });
}

function isObject(value) {
  return value !== null && typeof value === "object" && !Array.isArray(value);
}

function capStr(value, max) {
  return typeof value === "string" ? value.slice(0, max) : "";
}

function toScore(value) {
  if (typeof value !== "number" || !Number.isFinite(value) || value < 0) return null;
  return Math.min(Math.round(value), 1e9);
}

function toNumber(value) {
  return typeof value === "number" && Number.isFinite(value) ? value : null;
}

function compareStrings(a, b) {
  if (a === b) return 0;
  return a < b ? -1 : 1;
}

function escapeHtml(value) {
  return String(value).replace(/[&<>"']/g, (character) => ({
    "&": "&amp;",
    "<": "&lt;",
    ">": "&gt;",
    '"': "&quot;",
    "'": "&#39;",
  }[character]));
}
