// Orchestration and DOM for the web bench. planRuns is pure and unit-tested.

import { REPORT_URL, SHARE_URL } from "./config.js";
import { SCENES, DRIVERS, sceneScore, summarize } from "./score.js";
import { shareText, shareUrl, intentUrls } from "./share.js";
import { buildReport, sendReport, beaconReport } from "./report.js";

const MOCK = typeof location !== "undefined" && new URLSearchParams(location.search).get("mock") === "1";

const READY_TIMEOUT_MS = 60_000;
// A cold shader compile can block the page for many seconds without a beat.
const IDLE_TIMEOUT_MS = 60_000;
const MAX_LOGS = 50;
const MAX_LOG_CHARS = 500;

/**
 * The run plan depends only on WebGPU availability: for each scene run WebGPU
 * then WebGL2. When there is no adapter the WebGPU entries are marked
 * unsupported and skipped. The consent choice is never an input.
 */
export function planRuns(gpuAvailable) {
  const plan = [];
  for (const scene of SCENES) {
    for (const driver of DRIVERS) {
      const skip = driver === "webgpu" && !gpuAvailable;
      plan.push({ scene, driver, skip, status: skip ? "unsupported" : "pending" });
    }
  }
  return plan;
}

const state = {
  consent: false,
  started: false,
  complete: false,
  sent: false,
  id: "",
  ua: "",
  caps: null,
  runs: [],
  logs: [],
  scores: null,
};

let dom = null;

// ---------------------------------------------------------------------------
// Capability detection

function emptyCaps() {
  return {
    gpuAvailable: false,
    adapter: { vendor: "", architecture: "", device: "", description: "" },
    limits: {},
    features: [],
    webgl: { renderer: "", vendor: "" },
    env: { dpr: 0, screen: [0, 0], cores: 0, memory_gb: 0, lang: "" },
  };
}

function detectWebGL() {
  const out = { renderer: "", vendor: "" };
  try {
    const canvas = document.createElement("canvas");
    const gl = canvas.getContext("webgl2");
    if (gl) {
      const ext = gl.getExtension("WEBGL_debug_renderer_info");
      out.renderer =
        (ext ? gl.getParameter(ext.UNMASKED_RENDERER_WEBGL) : gl.getParameter(gl.RENDERER)) || "";
      out.vendor =
        (ext ? gl.getParameter(ext.UNMASKED_VENDOR_WEBGL) : gl.getParameter(gl.VENDOR)) || "";
      const lose = gl.getExtension("WEBGL_lose_context");
      if (lose) lose.loseContext();
    }
  } catch (error) {
    // No WebGL2: the WebGL2 runs will fail on their own.
  }
  return out;
}

async function detectCapabilities() {
  const caps = emptyCaps();
  caps.webgl = detectWebGL();
  caps.env = {
    dpr: window.devicePixelRatio || 1,
    screen: [screen.width || 0, screen.height || 0],
    cores: navigator.hardwareConcurrency || 0,
    memory_gb: navigator.deviceMemory || 0,
    lang: navigator.language || "",
  };

  if (navigator.gpu && typeof navigator.gpu.requestAdapter === "function") {
    try {
      const adapter = await navigator.gpu.requestAdapter({ powerPreference: "high-performance" });
      if (adapter) {
        caps.gpuAvailable = true;
        const info = adapter.info || {};
        caps.adapter = {
          vendor: info.vendor || "",
          architecture: info.architecture || "",
          device: info.device || "",
          description: info.description || "",
        };
        const limits = adapter.limits || {};
        caps.limits = {};
        for (const key of [
          "maxTextureDimension2D",
          "maxStorageBufferBindingSize",
          "maxComputeWorkgroupStorageSize",
          "maxBindGroups",
        ]) {
          if (typeof limits[key] === "number") caps.limits[key] = limits[key];
        }
        caps.features = adapter.features ? Array.from(adapter.features) : [];
      }
    } catch (error) {
      caps.gpuError = String((error && error.message) || error);
    }
  }
  return caps;
}

/** Short GPU name: adapter description, else vendor + architecture, else WebGL renderer. */
function deviceName(caps) {
  if (!caps) return "";
  const adapter = caps.adapter || {};
  const fromAdapter = [adapter.description, [adapter.vendor, adapter.architecture].filter(Boolean).join(" ")]
    .map((value) => String(value || "").replace(/\s+/g, " ").trim())
    .find(Boolean);
  if (fromAdapter) return fromAdapter;
  return String((caps.webgl && caps.webgl.renderer) || "").replace(/\s+/g, " ").trim();
}

function browserName(ua) {
  const value = String(ua || "");
  let match = value.match(/Edg(?:e|A)?\/(\d+)/);
  if (match) return `Edge ${match[1]}`;
  match = value.match(/OPR\/(\d+)/);
  if (match) return `Opera ${match[1]}`;
  match = value.match(/Firefox\/(\d+)/);
  if (match) return `Firefox ${match[1]}`;
  match = value.match(/Chrome\/(\d+)/);
  if (match) return `Chrome ${match[1]}`;
  match = value.match(/Version\/(\d+)[\d.]*\s.*Safari/);
  if (match) return `Safari ${match[1]}`;
  return "Other";
}

function osName(ua) {
  const value = String(ua || "");
  if (/Windows NT 10/.test(value)) return "Windows";
  if (/Windows/.test(value)) return "Windows";
  if (/Android/.test(value)) return "Android";
  if (/iPhone|iPad|iPod/.test(value)) return "iOS";
  if (/Mac OS X/.test(value)) return "macOS";
  if (/CrOS/.test(value)) return "ChromeOS";
  if (/Linux/.test(value)) return "Linux";
  return "Other";
}

// ---------------------------------------------------------------------------
// Running one iframe

function makeRun(item) {
  return {
    scene: item.scene,
    driver: item.driver,
    status: "hang",
    boot_ms: 0,
    prep_ms: 0,
    score_n: 0,
    scene_score: 0,
    steps: [],
    engine: { adapter: "", api: "" },
  };
}

function addLog(item, level, msg) {
  if (state.logs.length >= MAX_LOGS) return;
  state.logs.push({
    driver: item.driver,
    scene: item.scene,
    level: level === "warn" ? "warn" : "error",
    msg: String(msg ?? "").slice(0, MAX_LOG_CHARS),
  });
}

function runOne(item, index, total) {
  const result = makeRun(item);
  setHud(index, total, item);
  if (item.skip) {
    result.status = "unsupported";
    return Promise.resolve(result);
  }

  return new Promise((resolve) => {
    const stage = dom.stage;
    stage.replaceChildren();

    const iframe = document.createElement("iframe");
    iframe.className = "runner";
    iframe.title = `${item.driver} ${item.scene}`;
    iframe.src =
      `runner.html?driver=${encodeURIComponent(item.driver)}&scene=${encodeURIComponent(item.scene)}` +
      (MOCK ? "&mock=1" : "");

    const startedAt = performance.now();
    let ready = false;
    let settled = false;
    let idleTimer = null;

    const bootTimer = setTimeout(() => finish("hang"), READY_TIMEOUT_MS);

    function finish(status) {
      if (settled) return;
      settled = true;
      clearTimeout(bootTimer);
      if (idleTimer) clearTimeout(idleTimer);
      window.removeEventListener("message", onMessage);
      result.status = status;
      if (!result.boot_ms) {
        result.boot_ms = Math.max(0, Math.round(performance.now() - startedAt));
      }
      iframe.remove();
      resolve(result);
    }

    function alive() {
      if (!ready) return;
      if (idleTimer) clearTimeout(idleTimer);
      idleTimer = setTimeout(() => finish("hang"), IDLE_TIMEOUT_MS);
    }

    function onMessage(event) {
      if (event.source !== iframe.contentWindow) return;
      const msg = event.data;
      if (!msg || msg.wgb !== 1) return;
      if (msg.scene && msg.scene !== item.scene) return;

      alive();

      switch (msg.ev) {
        case "ready":
          ready = true;
          result.boot_ms = Math.max(0, Math.round(performance.now() - startedAt));
          result.engine = { adapter: msg.adapter || "", api: msg.api || "" };
          alive();
          break;
        case "step": {
          const step = { n: msg.n, ms: msg.ms, good: Boolean(msg.good) };
          result.steps.push(step);
          const fps = msg.ms > 0 ? 1000 / msg.ms : 0;
          setHudLive(`n ${step.n} · ${fps.toFixed(1)} fps`);
          break;
        }
        case "prep":
          result.prep_ms = Math.max(0, Math.round(Number(msg.ms) || 0));
          break;
        case "beat":
          break;
        case "done":
          result.score_n = Number(msg.score_n) || 0;
          if (Array.isArray(msg.steps)) {
            result.steps = msg.steps.map((step) => ({
              n: Number(step.n) || 0,
              ms: Number(step.ms) || 0,
              good: Boolean(step.good),
            }));
          }
          finish("ok");
          break;
        case "error":
          addLog(item, "error", msg.msg || "engine error");
          finish("crash");
          break;
        case "log":
          addLog(item, msg.level, msg.msg);
          break;
        default:
          break;
      }
    }

    window.addEventListener("message", onMessage);
    stage.append(iframe);
  });
}

// ---------------------------------------------------------------------------
// HUD / layout

function setHud(index, total, item) {
  if (!dom) return;
  const label = `${index + 1}/${total} · ${driverLabel(item.driver)} · ${item.scene}`;
  dom.hudTitle.textContent = item.skip ? `${label} — skipped (no WebGPU)` : label;
  dom.hudLive.textContent = item.skip ? "" : "starting…";
  dom.hudFill.style.width = `${Math.round((index / total) * 100)}%`;
}

function setHudLive(text) {
  if (dom) dom.hudLive.textContent = text;
}

function driverLabel(driver) {
  return driver === "webgl2" ? "WebGL2" : "WebGPU";
}

function show(element) {
  element.hidden = false;
}

function hide(element) {
  element.hidden = true;
}

// ---------------------------------------------------------------------------
// Main flow

async function runAll() {
  hide(dom.landing);
  show(dom.running);
  state.ua = navigator.userAgent || "";
  state.id = newId();

  setHud(0, 1, { driver: "webgpu", scene: "detecting", skip: false });
  dom.hudTitle.textContent = "Checking WebGPU…";
  dom.hudLive.textContent = "";

  state.caps = await detectCapabilities();

  const plan = planRuns(state.caps.gpuAvailable);
  for (let index = 0; index < plan.length; index++) {
    const item = plan[index];
    const run = await runOne(item, index, plan.length);
    run.scene_score = run.status === "ok" ? sceneScore(run.scene, run.score_n) : 0;
    state.runs.push(run);
    dom.hudFill.style.width = `${Math.round(((index + 1) / plan.length) * 100)}%`;
  }

  state.complete = true;
  state.scores = summarize(state.runs);
  showResults();
}

function newId() {
  try {
    if (typeof crypto !== "undefined" && typeof crypto.randomUUID === "function") {
      return crypto.randomUUID();
    }
  } catch (error) {
    // Fall through to random hex.
  }
  const bytes = new Uint8Array(16);
  if (typeof crypto !== "undefined" && typeof crypto.getRandomValues === "function") {
    crypto.getRandomValues(bytes);
  } else {
    for (let i = 0; i < bytes.length; i++) bytes[i] = Math.floor(Math.random() * 256);
  }
  return Array.from(bytes, (byte) => byte.toString(16).padStart(2, "0")).join("");
}

function currentReport(complete) {
  const caps = state.caps || emptyCaps();
  return buildReport({
    id: state.id,
    complete,
    ua: state.ua,
    env: caps.env,
    webgpu: {
      available: caps.gpuAvailable,
      adapter: caps.adapter,
      limits: caps.limits,
      features: caps.features,
    },
    webgl: caps.webgl,
    runs: state.runs,
    scores: state.scores
      ? {
          webgpu: state.scores.webgpu.score,
          webgl: state.scores.webgl.score,
          ratio: state.scores.ratio,
        }
      : { webgpu: 0, webgl: 0, ratio: null },
    logs: state.logs,
  });
}

async function sendReportNow() {
  if (state.sent) return;
  state.sent = true;
  dom.sendStatus.textContent = "Sending results…";
  try {
    await sendReport(REPORT_URL, currentReport(true));
    dom.sendStatus.textContent = "Sent, thank you. ";
    const link = document.createElement("a");
    link.href = `${SHARE_URL}/stats`;
    link.textContent = "See the stats";
    dom.sendStatus.append(link, ".");
  } catch (error) {
    dom.sendStatus.textContent = "Could not send the results.";
  }
}

function showResults() {
  hide(dom.running);
  show(dom.results);

  const scores = state.scores;
  const caps = state.caps;
  const gpu = scores.webgpu.score;
  const gl = scores.webgl.score;

  dom.scoreGpu.textContent = String(gpu);
  dom.scoreGl.textContent = String(gl);
  dom.deviceLine.textContent = [deviceName(caps), browserName(state.ua), osName(state.ua)]
    .filter(Boolean)
    .join(" · ");

  if (scores.ratio == null) {
    dom.ratioLine.textContent = caps.gpuAvailable
      ? "The scores could not be compared."
      : "WebGPU is not available in this browser.";
  } else if (scores.ratio >= 1) {
    dom.ratioLine.textContent = `WebGPU is ${scores.ratio.toFixed(1)}× faster than WebGL2.`;
  } else {
    dom.ratioLine.textContent = `WebGPU is ${(1 / scores.ratio).toFixed(1)}× slower than WebGL2.`;
  }

  dom.tableBody.replaceChildren();
  for (const row of scores.scenes) {
    const tr = document.createElement("tr");
    const name = document.createElement("th");
    name.scope = "row";
    name.textContent = row.scene;
    const gpuCell = document.createElement("td");
    gpuCell.textContent = String(row.webgpu.score);
    if (row.webgpu.status !== "ok") gpuCell.title = row.webgpu.status;
    const glCell = document.createElement("td");
    glCell.textContent = String(row.webgl.score);
    if (row.webgl.status !== "ok") glCell.title = row.webgl.status;
    tr.append(name, gpuCell, glCell);
    dom.tableBody.append(tr);
  }

  dom.shareNative.hidden = typeof navigator.share !== "function";

  if (state.consent) {
    sendReportNow();
  } else {
    dom.sendStatus.textContent = "";
  }
}

// ---------------------------------------------------------------------------
// Sharing

function sharePayload() {
  const caps = state.caps || emptyCaps();
  const scores = state.scores || { webgpu: { score: 0 }, webgl: { score: 0 }, ratio: null };
  const device = deviceName(caps);
  const gpu = scores.webgpu.score;
  const gl = scores.webgl.score;
  return {
    text: shareText({ device, gpu, gl, ratio: scores.ratio }),
    url: shareUrl({ gpu, gl, device, browser: browserName(state.ua) }),
  };
}

async function copyToClipboard(value) {
  try {
    await navigator.clipboard.writeText(value);
    return true;
  } catch (error) {
    // Fall back to a temporary textarea.
  }
  try {
    const textarea = document.createElement("textarea");
    textarea.value = value;
    textarea.setAttribute("readonly", "");
    textarea.style.position = "fixed";
    textarea.style.opacity = "0";
    document.body.append(textarea);
    textarea.select();
    const ok = document.execCommand("copy");
    textarea.remove();
    return ok;
  } catch (error) {
    return false;
  }
}

function wireShare() {
  dom.shareX.addEventListener("click", () => {
    const payload = sharePayload();
    window.open(intentUrls(payload.text, payload.url).x, "_blank", "noopener");
  });
  dom.shareBsky.addEventListener("click", () => {
    const payload = sharePayload();
    window.open(intentUrls(payload.text, payload.url).bluesky, "_blank", "noopener");
  });
  dom.shareNative.addEventListener("click", async () => {
    const payload = sharePayload();
    try {
      await navigator.share({ title: "Godot WebGPU Bench", text: payload.text, url: payload.url });
    } catch (error) {
      // The user dismissed the share sheet.
    }
  });
  dom.shareCopy.addEventListener("click", async () => {
    const payload = sharePayload();
    const ok = await copyToClipboard(`${payload.text}\n${payload.url}`);
    dom.shareStatus.textContent = ok ? "Copied to the clipboard." : "Could not copy.";
  });
}

// ---------------------------------------------------------------------------
// Boot

function boot() {
  const byId = (id) => document.getElementById(id);
  dom = {
    landing: byId("landing"),
    running: byId("running"),
    results: byId("results"),
    stage: byId("stage"),
    hudTitle: byId("hud-title"),
    hudLive: byId("hud-live"),
    hudFill: byId("hud-fill"),
    consent: byId("consent"),
    deviceLine: byId("device-line"),
    scoreGpu: byId("score-webgpu"),
    scoreGl: byId("score-webgl"),
    ratioLine: byId("ratio-line"),
    tableBody: document.querySelector("#scene-table tbody"),
    shareX: byId("share-x"),
    shareBsky: byId("share-bsky"),
    shareNative: byId("share-native"),
    shareCopy: byId("share-copy"),
    shareStatus: byId("share-status"),
    sendStatus: byId("send-status"),
  };

  byId("start").addEventListener("click", () => {
    if (typeof dom.consent.showModal === "function") {
      dom.consent.showModal();
    } else {
      dom.consent.setAttribute("open", "");
    }
  });

  // The benchmark always runs; the dialog only decides whether a report is sent.
  dom.consent.addEventListener("cancel", (event) => event.preventDefault());
  dom.consent.addEventListener("close", () => {
    if (state.started) return;
    state.started = true;
    state.consent = dom.consent.returnValue === "yes";
    runAll().catch((error) => {
      state.complete = true;
      hide(dom.running);
      show(dom.results);
      dom.ratioLine.textContent = "The benchmark could not start.";
      dom.sendStatus.textContent = String((error && error.message) || error);
    });
  });

  window.addEventListener("pagehide", () => {
    if (state.consent && !state.complete && !state.sent && state.runs.length > 0) {
      state.sent = true;
      beaconReport(REPORT_URL, currentReport(false));
    }
  });

  wireShare();
}

if (typeof document !== "undefined" && typeof window !== "undefined") {
  boot();
}
