import test from "node:test";
import assert from "node:assert/strict";

import { planRuns, visibilityAction, MAX_RESTARTS } from "../bench.js";

test("planRuns runs WebGPU once per scene", () => {
  const plan = planRuns(true);

  assert.deepEqual(
    plan.map((item) => item.scene),
    ["sprites2d", "forest3d", "crowd3d", "city3d"],
  );
  assert.ok(plan.every((item) => item.driver === "webgpu"));
  assert.ok(plan.every((item) => item.skip === false));
  assert.ok(plan.every((item) => item.status === "pending"));
});

test("planRuns marks every run unsupported and skipped without an adapter", () => {
  const plan = planRuns(false);

  assert.equal(plan.length, 4);
  for (const item of plan) {
    assert.equal(item.driver, "webgpu");
    assert.equal(item.skip, true);
    assert.equal(item.status, "unsupported");
  }
});

test("planRuns is pure and the consent choice does not change the plan", () => {
  // bench.js builds the plan from GPU availability only; consent decides
  // whether report.js sends. Extra state must not leak into the plan.
  assert.deepEqual(planRuns(true, { consent: true }), planRuns(true, { consent: false }));
  assert.deepEqual(planRuns(false, { consent: true }), planRuns(false, { consent: false }));
  assert.deepEqual(planRuns(true), planRuns(true));
});

test("visibilityAction pauses a hidden run while restarts remain", () => {
  assert.equal(MAX_RESTARTS, 3);
  for (let restarts = 0; restarts < MAX_RESTARTS; restarts++) {
    assert.equal(visibilityAction(true, restarts), "pause", `restarts=${restarts}`);
  }
});

test("visibilityAction interrupts a hidden run after 3 restarts", () => {
  assert.equal(visibilityAction(true, MAX_RESTARTS), "interrupted");
  assert.equal(visibilityAction(true, MAX_RESTARTS + 1), "interrupted");
});

test("visibilityAction resumes when the page becomes visible", () => {
  for (const restarts of [0, 1, MAX_RESTARTS, MAX_RESTARTS + 5]) {
    assert.equal(visibilityAction(false, restarts), "resume");
  }
});
