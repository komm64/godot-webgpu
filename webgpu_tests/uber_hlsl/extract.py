"""Extract Dawn dump_shaders messages from dump.mjs CDP events.

python extract.py EVENTS_JSONL NEW_DIRECTORY [--indexed]

With --indexed, also accepts a browser --enable-logging=stderr log
(INFO:CONSOLE messages). Writes hlsl/NNNNN.hlsl, wgsl/NNNNN.wgsl (Dawn's own
"// Dumped WGSL" input copies), and items.jsonl with one record per message:
{"n", "kind": "hlsl"|"wgsl"|"probe"|"text", "file"?, "sha"?, "probe"?, "text"?}.
"""

import argparse
import hashlib
import json
import re
from pathlib import Path

HLSL = "/* Dumped generated HLSL */"
WGSL = "// Dumped WGSL:"


def messages_from_events(path):
    with path.open(encoding="utf-8") as events:
        for line in events:
            event = json.loads(line)
            params = event.get("params", {})
            if event.get("method") == "Log.entryAdded":
                texts = [params["entry"]["text"]]
            elif event.get("method") == "Runtime.consoleAPICalled":
                texts = [" ".join(str(a.get("value", "")) for a in params["args"])]
            else:
                continue
            yield from texts


def messages_from_log(path):
    start = re.compile(r'^\[[^\]]*:INFO:CONSOLE[^\]]*\] "(.*)$')
    end = re.compile(r'^(.*)", source: .* \(\d+\)$')
    current = None
    with path.open(encoding="utf-8", errors="replace") as log:
        for raw in log:
            line = raw.rstrip("\r\n")
            if current is None:
                m = start.match(line)
                if not m:
                    continue
                current = []
                line = m.group(1)
            m = end.match(line)
            if m:
                current.append(m.group(1))
                yield "\n".join(current)
                current = None
            else:
                current.append(line)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("source", type=Path)
    parser.add_argument("new_directory", type=Path)
    parser.add_argument("--indexed", action="store_true", help="index HLSL, WGSL and probe messages")
    args = parser.parse_args()
    out = args.new_directory
    out.mkdir()
    if not args.indexed:
        extract_flat(args.source, out)
        return
    (out / "hlsl").mkdir()
    (out / "wgsl").mkdir()
    reader = messages_from_events if args.source.suffix == ".jsonl" else messages_from_log
    counts = {"hlsl": 0, "wgsl": 0, "probe": 0, "text": 0}
    with (out / "items.jsonl").open("w", encoding="utf-8") as items:
        for n, text in enumerate(reader(args.source)):
            item = {"n": n}
            for kind, header in (("hlsl", HLSL), ("wgsl", WGSL)):
                if text.startswith(header):
                    body = re.sub(r"^\r?\n", "", text[len(header):], count=1)
                    name = f"{kind}/{n:05}.{kind}"
                    (out / name).write_bytes(body.encode("utf-8"))
                    item.update(kind=kind, file=name, sha=hashlib.sha256(body.encode()).hexdigest()[:16])
                    break
            else:
                if text.startswith("WEBGPU_PROBE "):
                    item.update(kind="probe", probe=json.loads(text[len("WEBGPU_PROBE "):]))
                else:
                    item.update(kind="text", text=text[:300])
            counts[item["kind"]] += 1
            items.write(json.dumps(item) + "\n")
    print(json.dumps(counts))
    if not counts["hlsl"]:
        raise SystemExit("no HLSL dumps found")


def extract_flat(source, out):
    header = re.compile(r"Dumped generated HLSL[^\r\n]*\r?\n")
    count = 0
    with source.open(encoding="utf-8") as events:
        for line_no, line in enumerate(events, 1):
            event = json.loads(line)
            params = event["params"]
            if event["method"] == "Log.entryAdded":
                messages = [params["entry"]["text"]]
            elif event["method"] == "Runtime.consoleAPICalled":
                messages = [arg["value"] for arg in params["args"] if arg["type"] == "string"]
            else:
                continue
            for index, message in enumerate(messages):
                match = header.search(message)
                if match and message[match.end():].strip():
                    path = out / f"{line_no:06}-{index}.hlsl"
                    path.write_bytes(message[match.end():].encode("utf-8"))
                    count += 1
    print(f"{count} HLSL messages extracted")
    if not count:
        raise SystemExit(1)


if __name__ == "__main__":
    main()
