import test from "node:test";
import assert from "node:assert/strict";

import worker from "../src/index.js";
import { makeEnv, makeReport, postReport, expectOkReport } from "./helpers.mjs";

const FIREFOX_UA =
  "Mozilla/5.0 (Windows NT 10.0; Win64; x64; rv:121.0) Gecko/20100101 Firefox/121.0";

function request(path, options = {}) {
  return new Request(`https://worker.test${path}`, options);
}

test("CORS preflight allows configured origins", async () => {
  const env = makeEnv();
  const response = await worker.fetch(
    request("/report", {
      method: "OPTIONS",
      headers: { Origin: "https://bench.test", "Access-Control-Request-Method": "POST" },
    }),
    env
  );
  assert.equal(response.status, 204);
  assert.equal(response.headers.get("Access-Control-Allow-Origin"), "https://bench.test");
  assert.match(response.headers.get("Access-Control-Allow-Methods"), /POST/);
  assert.equal(response.headers.get("Access-Control-Allow-Headers"), "Content-Type");
});

test("CORS preflight denies unknown origins", async () => {
  const env = makeEnv();
  const response = await worker.fetch(
    request("/report", {
      method: "OPTIONS",
      headers: { Origin: "https://evil.test", "Access-Control-Request-Method": "POST" },
    }),
    env
  );
  assert.equal(response.status, 403);
  assert.equal(response.headers.get("Access-Control-Allow-Origin"), null);
});

test("CORS headers are only added for allowed origins", async () => {
  const env = makeEnv();
  const allowed = await worker.fetch(request("/stats", { headers: { Origin: "https://alt.test" } }), env);
  assert.equal(allowed.headers.get("Access-Control-Allow-Origin"), "https://alt.test");
  assert.equal(allowed.headers.get("Vary"), "Origin");

  const denied = await worker.fetch(request("/stats", { headers: { Origin: "https://evil.test" } }), env);
  assert.equal(denied.headers.get("Access-Control-Allow-Origin"), null);

  const anonymous = await worker.fetch(request("/stats"), env);
  assert.equal(anonymous.status, 200);
  assert.equal(anonymous.headers.get("Access-Control-Allow-Origin"), null);
});

test("POST /report replies with CORS headers for an allowed origin", async () => {
  const env = makeEnv();
  const response = await postReport(worker, env, makeReport(), { Origin: "https://bench.test" });
  assert.equal(response.status, 200);
  assert.equal(response.headers.get("Access-Control-Allow-Origin"), "https://bench.test");
});

test("GET /stats aggregates complete reports by gpu and browser (WebGPU only)", async () => {
  const env = makeEnv();
  const seed = [
    { scores: { webgpu: 100 } },
    { scores: { webgpu: 300 } },
    { scores: { webgpu: 200 } },
    { ua: FIREFOX_UA, scores: { webgpu: 0 } },
  ];
  for (const entry of seed) {
    await expectOkReport(worker, env, makeReport(entry));
  }

  const response = await worker.fetch(request("/stats"), env);
  assert.equal(response.status, 200);
  assert.match(response.headers.get("Cache-Control"), /max-age=300/);

  const stats = await response.json();
  assert.equal(stats.total, 4);
  assert.deepEqual(stats.failures, { webgpu: 1 });

  assert.equal(stats.groups.length, 2);
  assert.deepEqual(stats.groups[0], {
    gpu: "apple m1",
    browser: "Chrome",
    count: 3,
    webgpu: 200,
  });
  assert.deepEqual(stats.groups[1], {
    gpu: "apple m1",
    browser: "Firefox",
    count: 1,
    webgpu: null,
  });
  assert.equal("webgl" in stats.groups[0], false);
  assert.equal("ratio" in stats.groups[0], false);

  assert.deepEqual(stats.browsers, [
    { browser: "Chrome", count: 3, webgpu_failures: 0 },
    { browser: "Firefox", count: 1, webgpu_failures: 1 },
  ]);
});

test("GET /stats ignores incomplete reports", async () => {
  const env = makeEnv();
  await expectOkReport(worker, env, makeReport({ scores: { webgpu: 500 } }));
  await expectOkReport(worker, env, makeReport({ complete: false, scores: { webgpu: 10 } }));

  const stats = await (await worker.fetch(request("/stats"), env)).json();
  assert.equal(stats.total, 1);
  assert.equal(stats.groups[0].webgpu, 500);
});

test("GET /s renders the v1 WebGPU vs WebGL2 OG tags and escapes values", async () => {
  const env = makeEnv();
  const device = "<script>alert(1)</script>";
  const response = await worker.fetch(
    request(`/s?g=900&l=700&d=${encodeURIComponent(device)}&b=Chrome&v=1`),
    env
  );
  assert.equal(response.status, 200);
  assert.match(response.headers.get("content-type"), /text\/html/);

  const html = await response.text();
  assert.match(html, /property="og:title" content="WebGPU 900 vs WebGL2 700 — &lt;script&gt;alert\(1\)&lt;\/script&gt;"/);
  assert.match(html, /property="og:image" content="https:\/\/bench\.test\/og\.png"/);
  assert.match(html, /name="twitter:card" content="summary_large_image"/);
  assert.match(html, /http-equiv="refresh" content="0; url=https:\/\/bench\.test\/"/);
  assert.match(html, /href="https:\/\/bench\.test\/"/);
  assert.equal(html.includes("<script>alert(1)</script>"), false);
});

test("GET /s renders the v2 single-score OG card without l", async () => {
  const env = makeEnv();
  const response = await worker.fetch(
    request(`/s?g=630&d=${encodeURIComponent("Apple M1")}&b=Chrome&v=2`),
    env
  );
  assert.equal(response.status, 200);

  const html = await response.text();
  assert.match(html, /property="og:title" content="WebGPU 630 — Apple M1"/);
  assert.match(html, /property="og:description" content="Apple M1 \(Chrome\) in the Godot WebGPU browser benchmark\."/);
  assert.equal(html.includes("vs WebGL2"), false);
  assert.match(html, /http-equiv="refresh"/);
});

test("GET /s shows the generic card for non-numeric scores", async () => {
  const env = makeEnv();
  const queries = [
    "g=abc&l=700&v=1",
    "g=900&l=<x>&v=1",
    "g=-1&l=700&v=1",
    "l=700&v=1",
    "g=abc&v=2",
    "g=<x>&v=2",
    "g=-1&v=2",
  ];
  for (const query of queries) {
    const html = await (await worker.fetch(request(`/s?${query}&d=Apple%20M1`), env)).text();
    assert.match(html, /<title>Godot WebGPU benchmark<\/title>/, query);
    assert.equal(html.includes("WebGPU abc"), false, query);
    assert.match(html, /http-equiv="refresh"/, query);
    // Device text is still escaped on the generic card.
    assert.equal(html.includes("<x>"), false, query);
  }
});

test("GET /s caps device and browser lengths", async () => {
  const env = makeEnv();
  const html = await (
    await worker.fetch(request(`/s?g=1&d=${"d".repeat(100)}&b=${"b".repeat(100)}&v=2`), env)
  ).text();
  assert.equal(html.includes("d".repeat(61)), false);
  assert.equal(html.includes("b".repeat(41)), false);
  assert.match(html, new RegExp("d{60}"));
});

test("GET /admin/reports requires the admin key", async () => {
  const env = makeEnv();
  env.DB.rows.push(
    { id: "a", ts: 100, complete: 1 },
    { id: "b", ts: 200, complete: 1 },
    { id: "c", ts: 300, complete: 1 }
  );

  const denied = await worker.fetch(request("/admin/reports?key=wrong&limit=2"), env);
  assert.equal(denied.status, 403);
  assert.equal((await denied.json()).ok, false);

  const missing = await worker.fetch(request("/admin/reports"), env);
  assert.equal(missing.status, 403);

  const unset = makeEnv({ ADMIN_KEY: undefined });
  const noSecret = await worker.fetch(request("/admin/reports?key=s3cret-key"), unset);
  assert.equal(noSecret.status, 403);

  const allowed = await worker.fetch(request("/admin/reports?key=s3cret-key&limit=2"), env);
  assert.equal(allowed.status, 200);
  const payload = await allowed.json();
  assert.equal(payload.ok, true);
  assert.equal(payload.count, 2);
  assert.deepEqual(payload.reports.map((row) => row.id), ["c", "b"]);
});

test("GET /admin/reports clamps the limit to 200", async () => {
  const env = makeEnv();
  for (let index = 0; index < 3; index += 1) {
    env.DB.rows.push({ id: `r${index}`, ts: index, complete: 1 });
  }
  const response = await worker.fetch(request("/admin/reports?key=s3cret-key&limit=999"), env);
  assert.equal(response.status, 200);
  assert.equal((await response.json()).count, 3);
});

test("unknown routes return 404", async () => {
  const env = makeEnv();
  const response = await worker.fetch(request("/nope"), env);
  assert.equal(response.status, 404);
});
