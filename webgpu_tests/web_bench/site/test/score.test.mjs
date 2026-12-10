import test from "node:test";
import assert from "node:assert/strict";

import { SCENES, REF_N, sceneScore, totalScore, summarize } from "../score.js";

test("the scene list has one source and a reference workload per scene", () => {
  assert.deepEqual(SCENES, ["sprites2d", "forest3d", "crowd3d", "city3d"]);
  for (const scene of SCENES) {
    assert.ok(REF_N[scene] > 0, scene);
  }
});

test("sceneScore scales score_n against REF_N", () => {
  assert.equal(sceneScore("sprites2d", 24000), 1000);
  assert.equal(sceneScore("sprites2d", 12000), 500);
  assert.equal(sceneScore("forest3d", 1400000), 1000);
  assert.equal(sceneScore("forest3d", 700000), 500);
  assert.equal(sceneScore("crowd3d", 1000), 1000);
  assert.equal(sceneScore("crowd3d", 500), 500);
  assert.equal(sceneScore("city3d", 2700), 1000);
  assert.equal(sceneScore("city3d", 1350), 500);
});

test("sceneScore handles failure, missing and unknown scenes", () => {
  assert.equal(sceneScore("sprites2d", 0), 0);
  assert.equal(sceneScore("sprites2d", -10), 0);
  assert.equal(sceneScore("sprites2d", NaN), 0);
  assert.equal(sceneScore("sprites2d", undefined), 0);
  assert.equal(sceneScore("unknown", 1000), 0);
  assert.equal(sceneScore("sprites2d", 12), 1);
});

test("totalScore is the rounded geometric mean", () => {
  assert.equal(totalScore([1000, 1000, 1000]), 1000);
  assert.equal(totalScore([100, 400]), 200);
  assert.equal(totalScore([100, 400, 900]), 330);
  assert.equal(totalScore([500]), 500);
});

test("totalScore is 0 when any scene failed", () => {
  assert.equal(totalScore([500, 0, 500]), 0);
  assert.equal(totalScore([500, undefined, 500]), 0);
  assert.equal(totalScore([]), 0);
});

test("summarize builds per-scene rows and the total score", () => {
  const runs = SCENES.map((scene) => ({
    scene,
    driver: "webgpu",
    status: "ok",
    score_n: REF_N[scene],
  }));

  const result = summarize(runs);
  assert.equal(result.total.score, 1000);
  assert.equal(result.total.failed, false);
  assert.deepEqual(
    result.scenes.map((row) => row.scene),
    ["sprites2d", "forest3d", "crowd3d", "city3d"],
  );
  for (const row of result.scenes) {
    assert.equal(row.status, "ok");
    assert.equal(row.score, 1000);
  }
});

test("summarize takes the geometric mean of the four scene scores", () => {
  const result = summarize([
    { scene: "sprites2d", driver: "webgpu", status: "ok", score_n: 24000 },
    { scene: "forest3d", driver: "webgpu", status: "ok", score_n: 1400000 },
    { scene: "crowd3d", driver: "webgpu", status: "ok", score_n: 500 },
    { scene: "city3d", driver: "webgpu", status: "ok", score_n: 1350 },
  ]);
  assert.deepEqual(result.scenes.map((row) => row.score), [1000, 1000, 500, 500]);
  assert.equal(result.total.score, 707);
});

test("summarize marks a failed or interrupted scene and drops the total to 0", () => {
  const runs = [
    { scene: "sprites2d", driver: "webgpu", status: "ok", score_n: 24000 },
    { scene: "forest3d", driver: "webgpu", status: "interrupted", score_n: 0 },
    { scene: "crowd3d", driver: "webgpu", status: "ok", score_n: 1000 },
    { scene: "city3d", driver: "webgpu", status: "ok", score_n: 2700 },
  ];

  const result = summarize(runs);
  assert.equal(result.total.score, 0);
  assert.equal(result.total.failed, true);
  assert.equal(result.scenes[1].status, "interrupted");
  assert.equal(result.scenes[1].score, 0);
});

test("summarize treats unsupported and missing runs as 0", () => {
  const result = summarize([
    { scene: "sprites2d", driver: "webgpu", status: "unsupported", score_n: 0 },
  ]);

  assert.equal(result.total.score, 0);
  assert.equal(result.total.failed, true);
  assert.equal(result.scenes[0].status, "unsupported");
  assert.equal(result.scenes[1].status, "missing");
  assert.equal(result.scenes[2].status, "missing");
  assert.equal(result.scenes[3].status, "missing");
});
