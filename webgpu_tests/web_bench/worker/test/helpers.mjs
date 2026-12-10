import { FakeD1 } from "./fake-d1.mjs";

export const CHROME_UA =
  "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/120.0.0.0 Safari/537.36";

export function makeEnv(overrides = {}) {
  return {
    DB: new FakeD1(),
    ALLOWED_ORIGINS: "https://bench.test, https://alt.test",
    SITE_URL: "https://bench.test",
    ADMIN_KEY: "s3cret-key",
    ...overrides,
  };
}

export function makeReport(overrides = {}) {
  return {
    v: 2,
    id: `id-${Math.random().toString(16).slice(2)}`,
    build: "test",
    complete: true,
    consent_version: 1,
    ua: CHROME_UA,
    env: { dpr: 2, screen: [1920, 1080], cores: 8, memory_gb: 8, lang: "ja" },
    webgpu: {
      available: true,
      adapter: { vendor: "apple", architecture: "m1", device: "", description: "Apple M1" },
      limits: { maxTextureDimension2D: 8192 },
      features: [],
    },
    runs: [
      {
        scene: "sprites2d",
        driver: "webgpu",
        status: "ok",
        boot_ms: 1200,
        prep_ms: 3400,
        restarts: 0,
        score_n: 2100,
        scene_score: 1050,
        steps: [{ n: 2100, ms: 30.1, good: true }],
        engine: { adapter: "Apple M1", api: "Metal" },
      },
    ],
    scores: { webgpu: 900 },
    logs: [],
    ...overrides,
  };
}

/** Legacy v1 report (WebGPU vs WebGL2) that /report still accepts. */
export function makeReportV1(overrides = {}) {
  return {
    ...makeReport(),
    v: 1,
    webgl: { renderer: "ANGLE (Apple, Apple M1, OpenGL 4.1)", vendor: "Apple" },
    scores: { webgpu: 900, webgl: 700, ratio: 1.3 },
    ...overrides,
  };
}

export async function postReport(worker, env, body, headers = {}) {
  return worker.fetch(
    new Request("https://worker.test/report", {
      method: "POST",
      headers: { "content-type": "application/json", ...headers },
      body: typeof body === "string" ? body : JSON.stringify(body),
    }),
    env
  );
}

export async function expectOkReport(worker, env, body, headers) {
  const response = await postReport(worker, env, body, headers);
  const payload = await response.json();
  if (response.status !== 200 || !payload.ok) {
    throw new Error(`report rejected: ${response.status} ${JSON.stringify(payload)}`);
  }
  return payload;
}
