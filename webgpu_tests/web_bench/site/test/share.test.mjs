import test from "node:test";
import assert from "node:assert/strict";

import { SHARE_URL } from "../config.js";
import { shareText, shareUrl, intentUrls, trimDevice, MAX_DEVICE_CHARS } from "../share.js";

test("share text for a WebGPU run", () => {
  assert.equal(
    shareText({ device: "RTX 4090", gpu: 1234, gl: 617, ratio: 2 }),
    "My RTX 4090 scored 1234 on WebGPU vs 617 on WebGL2 in Godot (2.0× faster). Try yours:",
  );
  assert.equal(
    shareText({ device: "Pixel 8", gpu: 300, gl: 200, ratio: 1.5 }),
    "My Pixel 8 scored 300 on WebGPU vs 200 on WebGL2 in Godot (1.5× faster). Try yours:",
  );
});

test("share text uses the unsupported wording without WebGPU", () => {
  assert.equal(
    shareText({ device: "iPhone 15", gpu: 0, gl: 500, ratio: null }),
    "My iPhone 15 scored 500 on WebGL2 (no WebGPU) in Godot. Try yours:",
  );
});

test("share text falls back to computing the ratio when none is given", () => {
  assert.equal(
    shareText({ device: "M2", gpu: 300, gl: 200 }),
    "My M2 scored 300 on WebGPU vs 200 on WebGL2 in Godot (1.5× faster). Try yours:",
  );
});

test("share URL has the spec query parameters, encoded", () => {
  const url = shareUrl({ gpu: 1000, gl: 500, device: "Mac Studio M2 Ultra", browser: "Chrome 131" });
  assert.ok(url.startsWith(`${SHARE_URL}/s?`));

  const parsed = new URL(url);
  assert.equal(parsed.searchParams.get("g"), "1000");
  assert.equal(parsed.searchParams.get("l"), "500");
  assert.equal(parsed.searchParams.get("d"), "Mac Studio M2 Ultra");
  assert.equal(parsed.searchParams.get("b"), "Chrome 131");
  assert.equal(parsed.searchParams.get("v"), "1");

  assert.ok(url.includes("d=Mac%20Studio%20M2%20Ultra"));
  assert.ok(url.includes("b=Chrome%20131"));
});

test("share URL encodes special characters", () => {
  const url = shareUrl({ gpu: 1, gl: 2, device: "A&B C", browser: "Other" });
  assert.ok(url.includes("d=A%26B%20C"));
  assert.equal(new URL(url).searchParams.get("d"), "A&B C");
});

test("share URL caps the device at 60 characters", () => {
  const longName = "A".repeat(MAX_DEVICE_CHARS + 30);
  const url = shareUrl({ gpu: 1, gl: 2, device: longName, browser: "Other" });
  assert.equal(new URL(url).searchParams.get("d").length, MAX_DEVICE_CHARS);
  assert.equal(trimDevice(longName).length, MAX_DEVICE_CHARS);
});

test("intent URLs encode text and put the link in the Bluesky text", () => {
  const text = "My GPU & more, 100% faster";
  const link = "https://example.test/s?g=1&l=2";
  const intents = intentUrls(text, link);

  assert.ok(intents.x.startsWith("https://x.com/intent/post?text="));
  assert.ok(intents.x.includes(`url=${encodeURIComponent(link)}`));
  assert.equal(decodeURIComponent(intents.x.slice("https://x.com/intent/post?text=".length).split("&url=")[0]), text);

  assert.ok(intents.bluesky.startsWith("https://bsky.app/intent/compose?text="));
  assert.equal(
    decodeURIComponent(intents.bluesky.slice("https://bsky.app/intent/compose?text=".length)),
    `${text} ${link}`,
  );
});
