import test from "node:test";
import assert from "node:assert/strict";

import { SHARE_URL } from "../config.js";
import { shareText, shareUrl, intentUrls, trimDevice, MAX_DEVICE_CHARS } from "../share.js";

test("share text has no WebGL2 wording", () => {
  assert.equal(
    shareText({ device: "RTX 4090", gpu: 1234 }),
    "My RTX 4090 scored 1234 on WebGPU in Godot. Try yours:",
  );
  assert.equal(shareText({ device: "Pixel 8", gpu: 0 }), "My Pixel 8 has no working WebGPU in Godot. Try yours:");
  assert.equal(shareText({ device: "", gpu: 5 }), "My device scored 5 on WebGPU in Godot. Try yours:");
});

test("share URL has the v2 query parameters, without l", () => {
  const url = shareUrl({ gpu: 1000, device: "Mac Studio M2 Ultra", browser: "Chrome 131" });
  assert.ok(url.startsWith(`${SHARE_URL}/s?`));

  const parsed = new URL(url);
  assert.equal(parsed.searchParams.get("g"), "1000");
  assert.equal(parsed.searchParams.get("d"), "Mac Studio M2 Ultra");
  assert.equal(parsed.searchParams.get("b"), "Chrome 131");
  assert.equal(parsed.searchParams.get("v"), "2");
  assert.equal(parsed.searchParams.has("l"), false);

  assert.ok(url.includes("d=Mac%20Studio%20M2%20Ultra"));
  assert.ok(url.includes("b=Chrome%20131"));
});

test("share URL rounds the score and encodes special characters", () => {
  const url = shareUrl({ gpu: 99.6, device: "A&B C", browser: "Other" });
  assert.equal(new URL(url).searchParams.get("g"), "100");
  assert.ok(url.includes("d=A%26B%20C"));
  assert.equal(new URL(url).searchParams.get("d"), "A&B C");
});

test("share URL caps the device at 60 characters", () => {
  const longName = "A".repeat(MAX_DEVICE_CHARS + 30);
  const url = shareUrl({ gpu: 1, device: longName, browser: "Other" });
  assert.equal(new URL(url).searchParams.get("d").length, MAX_DEVICE_CHARS);
  assert.equal(trimDevice(longName).length, MAX_DEVICE_CHARS);
});

test("intent URLs encode text and put the link in the Bluesky text", () => {
  const text = "My GPU & more, 100% faster";
  const link = "https://example.test/s?g=1&v=2";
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
