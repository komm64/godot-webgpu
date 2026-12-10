// Orchestration and DOM for the web bench. planRuns and visibilityAction are
// pure and unit-tested.

import { REPORT_URL, SHARE_URL } from "./config.js";
import { SCENES, sceneScore, summarize } from "./score.js";
import { shareText, shareUrl, intentUrls } from "./share.js";
import { buildReport, sendReport, beaconReport } from "./report.js";

const MOCK = typeof location !== "undefined" && new URLSearchParams(location.search).get("mock") === "1";

const READY_TIMEOUT_MS = 60_000;
// A cold shader compile can block the page for many seconds without a beat.
const IDLE_TIMEOUT_MS = 60_000;
const MAX_LOGS = 50;
const MAX_LOG_CHARS = 500;

/** A scene is rerun from scratch at most this many times after going hidden. */
export const MAX_RESTARTS = 3;

/**
 * The run plan depends only on WebGPU availability: one WebGPU run per scene.
 * Without an adapter every entry is marked unsupported and skipped. The
 * consent choice is never an input.
 */
export function planRuns(gpuAvailable) {
  return SCENES.map((scene) => ({
    scene,
    driver: "webgpu",
    skip: !gpuAvailable,
    status: gpuAvailable ? "pending" : "unsupported",
  }));
}

/**
 * What to do when the visibility changes during a run. Pure.
 * Hidden with restarts left: abort the run and rerun it later ("pause").
 * Hidden with all restarts used: the run stays "interrupted".
 */
export function visibilityAction(hidden, restarts) {
  if (!hidden) return "resume";
  return restarts < MAX_RESTARTS ? "pause" : "interrupted";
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
    env: { dpr: 0, screen: [0, 0], cores: 0, memory_gb: 0, lang: "" },
  };
}

async function detectCapabilities() {
  const caps = emptyCaps();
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

/** Short GPU name: adapter description, else vendor + architecture. */
function deviceName(caps) {
  if (!caps) return "";
  const adapter = caps.adapter || {};
  return String(adapter.description || [adapter.vendor, adapter.architecture].filter(Boolean).join(" "))
    .replace(/\s+/g, " ")
    .trim();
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
    restarts: 0,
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

/**
 * One attempt at one scene. Resolves with "ok", "hang", "crash", "pause" or
 * "interrupted"; the run object receives everything the engine reported.
 */
function runOne(item, run, index, total, restarts) {
  setHud(index, total, item);
  if (item.skip) {
    run.status = "unsupported";
    return Promise.resolve("unsupported");
  }

  return new Promise((resolve) => {
    const stage = dom.stage;
    stage.replaceChildren();

    const iframe = document.createElement("iframe");
    iframe.className = "runner";
    iframe.title = `webgpu ${item.scene}`;
    iframe.src =
      `runner.html?scene=${encodeURIComponent(item.scene)}` + (MOCK ? "&mock=1" : "");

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
      document.removeEventListener("visibilitychange", onVisibilityChange);
      run.status = status;
      if (status === "ok" || status === "hang" || status === "crash") {
        if (!run.boot_ms) {
          run.boot_ms = Math.max(0, Math.round(performance.now() - startedAt));
        }
      }
      iframe.remove();
      resolve(status);
    }

    function alive() {
      if (!ready) return;
      if (idleTimer) clearTimeout(idleTimer);
      idleTimer = setTimeout(() => finish("hang"), IDLE_TIMEOUT_MS);
    }

    function onVisibilityChange() {
      if (!document.hidden) return;
      finish(visibilityAction(true, restarts));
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
          run.boot_ms = Math.max(0, Math.round(performance.now() - startedAt));
          run.engine = { adapter: msg.adapter || "", api: msg.api || "" };
          alive();
          break;
        case "step": {
          const step = { n: msg.n, ms: msg.ms, good: Boolean(msg.good) };
          run.steps.push(step);
          const fps = msg.ms > 0 ? 1000 / msg.ms : 0;
          setHudLive(`n ${step.n} · ${fps.toFixed(1)} fps`);
          break;
        }
        case "prep":
          run.prep_ms = Math.max(0, Math.round(Number(msg.ms) || 0));
          break;
        case "beat":
          break;
        case "done":
          run.score_n = Number(msg.score_n) || 0;
          if (Array.isArray(msg.steps)) {
            run.steps = msg.steps.map((step) => ({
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
    document.addEventListener("visibilitychange", onVisibilityChange);
    stage.append(iframe);
  });
}

/** Run one scene, rerunning it from scratch after each visible pause. */
async function runScene(item, index, total) {
  let restarts = 0;
  for (;;) {
    const run = makeRun(item);
    const status = await runOne(item, run, index, total, restarts);
    run.restarts = restarts;
    if (status !== "pause") {
      run.scene_score = status === "ok" ? sceneScore(run.scene, run.score_n) : 0;
      return run;
    }
    setHudLive("Keep this tab in front — paused");
    await waitVisible();
    restarts += 1;
  }
}

function waitVisible() {
  if (!document.hidden) return Promise.resolve();
  return new Promise((resolve) => {
    const onChange = () => {
      if (document.hidden) return;
      document.removeEventListener("visibilitychange", onChange);
      resolve();
    };
    document.addEventListener("visibilitychange", onChange);
  });
}

// ---------------------------------------------------------------------------
// HUD / layout

function setHud(index, total, item) {
  if (!dom) return;
  dom.hudTitle.textContent = `${index + 1}/${total} · WebGPU · ${item.scene}`;
  dom.hudLive.textContent = item.skip ? "" : "starting…";
  dom.hudFill.style.width = `${Math.round((index / total) * 100)}%`;
}

function setHudLive(text) {
  if (dom) dom.hudLive.textContent = text;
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

  setHud(0, 1, { scene: "detecting", skip: false });
  dom.hudTitle.textContent = "Checking WebGPU…";
  dom.hudLive.textContent = "";

  state.caps = await detectCapabilities();

  const plan = planRuns(state.caps.gpuAvailable);
  for (let index = 0; index < plan.length; index++) {
    const item = plan[index];
    const run = await runScene(item, index, plan.length);
    state.runs.push(run);
    dom.hudFill.style.width = `${Math.round(((index + 1) / plan.length) * 100)}%`;
  }

  // Without WebGPU nothing ran: the report is still useful as an incomplete
  // record of the capabilities.
  state.complete = state.caps.gpuAvailable;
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
    runs: state.runs,
    scores: { webgpu: state.scores ? state.scores.total.score : 0 },
    logs: state.logs,
  });
}

async function sendReportNow() {
  if (state.sent) return;
  state.sent = true;
  dom.sendStatus.textContent = "Sending results…";
  try {
    await sendReport(REPORT_URL, currentReport(state.complete));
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

  dom.scoreGpu.textContent = String(scores.total.score);
  dom.deviceLine.textContent = [deviceName(caps), browserName(state.ua), osName(state.ua)]
    .filter(Boolean)
    .join(" · ");

  dom.resultNote.textContent = caps.gpuAvailable
    ? "The total score is the geometric mean of the three scene scores."
    : "This browser has no WebGPU.";

  dom.tableBody.replaceChildren();
  for (const row of scores.scenes) {
    const tr = document.createElement("tr");
    const name = document.createElement("th");
    name.scope = "row";
    name.textContent = row.scene;
    const scoreCell = document.createElement("td");
    scoreCell.textContent = String(row.score);
    if (row.status !== "ok") scoreCell.title = row.status;
    tr.append(name, scoreCell);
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
  const scores = state.scores || { total: { score: 0 } };
  const device = deviceName(caps);
  const gpu = scores.total.score;
  return {
    text: shareText({ device, gpu }),
    url: shareUrl({ gpu, device, browser: browserName(state.ua) }),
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
    resultNote: byId("result-note"),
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
      dom.resultNote.textContent = "The benchmark could not start.";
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
