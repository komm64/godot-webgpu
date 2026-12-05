"""Extract complete, single-message Dawn dumps from dump.mjs JSONL."""

import argparse
import json
import re
from pathlib import Path


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("events", type=Path)
    parser.add_argument("new_directory", type=Path)
    args = parser.parse_args()
    args.new_directory.mkdir()
    header = re.compile(r"Dumped generated HLSL[^\r\n]*\r?\n")
    count = 0
    with args.events.open(encoding="utf-8") as events:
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
                    path = args.new_directory / f"{line_no:06}-{index}.hlsl"
                    path.write_bytes(message[match.end():].encode("utf-8"))
                    count += 1
    print(f"{count} HLSL messages extracted")
    if not count:
        raise SystemExit(1)


if __name__ == "__main__":
    main()
