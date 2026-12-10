import test from "node:test";
import assert from "node:assert/strict";

import { planRuns } from "../bench.js";

const expectedOrder = [
  "sprites2d:webgpu",
  "sprites2d:webgl2",
  "city3d:webgpu",
  "city3d:webgl2",
  "particles3d:webgpu",
  "particles3d:webgl2",
];

test("planRuns runs WebGPU then WebGL2 for each scene", () => {
  const plan = planRuns(true);

  assert.deepEqual(
    plan.map((item) => `${item.scene}:${item.driver}`),
    expectedOrder,
  );
  assert.ok(plan.every((item) => item.skip === false));
  assert.ok(plan.every((item) => item.status === "pending"));
});

test("planRuns marks WebGPU unsupported and skipped without an adapter", () => {
  const plan = planRuns(false);

  for (const item of plan) {
    if (item.driver === "webgpu") {
      assert.equal(item.skip, true);
      assert.equal(item.status, "unsupported");
    } else {
      assert.equal(item.skip, false);
      assert.equal(item.status, "pending");
    }
  }
});

test("planRuns is pure and the consent choice does not change the plan", () => {
  // bench.js builds the plan from GPU availability only; consent decides
  // whether report.js sends. Extra state must not leak into the plan.
  assert.deepEqual(planRuns(true, { consent: true }), planRuns(true, { consent: false }));
  assert.deepEqual(planRuns(false, { consent: true }), planRuns(false, { consent: false }));
  assert.deepEqual(planRuns(true), planRuns(true));
});
