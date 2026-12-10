import test from "node:test";
import assert from "node:assert/strict";

import { BUILD } from "../config.js";
import { buildReport, MAX_LOGS, MAX_LOG_CHARS } from "../report.js";

function baseState(overrides = {}) {
  return {
    id: "11111111-2222-3333-4444-555555555555",
    complete: true,
    ua: "Mozilla/5.0 Test",
    env: { dpr: 2, screen: [1920, 1080], cores: 8, memory_gb: 16, lang: "ja" },
    webgpu: {
      available: true,
      adapter: { vendor: "nvidia", architecture: "ada", device: "", description: "RTX 4090" },
      limits: {
        maxTextureDimension2D: 16384,
        maxStorageBufferBindingSize: 2147483644,
        maxComputeWorkgroupStorageSize: 32768,
        maxBindGroups: 4,
        maxVertexBuffers: 8,
      },
      features: ["timestamp-query"],
    },
    runs: [
      {
        scene: "sprites2d",
        driver: "webgpu",
        status: "ok",
        boot_ms: 123.6,
        prep_ms: 4321.2,
        restarts: 1,
        score_n: 1000,
        scene_score: 500,
        steps: [{ n: 2000, ms: 16.6, good: true }],
        engine: { adapter: "RTX 4090", api: "1.0" },
      },
    ],
    scores: { webgpu: 500 },
    logs: [{ driver: "webgpu", scene: "sprites2d", level: "error", msg: "boom" }],
    ...overrides,
  };
}

test("buildReport returns every section-4 v2 field", () => {
  const report = buildReport(baseState());

  assert.deepEqual(Object.keys(report).sort(), [
    "build",
    "complete",
    "consent_version",
    "env",
    "id",
    "logs",
    "runs",
    "scores",
    "ua",
    "v",
    "webgpu",
  ]);

  assert.equal(report.v, 2);
  assert.equal(report.id, "11111111-2222-3333-4444-555555555555");
  assert.equal(report.build, BUILD);
  assert.equal(report.complete, true);
  assert.equal(report.consent_version, 1);
  assert.equal(report.ua, "Mozilla/5.0 Test");

  assert.deepEqual(report.env, { dpr: 2, screen: [1920, 1080], cores: 8, memory_gb: 16, lang: "ja" });

  assert.equal(report.webgpu.available, true);
  assert.deepEqual(report.webgpu.adapter, {
    vendor: "nvidia",
    architecture: "ada",
    device: "",
    description: "RTX 4090",
  });
  assert.deepEqual(report.webgpu.limits, {
    maxTextureDimension2D: 16384,
    maxStorageBufferBindingSize: 2147483644,
    maxComputeWorkgroupStorageSize: 32768,
    maxBindGroups: 4,
  });
  assert.deepEqual(report.webgpu.features, ["timestamp-query"]);

  assert.equal("webgl" in report, false);
  assert.deepEqual(report.scores, { webgpu: 500 });
  assert.equal(report.runs.length, 1);
  assert.deepEqual(report.runs[0], {
    scene: "sprites2d",
    driver: "webgpu",
    status: "ok",
    boot_ms: 124,
    prep_ms: 4321,
    restarts: 1,
    score_n: 1000,
    scene_score: 500,
    steps: [{ n: 2000, ms: 16.6, good: true }],
    engine: { adapter: "RTX 4090", api: "1.0" },
  });
  assert.deepEqual(report.logs, [{ driver: "webgpu", scene: "sprites2d", level: "error", msg: "boom" }]);
  assert.ok(!("consent" in report));
});

test("buildReport caps logs at 50 entries of 500 characters", () => {
  const logs = Array.from({ length: 70 }, (_, i) => ({
    driver: "webgpu",
    scene: "city3d",
    level: "error",
    msg: `${i}:` + "x".repeat(600),
  }));

  const report = buildReport(baseState({ logs }));

  assert.equal(report.logs.length, MAX_LOGS);
  assert.equal(MAX_LOGS, 50);
  for (const entry of report.logs) {
    assert.ok(entry.msg.length <= MAX_LOG_CHARS);
  }
  assert.equal(MAX_LOG_CHARS, 500);
  assert.ok(report.logs[0].msg.startsWith("0:"));
});

test("buildReport caps the user agent", () => {
  const report = buildReport(baseState({ ua: "u".repeat(700) }));
  assert.equal(report.ua.length, 512);
});

test("buildReport handles partial state", () => {
  const report = buildReport({ id: "x", complete: false });

  assert.equal(report.complete, false);
  assert.deepEqual(report.env.screen, [0, 0]);
  assert.deepEqual(report.webgpu.features, []);
  assert.deepEqual(report.webgpu.limits, {});
  assert.deepEqual(report.runs, []);
  assert.deepEqual(report.logs, []);
  assert.deepEqual(report.scores, { webgpu: 0 });
});

test("buildReport normalizes runs with missing steps, engine info and restarts", () => {
  const report = buildReport(
    baseState({
      runs: [{ scene: "city3d", driver: "webgpu", status: "hang", boot_ms: 60001.4, score_n: 0, scene_score: 0 }],
    }),
  );

  assert.deepEqual(report.runs[0], {
    scene: "city3d",
    driver: "webgpu",
    status: "hang",
    boot_ms: 60001,
    prep_ms: 0,
    restarts: 0,
    score_n: 0,
    scene_score: 0,
    steps: [],
    engine: { adapter: "", api: "" },
  });
});

test("buildReport keeps the restart count of an interrupted run", () => {
  const report = buildReport(
    baseState({
      runs: [{ scene: "particles3d", driver: "webgpu", status: "interrupted", restarts: 3, score_n: 0 }],
    }),
  );
  assert.equal(report.runs[0].status, "interrupted");
  assert.equal(report.runs[0].restarts, 3);
});
