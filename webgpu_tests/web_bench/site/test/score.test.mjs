import test from "node:test";
import assert from "node:assert/strict";

import { REF_N, sceneScore, backendScore, ratio, summarize } from "../score.js";

test("sceneScore scales score_n against REF_N", () => {
  assert.equal(sceneScore("sprites2d", 2000), 1000);
  assert.equal(sceneScore("sprites2d", 1000), 500);
  assert.equal(sceneScore("city3d", 400), 1000);
  assert.equal(sceneScore("city3d", 200), 500);
  assert.equal(sceneScore("particles3d", 50000), 1000);
  assert.equal(sceneScore("particles3d", 25000), 500);
});

test("sceneScore handles failure, missing and unknown scenes", () => {
  assert.equal(sceneScore("sprites2d", 0), 0);
  assert.equal(sceneScore("sprites2d", -10), 0);
  assert.equal(sceneScore("sprites2d", NaN), 0);
  assert.equal(sceneScore("sprites2d", undefined), 0);
  assert.equal(sceneScore("unknown", 1000), 0);
  assert.equal(sceneScore("sprites2d", 1), 1);
});

test("backendScore is the rounded geometric mean", () => {
  assert.equal(backendScore([1000, 1000, 1000]), 1000);
  assert.equal(backendScore([100, 400]), 200);
  assert.equal(backendScore([100, 400, 900]), 330);
  assert.equal(backendScore([500]), 500);
});

test("backendScore is 0 when any scene failed", () => {
  assert.equal(backendScore([500, 0, 500]), 0);
  assert.equal(backendScore([500, undefined, 500]), 0);
  assert.equal(backendScore([]), 0);
});

test("ratio has one decimal and is null when either score is 0", () => {
  assert.equal(ratio(2000, 1000), 2);
  assert.equal(ratio(1000, 2000), 0.5);
  assert.equal(ratio(1000, 3000), 0.3);
  assert.equal(ratio(0, 1000), null);
  assert.equal(ratio(1000, 0), null);
  assert.equal(ratio(0, 0), null);
  assert.equal(ratio(null, 1000), null);
  assert.equal(ratio(1000, undefined), null);
});

test("summarize builds per-scene rows and backend scores", () => {
  const runs = [];
  for (const [scene, ref] of Object.entries(REF_N)) {
    runs.push({ scene, driver: "webgpu", status: "ok", score_n: ref });
    runs.push({ scene, driver: "webgl2", status: "ok", score_n: ref / 2 });
  }

  const result = summarize(runs);
  assert.equal(result.webgpu.score, 1000);
  assert.equal(result.webgl.score, 500);
  assert.equal(result.webgpu.failed, false);
  assert.equal(result.webgl.failed, false);
  assert.equal(result.ratio, 2);
  assert.deepEqual(
    result.scenes.map((row) => row.scene),
    ["sprites2d", "city3d", "particles3d"],
  );
  assert.equal(result.scenes[0].webgpu.score, 1000);
  assert.equal(result.scenes[0].webgl.score, 500);
});

test("summarize marks a failed backend as 0 and drops the ratio", () => {
  const runs = [
    { scene: "sprites2d", driver: "webgpu", status: "ok", score_n: 2000 },
    { scene: "city3d", driver: "webgpu", status: "hang", score_n: 0 },
    { scene: "particles3d", driver: "webgpu", status: "ok", score_n: 50000 },
    { scene: "sprites2d", driver: "webgl2", status: "ok", score_n: 2000 },
    { scene: "city3d", driver: "webgl2", status: "ok", score_n: 400 },
    { scene: "particles3d", driver: "webgl2", status: "ok", score_n: 50000 },
  ];

  const result = summarize(runs);
  assert.equal(result.webgpu.score, 0);
  assert.equal(result.webgpu.failed, true);
  assert.equal(result.webgl.score, 1000);
  assert.equal(result.ratio, null);
});

test("summarize treats unsupported and missing runs as 0", () => {
  const result = summarize([
    { scene: "sprites2d", driver: "webgpu", status: "unsupported", score_n: 0 },
    { scene: "city3d", driver: "webgpu", status: "unsupported", score_n: 0 },
    { scene: "particles3d", driver: "webgpu", status: "unsupported", score_n: 0 },
  ]);

  assert.equal(result.webgpu.score, 0);
  assert.equal(result.webgpu.failed, true);
  assert.equal(result.webgl.score, 0);
  assert.equal(result.scenes[0].webgl.status, "missing");
});
