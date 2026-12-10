// Share text, URL and intent links for the web bench. Pure module (no DOM).
// WebGPU only: the URL carries a single total score.

import { SHARE_URL } from "./config.js";

export const MAX_DEVICE_CHARS = 60;

function encode(value) {
  return encodeURIComponent(String(value ?? ""));
}

export function trimDevice(device) {
  return String(device ?? "")
    .replace(/\s+/g, " ")
    .trim()
    .slice(0, MAX_DEVICE_CHARS);
}

/** Share text (English). A total of 0 means WebGPU did not work here. */
export function shareText({ device, gpu }) {
  const name = trimDevice(device) || "device";
  const score = Number(gpu) || 0;
  if (score <= 0) {
    return `My ${name} has no working WebGPU in Godot. Try yours:`;
  }
  return `My ${name} scored ${score} on WebGPU in Godot. Try yours:`;
}

/**
 * SHARE_URL + "/s?g=&d=&b=&v=2", URL-encoded. d is capped at 60 chars.
 * Works without stored data, so people who chose No can share too.
 */
export function shareUrl({ gpu, device, browser }) {
  const query = [
    ["g", String(Math.max(0, Math.round(Number(gpu) || 0)))],
    ["d", trimDevice(device)],
    ["b", String(browser ?? "")],
    ["v", "2"],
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
