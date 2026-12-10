// Report JSON (v1) for the web bench. Pure module (no DOM).

import { BUILD } from "./config.js";

export const MAX_LOGS = 50;
export const MAX_LOG_CHARS = 500;
export const MAX_UA_CHARS = 512;

function text(value) {
  return typeof value === "string" ? value : "";
}

function number(value, fallback = 0) {
  return Number.isFinite(Number(value)) ? Number(value) : fallback;
}

function cap(value, max) {
  return text(value).slice(0, max);
}

function buildLimits(limits) {
  const source = limits && typeof limits === "object" ? limits : {};
  const out = {};
  for (const key of [
    "maxTextureDimension2D",
    "maxStorageBufferBindingSize",
    "maxComputeWorkgroupStorageSize",
    "maxBindGroups",
  ]) {
    if (Number.isFinite(Number(source[key]))) {
      out[key] = Number(source[key]);
    }
  }
  return out;
}

function buildRuns(runs) {
  return (Array.isArray(runs) ? runs : []).map((run) => ({
    scene: text(run.scene),
    driver: text(run.driver),
    status: text(run.status),
    boot_ms: Math.max(0, Math.round(number(run.boot_ms))),
    prep_ms: Math.max(0, Math.round(number(run.prep_ms))),
    score_n: number(run.score_n),
    scene_score: number(run.scene_score),
    steps: (Array.isArray(run.steps) ? run.steps : []).map((step) => ({
      n: number(step.n),
      ms: number(step.ms),
      good: Boolean(step.good),
    })),
    engine: {
      adapter: text(run.engine && run.engine.adapter),
      api: text(run.engine && run.engine.api),
    },
  }));
}

function buildLogs(logs) {
  return (Array.isArray(logs) ? logs : []).slice(0, MAX_LOGS).map((entry) => ({
    driver: text(entry.driver),
    scene: text(entry.scene),
    level: text(entry.level) || "error",
    msg: cap(entry.msg, MAX_LOG_CHARS),
  }));
}

/**
 * Build the section-4 report from the bench state. state carries
 * id, complete, ua, env, webgpu, webgl, runs, scores, logs.
 */
export function buildReport(state) {
  const source = state || {};
  const env = source.env || {};
  const webgpu = source.webgpu || {};
  const adapter = webgpu.adapter || {};
  const scores = source.scores || {};
  const screen = Array.isArray(env.screen) ? env.screen : [0, 0];

  return {
    v: 1,
    id: text(source.id),
    build: BUILD,
    complete: source.complete !== false,
    consent_version: 1,
    ua: cap(source.ua, MAX_UA_CHARS),
    env: {
      dpr: number(env.dpr),
      screen: [number(screen[0]), number(screen[1])],
      cores: number(env.cores),
      memory_gb: number(env.memory_gb),
      lang: text(env.lang),
    },
    webgpu: {
      available: Boolean(webgpu.available),
      adapter: {
        vendor: text(adapter.vendor),
        architecture: text(adapter.architecture),
        device: text(adapter.device),
        description: text(adapter.description),
      },
      limits: buildLimits(webgpu.limits),
      features: (Array.isArray(webgpu.features) ? webgpu.features : []).map((feature) => text(feature)),
    },
    webgl: {
      renderer: text(source.webgl && source.webgl.renderer),
      vendor: text(source.webgl && source.webgl.vendor),
    },
    runs: buildRuns(source.runs),
    scores: {
      webgpu: number(scores.webgpu),
      webgl: number(scores.webgl),
      ratio:
        scores.ratio == null || !Number.isFinite(Number(scores.ratio)) ? null : Number(scores.ratio),
    },
    logs: buildLogs(source.logs),
  };
}

/** POST the report as JSON, with keepalive so it can outlive the page. */
export async function sendReport(url, report) {
  const response = await fetch(url, {
    method: "POST",
    headers: { "content-type": "application/json" },
    body: JSON.stringify(report),
    keepalive: true,
  });
  if (!response.ok) {
    throw new Error(`Report upload failed: ${response.status}`);
  }
  return response;
}

/** Send a partial report on pagehide when the user leaves mid-run. */
export function beaconReport(url, report) {
  if (typeof navigator === "undefined" || typeof navigator.sendBeacon !== "function") {
    return false;
  }
  const body = JSON.stringify(report);
  // text/plain is CORS-safelisted, so the beacon is not blocked by a preflight
  // while the page is unloading. The body is JSON.
  return navigator.sendBeacon(url, new Blob([body], { type: "text/plain;charset=UTF-8" }));
}
