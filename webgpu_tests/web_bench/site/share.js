// Share text, URL and intent links for the web bench. Pure module (no DOM).

import { SHARE_URL } from "./config.js";

export const MAX_DEVICE_CHARS = 60;

function encode(value) {
  return encodeURIComponent(String(value ?? ""));
}

function oneDecimal(value) {
  return Number.isFinite(value) ? value.toFixed(1) : "0.0";
}

export function trimDevice(device) {
  return String(device ?? "")
    .replace(/\s+/g, " ")
    .trim()
    .slice(0, MAX_DEVICE_CHARS);
}

/**
 * Share text (English). When WebGPU is unsupported (gpu score 0) the text says
 * "(no WebGPU)" instead of showing a ratio.
 */
export function shareText({ device, gpu, gl, ratio }) {
  const name = trimDevice(device) || "device";
  const gpuScore = Number(gpu) || 0;
  const glScore = Number(gl) || 0;

  if (gpuScore <= 0) {
    return `My ${name} scored ${glScore} on WebGL2 (no WebGPU) in Godot. Try yours:`;
  }
  if (glScore <= 0) {
    return `My ${name} scored ${gpuScore} on WebGPU in Godot (WebGL2 unavailable). Try yours:`;
  }
  const factor = Number.isFinite(ratio) && ratio > 0 ? ratio : gpuScore / glScore;
  return `My ${name} scored ${gpuScore} on WebGPU vs ${glScore} on WebGL2 in Godot (${oneDecimal(factor)}× faster). Try yours:`;
}

/**
 * SHARE_URL + "/s?g=&l=&d=&b=&v=1", URL-encoded. d is capped at 60 chars.
 * Works without stored data, so people who chose No can share too.
 */
export function shareUrl({ gpu, gl, device, browser }) {
  const query = [
    ["g", String(Math.max(0, Math.round(Number(gpu) || 0)))],
    ["l", String(Math.max(0, Math.round(Number(gl) || 0)))],
    ["d", trimDevice(device)],
    ["b", String(browser ?? "")],
    ["v", "1"],
  ]
    .map(([key, value]) => `${key}=${encode(value)}`)
    .join("&");
  return `${SHARE_URL}/s?${query}`;
}

/** Intent URLs for X and Bluesky. Bluesky takes the URL inside the text. */
export function intentUrls(text, url) {
  const body = String(text ?? "");
  const link = String(url ?? "");
  return {
    x: `https://x.com/intent/post?text=${encode(body)}&url=${encode(link)}`,
    bluesky: `https://bsky.app/intent/compose?text=${encode(`${body} ${link}`)}`,
  };
}
