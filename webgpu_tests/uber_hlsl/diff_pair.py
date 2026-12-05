"""Compare captured HLSL source and count equivalence under targeted edits."""

import argparse
import difflib
import itertools
import json
import re
from collections import Counter
from pathlib import Path

from attribute import read_dump, struct_body


def registers(text):
    return re.sub(r"(register\(\s*[tsbu])\d+", r"\g<1>#", text)


def renumber(text, pattern, prefix):
    names = {}
    return re.sub(pattern, lambda m: names.setdefault(m[0], f"{prefix}{len(names)}"), text)


def generated_names(text):
    # Keep equality and all uses of each SPIRV-Cross temporary, including modf
    # results whose names carry a suffix. Source/material identifiers stay intact.
    return renumber(text, r"\b_\d+(?:_modf)?\b", "__id")


def unused_inputs(text):
    """Remove unused user inputs and only the glue that copies them."""
    body = struct_body(text, "main_inputs")
    attrs = re.findall(r"SPIRV_Cross_Input_(\w+)\s*:\s*TEXCOORD\d+", body)
    for attr in attrs:
        # SPIRV-Cross stores the entry input in a static before calling the
        # original shader. Only original-body reads distinguish meaningful inputs.
        copies = set(re.findall(r"^  (\w+) = stage_input\." + attr + r";$", text, re.M))
        if copies != {attr}:
            continue
        bare = re.compile(r"\b" + attr + r"\b")
        declarations = re.compile(r"^ *(?:static )?\w+ " + attr + r"(?:;| = .*;)$")
        copy = f"  {attr} = stage_input.{attr};"
        if any(bare.search(line) and not declarations.fullmatch(line) and line != copy
               for line in text.splitlines()):
            continue
        text = "\n".join(line for line in text.split("\n") if not (
            declarations.fullmatch(line) or line == copy or
            re.search(r"\bSPIRV_Cross_Input_" + attr + r"\s*:\s*TEXCOORD", line)
        ))
        text = re.sub(r"\binputs\.SPIRV_Cross_Input_" + attr + r", ", "", text)
    return text


def material_extent(text):
    return re.sub(r"\buint4 material\[\d+\];", "uint4 material[#];", text)


def material_slots(text):
    return renumber(text, r"(?<=\bmaterial\[)\d+(?=u\])", "#")


def sampler_choice(text):
    # Model a common logical sampler slot with per-material bind group state
    # only for shaders that use exactly one of these two filtering modes.
    anisotropic = "SAMPLER_LINEAR_WITH_MIPMAPS_ANISOTROPIC_REPEAT"
    linear = "SAMPLER_LINEAR_WITH_MIPMAPS_REPEAT"
    if (anisotropic in text) == (linear in text):
        return text
    return re.sub(
        r"SamplerState MATERIAL_FILTER : register\(s\d+, space1\);",
        "SamplerState MATERIAL_FILTER : register(s#, space1);",
        text.replace(anisotropic, "MATERIAL_FILTER").replace(linear, "MATERIAL_FILTER"),
    )


def facing_branch(text):
    # Model making DO_SIDE_CHECK a runtime option. Preserve all front-face
    # inputs, including the separate per-draw cull logic.
    text = text.replace("  if (!(gl_FrontFacing)) {\n    normal_highp = -(normal_highp);\n  }\n", "")
    line = "static bool gl_FrontFacing = false;\n"
    if line in text:
        text = line + text.replace(line, "", 1)
    return text


NORMALIZATIONS = {
    "register slots": (registers,),
    "unused user inputs": (unused_inputs,),
    "SPIRV-Cross names": (generated_names,),
    "material extent": (material_extent,),
    "material extent + slots": (material_extent, material_slots),
    "sampler selection": (sampler_choice,),
    "facing branch": (facing_branch,),
}


def normalized(text, transforms):
    for transform in transforms:
        text = transform(text)
    return text


def counts(directory, records):
    groups = {}
    for stage in ("ps", "vs"):
        files = [r["file"] for r in records if r["stage"] == stage and r["kind"].startswith("uber")]
        texts = [read_dump(directory / file)[0] for file in files]
        groups[stage] = dict(zip(texts, files))
        print(f"Uber {stage}: {len(files)} dumps, {len(groups[stage])} exact texts")
    joint = tuple(dict.fromkeys(itertools.chain.from_iterable(NORMALIZATIONS.values())))
    measures = dict(NORMALIZATIONS, **{
        "unused inputs + names": (unused_inputs, generated_names),
        "extent + slots + names": (material_extent, material_slots, generated_names),
        "facing branch + names": (facing_branch, generated_names),
        "all above": joint,
    })
    for label, transforms in measures.items():
        print(label, *(len({normalized(t, transforms) for t in groups[s]}) for s in ("ps", "vs")))
    return groups


def print_diff(first, second, lines, canonical_names=False):
    name_a, text_a = first
    name_b, text_b = second
    if canonical_names:
        text_a, text_b = generated_names(text_a), generated_names(text_b)
    diff = list(difflib.unified_diff(text_a.splitlines(), text_b.splitlines(),
                                     name_a, name_b, n=0, lineterm=""))
    print(f"{name_a} vs {name_b} ({len(diff)} diff lines)")
    for line in diff[:lines]:
        print(line)
    if len(diff) > lines:
        print("...")


def stage_counts(directory):
    grouped = {stage: [] for stage in ("ps", "vs", "cs")}
    for path in sorted((directory / "hlsl").glob("*.hlsl")):
        text, stage = read_dump(path)
        grouped[stage].append(text)
    for stage, dumps in grouped.items():
        print(f"{stage}: {len(dumps)} dumps, {len(set(dumps))} exact texts")


def print_closest(groups, count, lines):
    for stage, group in groups.items():
        keys = [(file, text, Counter(generated_names(text).splitlines())) for text, file in group.items()]
        pairs = sorted(itertools.combinations(keys, 2), key=lambda p: (
            sum((p[0][2] - p[1][2]).values()) + sum((p[1][2] - p[0][2]).values())
        ))
        print(stage)
        for a, b in pairs[:count]:
            print_diff(a[:2], b[:2], lines, canonical_names=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--module", help="diff exact texts attributed to one WGSL hash")
    mode.add_argument("--files", nargs=2, help="diff two explicit dump paths relative to the directory")
    mode.add_argument("--counts", action="store_true", help="count attributed ubershader equivalence groups")
    mode.add_argument("--stage-counts", action="store_true", help="count raw dumps by DXIL shader model")
    parser.add_argument("--stage", choices=("ps", "vs"), help="limit --module to one stage")
    parser.add_argument("--closest", type=int, default=0, help="with --counts, inspect N closest pairs per stage")
    parser.add_argument("--lines", type=int, default=60)
    args = parser.parse_args()
    if args.stage_counts:
        stage_counts(args.directory)
        return
    if args.files:
        pairs = [(file, read_dump(args.directory / file)[0]) for file in args.files]
        print_diff(*pairs, args.lines)
        return

    records = json.loads((args.directory / "attribution.json").read_text(encoding="utf-8"))
    if args.counts:
        groups = counts(args.directory, records)
        if args.closest:
            print_closest(groups, args.closest, args.lines)
        return

    files = {r["sha"]: r["file"] for r in records if args.module in r["module_hashes"]
             and (not args.stage or r["stage"] == args.stage)}
    if not files:
        parser.error(f"no dumps matched module {args.module}")
    pairs = [(file, read_dump(args.directory / file)[0]) for file in files.values()]
    if len(pairs) == 1:
        print(f"{pairs[0][0]} is the only distinct text for {args.module}")
    for other in pairs[1:]:
        print_diff(pairs[0], other, args.lines)


if __name__ == "__main__":
    main()
