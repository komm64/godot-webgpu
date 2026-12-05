"""Count exact HLSL texts in a stage-specific selection of extracted dump files."""

import argparse
import hashlib
import re
from collections import defaultdict
from pathlib import Path


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path)
    parser.add_argument("--glob", default="*.hlsl")
    args = parser.parse_args()
    groups = defaultdict(list)
    sampler_normalized = set()
    for path in sorted(args.directory.glob(args.glob)):
        source = path.read_bytes()
        if not source:
            parser.error(f"empty HLSL file: {path}")
        groups[hashlib.sha256(source).hexdigest()].append(path.name)
        sampler_normalized.add(re.sub(rb"\b(register\s*\(\s*s)\d+\b", rb"\g<1>#", source))
    if not groups:
        parser.error("no HLSL files matched")
    for digest, names in groups.items():
        print(digest, *names)
    print(f"{sum(map(len, groups.values()))} texts, {len(groups)} exact groups, "
          f"{len(sampler_normalized)} after normalizing sampler slots")


if __name__ == "__main__":
    main()
