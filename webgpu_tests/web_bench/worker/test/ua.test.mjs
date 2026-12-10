import test from "node:test";
import assert from "node:assert/strict";

import worker from "../src/index.js";
import { parseUA } from "../src/index.js";
import { makeEnv, makeReport, expectOkReport } from "./helpers.mjs";

const CASES = [
  {
    name: "Chrome on Windows",
    ua: "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/120.0.0.0 Safari/537.36",
    browser: "Chrome 120",
    os: "Windows",
  },
  {
    name: "Edge on Windows",
    ua: "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/120.0.0.0 Safari/537.36 Edg/120.0.2210.91",
    browser: "Edge 120",
    os: "Windows",
  },
  {
    name: "Firefox on Linux",
    ua: "Mozilla/5.0 (X11; Linux x86_64; rv:121.0) Gecko/20100101 Firefox/121.0",
    browser: "Firefox 121",
    os: "Linux",
  },
  {
    name: "Safari on macOS",
    ua: "Mozilla/5.0 (Macintosh; Intel Mac OS X 10_15_7) AppleWebKit/605.1.15 (KHTML, like Gecko) Version/17.2 Safari/605.1.15",
    browser: "Safari 17",
    os: "macOS",
  },
  {
    name: "Safari on iOS",
    ua: "Mozilla/5.0 (iPhone; CPU iPhone OS 17_2 like Mac OS X) AppleWebKit/605.1.15 (KHTML, like Gecko) Version/17.2 Mobile/15E148 Safari/604.1",
    browser: "Safari 17",
    os: "iOS",
  },
  {
    name: "Samsung Internet on Android",
    ua: "Mozilla/5.0 (Linux; Android 13; SM-S918B) AppleWebKit/537.36 (KHTML, like Gecko) SamsungBrowser/23.0 Chrome/115.0.0.0 Mobile Safari/537.36",
    browser: "Other",
    os: "Android",
  },
];

test("parseUA maps browsers and OSes", () => {
  for (const item of CASES) {
    assert.deepEqual(parseUA(item.ua), { browser: item.browser, os: item.os }, item.name);
  }
  assert.deepEqual(parseUA(""), { browser: "Other", os: "Other" });
});

test("browser and os are derived server-side from the report UA", async () => {
  for (const item of CASES) {
    const env = makeEnv();
    await expectOkReport(worker, env, makeReport({ ua: item.ua }));
    const row = env.DB.rows[0];
    assert.equal(row.browser, item.browser, item.name);
    assert.equal(row.os, item.os, item.name);
    assert.equal(row.ua, item.ua, item.name);
  }
});
