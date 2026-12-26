#!/usr/bin/env python3
"""Report what navigator.gpu.requestAdapter() gives in Safari (macOS or the
iOS Simulator) through safaridriver. Prints one JSON line; exits 0.

Usage: probe_webgpu_safari.py --url http://127.0.0.1:8000/ [--ios-sim iPad]
"""

import argparse
import json
import pathlib
import sys

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
from check_safari import WebDriver  # noqa: E402

PROBE_JS = """
const done = arguments[arguments.length - 1];
(async () => {
  const out = { ua: navigator.userAgent, gpu: !!navigator.gpu, secure: isSecureContext };
  if (!navigator.gpu) return out;
  for (const opts of [undefined, { powerPreference: 'low-power' }, { powerPreference: 'high-performance' }]) {
    try {
      const a = await navigator.gpu.requestAdapter(opts);
      out[JSON.stringify(opts || {})] = a ? {
        info: a.info ? { vendor: a.info.vendor, architecture: a.info.architecture, device: a.info.device, description: a.info.description } : null,
        features: [...a.features].slice(0, 30),
        maxTextureDimension2D: a.limits.maxTextureDimension2D,
      } : null;
    } catch (e) {
      out[JSON.stringify(opts || {})] = 'throw: ' + e;
    }
  }
  return out;
})().then(done, (e) => done('error: ' + e));
"""


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, default=4444)
    ap.add_argument("--url", required=True)
    ap.add_argument("--ios-sim", default="", help="device type, e.g. iPad or iPhone")
    args = ap.parse_args()

    caps = {}
    if args.ios_sim:
        caps = {"platformName": "iOS", "safari:useSimulator": True, "safari:deviceType": args.ios_sim}
    driver = WebDriver(args.port)
    try:
        driver.start(caps)
        driver.get(args.url)
        value = driver._call("POST", f"/session/{driver.session}/execute/async",
                             {"script": PROBE_JS, "args": []})
        result = value.get("value", value) if isinstance(value, dict) else value
    except Exception as exc:  # noqa: BLE001
        result = {"error": f"{type(exc).__name__}: {exc}"[:500]}
    finally:
        driver.quit()
    print(json.dumps({"target": args.ios_sim or "macOS", "result": result}))
    return 0


if __name__ == "__main__":
    sys.exit(main())
