import test from "node:test";
import assert from "node:assert/strict";

import worker from "../src/index.js";
import { makeEnv, makeReport, makeReportV1, postReport, expectOkReport } from "./helpers.mjs";

test("POST /report stores one complete v2 row", async () => {
  const env = makeEnv();
  const report = makeReport({ id: "abc-1" });
  const payload = await expectOkReport(worker, env, report);

  assert.deepEqual(payload, { ok: true, id: "abc-1" });
  assert.equal(env.DB.rows.length, 1);

  const row = env.DB.rows[0];
  assert.equal(row.id, "abc-1");
  assert.equal(row.build, "test");
  assert.equal(row.complete, 1);
  assert.equal(row.consent_version, 1);
  assert.equal(row.browser, "Chrome 120");
  assert.equal(row.os, "Windows");
  assert.equal(row.gpu_key, "apple m1");
  assert.equal(row.webgpu_score, 900);
  assert.equal(row.webgl_score, null);
  assert.equal(row.ratio, null);
  const runs = JSON.parse(row.runs_json);
  assert.equal(runs.length, 1);
  assert.equal(runs[0].prep_ms, 3400);
  assert.equal(runs[0].restarts, 0);
  assert.equal(JSON.parse(row.env_json).dpr, 2);
  assert.equal(JSON.parse(row.adapter_json).adapter.description, "Apple M1");
});

test("POST /report still accepts and stores a v1 report", async () => {
  const env = makeEnv();
  await expectOkReport(worker, env, makeReportV1({ id: "legacy-1" }));

  const row = env.DB.rows[0];
  assert.equal(row.id, "legacy-1");
  assert.equal(row.webgpu_score, 900);
  assert.equal(row.webgl_score, 700);
  assert.equal(row.ratio, 1.3);
});

test("unknown fields in the body are not stored", async () => {
  const env = makeEnv();
  await expectOkReport(worker, env, makeReport({ evil: "x".repeat(100) }));
  assert.equal(env.DB.rows[0].evil, undefined);
});

test("no IP or headers are stored", async () => {
  const env = makeEnv();
  await expectOkReport(worker, env, makeReport({ id: "ip-test" }), {
    "CF-Connecting-IP": "203.0.113.9",
    "X-Forwarded-For": "203.0.113.9, 198.51.100.7",
    "CF-Ray": "8f00deadbeef",
    "User-Agent": "curl/8.0",
  });

  const stored = JSON.stringify(env.DB.rows[0]);
  assert.equal(stored.includes("203.0.113.9"), false);
  assert.equal(stored.includes("198.51.100.7"), false);
  assert.equal(stored.includes("8f00deadbeef"), false);
});

test("body over 64 KiB is rejected", async () => {
  const env = makeEnv();
  const base = JSON.stringify(makeReport({ id: "big" }));

  const fitting = JSON.stringify({ ...makeReport({ id: "big" }), pad: "x".repeat(65_500 - base.length - 12) });
  assert.ok(Buffer.byteLength(fitting) <= 65_536);
  const okResponse = await postReport(worker, env, fitting);
  assert.equal(okResponse.status, 200);

  const oversized = JSON.stringify({ ...makeReport({ id: "bigger" }), pad: "x".repeat(70_000) });
  assert.ok(Buffer.byteLength(oversized) > 65_536);
  const response = await postReport(worker, env, oversized);
  assert.equal(response.status, 400);
  assert.match((await response.json()).error, /too large/i);
  assert.equal(env.DB.rows.length, 1);
});

test("invalid JSON is rejected", async () => {
  const env = makeEnv();
  const response = await postReport(worker, env, "{not json");
  assert.equal(response.status, 400);
  assert.match((await response.json()).error, /json/i);
  assert.equal(env.DB.rows.length, 0);
});

test("only report versions 1 and 2 are accepted", async () => {
  const env = makeEnv();
  for (const v of [1, 2]) {
    const response = await postReport(worker, env, v === 1 ? makeReportV1() : makeReport());
    assert.equal(response.status, 200, `v=${v}`);
  }
  for (const v of [0, 3, "2", null, undefined]) {
    const response = await postReport(worker, env, { ...makeReport(), v });
    assert.equal(response.status, 400, `v=${v}`);
    assert.match((await response.json()).error, /version/i);
  }
  assert.equal(env.DB.rows.length, 2);
});

test("missing and invalid fields are rejected", async () => {
  const env = makeEnv();
  const cases = [
    ["runs", (r) => delete r.runs],
    ["ua", (r) => delete r.ua],
    ["scores", (r) => delete r.scores],
    ["id", (r) => { r.id = ""; }],
    ["env", (r) => { r.env = []; }],
  ];
  for (const [field, mutate] of cases) {
    const report = makeReport();
    mutate(report);
    const response = await postReport(worker, env, report);
    assert.equal(response.status, 400, field);
    const payload = await response.json();
    assert.ok(payload.fields.includes(field), `${field}: ${JSON.stringify(payload)}`);
  }
  assert.equal(env.DB.rows.length, 0);
});

test("v2 does not require webgl, v1 still does", async () => {
  const env = makeEnv();
  const v2 = makeReport();
  assert.equal("webgl" in v2, false);
  assert.equal((await postReport(worker, env, v2)).status, 200);

  const v1 = makeReportV1();
  delete v1.webgl;
  const response = await postReport(worker, env, v1);
  assert.equal(response.status, 400);
  assert.ok((await response.json()).fields.includes("webgl"));
});

test("strings are capped: UA 512, log line 500, at most 50 logs", async () => {
  const env = makeEnv();
  const logs = Array.from({ length: 60 }, (_, index) => ({
    driver: "webgpu",
    scene: "city3d",
    level: "error",
    msg: `${index}:` + "m".repeat(600),
  }));
  await expectOkReport(worker, env, makeReport({ ua: "A".repeat(600), logs }));

  const row = env.DB.rows[0];
  assert.equal(row.ua.length, 512);
  const stored = JSON.parse(row.logs_json);
  assert.equal(stored.length, 50);
  for (const line of stored) assert.equal(line.msg.length, 500);
  assert.equal(stored[0].msg.startsWith("0:"), true);
});

test("scores of 0 are kept as failures, non-numbers become null", async () => {
  const env = makeEnv();
  await expectOkReport(worker, env, makeReport({ scores: { webgpu: 0 } }));
  const row = env.DB.rows[0];
  assert.equal(row.webgpu_score, 0);
  assert.equal(row.webgl_score, null);
  assert.equal(row.ratio, null);

  await expectOkReport(worker, env, makeReport({ scores: { webgpu: "x" } }));
  const second = env.DB.rows[1];
  assert.equal(second.webgpu_score, null);
  assert.equal(second.webgl_score, null);
  assert.equal(second.ratio, null);
});
