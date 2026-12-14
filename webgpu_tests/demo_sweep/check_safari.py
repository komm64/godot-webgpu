#!/usr/bin/env python3
"""Run one exported demo in Safari through safaridriver (W3C WebDriver).

check.mjs drives Chrome over CDP; Safari has no CDP, so this runner talks to
safaridriver, reads the page state the injected sweep hook records, and
screenshots the viewport. Safari has no console access, so the hook in
index.html collects GPU validation errors and uncaught exceptions itself.

Prints one JSON object as the last line (sweep.py parses it).
"""

from __future__ import annotations

import argparse
import base64
import json
import pathlib
import struct
import sys
import time
import urllib.error
import urllib.request
import zlib

STATE_JS = """
const s = window.__sweep;
if (!s) return { ready: false };
const c = document.querySelector('canvas');
return {
  ready: true,
  frames: s.frames || 0,
  stableFrames: s.stableFrames || 0,
  rafCalls: s.rafCalls || 0,
  log: (s.log || []).slice(-40),
  visibility: document.visibilityState,
  status: (document.getElementById('status-notice') || {}).innerText || '',
  firstFrame: s.firstFrame === null ? null : s.firstFrame,
  gpu: (s.gpu || []).slice(0, 8),
  js: (s.js || []).slice(0, 8),
  webgpu: !!(navigator.gpu && navigator.gpu.requestAdapter),
  canvas: c ? [c.width, c.height] : null,
  title: document.title,
};
"""


class WebDriver:
    def __init__(self, port: int) -> None:
        self.base = f"http://127.0.0.1:{port}"
        self.session: str | None = None

    def _call(self, method: str, path: str, body: dict | None = None) -> dict:
        data = None if body is None else json.dumps(body).encode("utf-8")
        req = urllib.request.Request(self.base + path, data=data, method=method)
        req.add_header("Content-Type", "application/json")
        try:
            with urllib.request.urlopen(req, timeout=60) as resp:
                payload = json.loads(resp.read().decode("utf-8"))
        except urllib.error.HTTPError as exc:
            text = exc.read().decode("utf-8", "replace")
            raise RuntimeError(f"WebDriver {method} {path} -> {exc.code}: {text[:300]}") from None
        value = payload.get("value")
        if isinstance(value, dict) and value.get("error"):
            raise RuntimeError(f"WebDriver {method} {path}: {value}")
        return value if isinstance(value, dict) else {"value": value}

    def start(self, extra_caps: dict | None = None) -> None:
        caps = {"browserName": "safari", **(extra_caps or {})}
        value = self._call("POST", "/session", {"capabilities": {"alwaysMatch": caps}})
        self.session = value.get("sessionId")
        if not self.session:
            raise RuntimeError(f"no sessionId in {value}")
        try:
            self._call("POST", f"/session/{self.session}/window/rect",
                       {"width": 1024, "height": 640})
        except RuntimeError:
            pass

    def get(self, url: str) -> None:
        self._call("POST", f"/session/{self.session}/url", {"url": url})

    def execute(self, script: str) -> dict:
        value = self._call("POST", f"/session/{self.session}/execute/sync",
                           {"script": script, "args": []})
        return value.get("value", value) if isinstance(value, dict) else value

    def screenshot(self) -> bytes:
        value = self._call("GET", f"/session/{self.session}/screenshot")
        b64 = value.get("value") if isinstance(value, dict) else value
        return base64.b64decode(b64)

    def quit(self) -> None:
        if self.session:
            try:
                self._call("DELETE", f"/session/{self.session}")
            except (RuntimeError, urllib.error.URLError):
                pass
            self.session = None


def png_sd(data: bytes, step: int = 2) -> tuple[float, int, int]:
    """Mean-removed pixel standard deviation of a non-interlaced 8-bit PNG."""
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise ValueError("not a PNG")
    pos = 8
    idat = bytearray()
    width = height = depth = color = interlace = 0
    while pos < len(data):
        (length,) = struct.unpack(">I", data[pos:pos + 4])
        kind = data[pos + 4:pos + 8]
        chunk = data[pos + 8:pos + 8 + length]
        pos += 12 + length
        if kind == b"IHDR":
            width, height, depth, color, _c, _f, interlace = struct.unpack(">IIBBBBB", chunk)
        elif kind == b"IDAT":
            idat += chunk
        elif kind == b"IEND":
            break
    if depth != 8 or interlace != 0 or color not in (2, 6):
        raise ValueError(f"unsupported PNG (depth={depth}, color={color}, interlace={interlace})")
    channels = 3 if color == 2 else 4
    stride = width * channels
    raw = zlib.decompress(bytes(idat))
    prev = bytearray(stride)
    total = total2 = 0
    count = 0
    offset = 0
    for _y in range(height):
        filter_type = raw[offset]
        offset += 1
        line = bytearray(raw[offset:offset + stride])
        offset += stride
        if filter_type == 1:
            for x in range(channels, stride):
                line[x] = (line[x] + line[x - channels]) & 0xFF
        elif filter_type == 2:
            for x in range(stride):
                line[x] = (line[x] + prev[x]) & 0xFF
        elif filter_type == 3:
            for x in range(stride):
                left = line[x - channels] if x >= channels else 0
                line[x] = (line[x] + ((left + prev[x]) >> 1)) & 0xFF
        elif filter_type == 4:
            for x in range(stride):
                left = line[x - channels] if x >= channels else 0
                up = prev[x]
                corner = prev[x - channels] if x >= channels else 0
                p = left + up - corner
                pa, pb, pc = abs(p - left), abs(p - up), abs(p - corner)
                if pa <= pb and pa <= pc:
                    predictor = left
                elif pb <= pc:
                    predictor = up
                else:
                    predictor = corner
                line[x] = (line[x] + predictor) & 0xFF
        prev = line
        for x in range(0, width, step):
            i = x * channels
            luma = 0.2126 * line[i] + 0.7152 * line[i + 1] + 0.0722 * line[i + 2]
            total += luma
            total2 += luma * luma
            count += 1
    mean = total / count
    return (max(0.0, total2 / count - mean * mean)) ** 0.5, width, height


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--port", type=int, default=4444)
    parser.add_argument("--url", required=True)
    parser.add_argument("--seconds", type=float, default=15)
    parser.add_argument("--max-seconds", type=float, default=120)
    parser.add_argument("--shot", required=True)
    args = parser.parse_args()

    result = {
        "first_frame_ms": None,
        "frames": 0,
        "gpu_errors": 0,
        "js_errors": 1,
        "env_errors": 0,
        "warnings": 0,
        "first_errors": [],
        "shot": None,
        "sd": None,
        "canvas": None,
        "webgpu": False,
    }
    driver = WebDriver(args.port)
    try:
        driver.start()
        driver.get(args.url)

        started = time.monotonic()
        state: dict = {}
        while time.monotonic() - started < args.max_seconds:
            state = driver.execute(STATE_JS)
            if not isinstance(state, dict):
                raise RuntimeError(f"bad state from page: {state!r}")
            if state.get("frames"):
                break
            time.sleep(0.5)

        if state.get("frames"):
            time.sleep(args.seconds)
            state = driver.execute(STATE_JS)

        result["webgpu"] = bool(state.get("webgpu"))
        result["frames"] = int(state.get("frames") or 0)
        result["stable_frames"] = int(state.get("stableFrames") or 0)
        result["first_frame_ms"] = (
            round(float(state["firstFrame"])) if state.get("firstFrame") is not None else None
        )
        result["canvas"] = state.get("canvas")
        result["gpu_errors"] = len(state.get("gpu") or [])
        js_problems = list(state.get("js") or [])
        result["js_errors"] = len(js_problems)
        result["first_errors"] = [str(e)[:300] for e in (state.get("gpu") or []) + js_problems][:5]

        if not state.get("webgpu"):
            result["first_errors"].insert(0, "navigator.gpu is unavailable in this Safari")
        if result["frames"] == 0:
            result["first_errors"].insert(0, "the page never drew a frame")
            hints = [f"rAF calls={state.get('rafCalls')} visibility={state.get('visibility')}"]
            if state.get("status"):
                hints.append(f"status: {state['status']}")
            hints += list(state.get("log") or [])[-2:]
            result["first_errors"][1:1] = [str(h)[:300] for h in hints]
        if not state.get("canvas"):
            result["first_errors"].insert(0, "no canvas element")

        png = driver.screenshot()
        shot_path = pathlib.Path(args.shot)
        shot_path.parent.mkdir(parents=True, exist_ok=True)
        shot_path.write_bytes(png)
        shot_path.with_suffix(".state.json").write_text(json.dumps(state, indent=1), encoding="utf-8")
        sd, _w, _h = png_sd(png)
        result["sd"] = round(sd, 3)
        result["shot"] = str(shot_path)
        if sd < 0.5:
            result["js_errors"] += 1
            result["first_errors"].append(
                f"Viewport is blank (one color) after the run (sd={sd:.2f})"
            )
        result["first_errors"] = result["first_errors"][:8]
    except Exception as exc:  # noqa: BLE001 - the runner turns any failure into JSON
        result["js_errors"] = max(1, int(result["js_errors"]))
        result["first_errors"] = [f"{type(exc).__name__}: {exc}"[:300]]
    finally:
        driver.quit()

    print(json.dumps(result))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
