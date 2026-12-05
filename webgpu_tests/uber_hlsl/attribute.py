"""Match name-preserving Dawn HLSL dumps to captured shader modules and requests.

Run extract.py with --indexed first. Pass the WGSL sidecar from dump.mjs.
The output retains every structurally compatible request. Async console order
cannot identify which equivalent request emitted an individual dump.
"""

import argparse
import hashlib
import json
import re
from collections import Counter, defaultdict
from pathlib import Path


STAGES = {"vs": ("vertex", 0), "ps": ("fragment", 1), "cs": ("compute", 4)}
REGISTER = re.compile(r"\b(\w+)\s*:\s*register\([tsbu]\d+(?:,\s*space(\d+))?\)")
BINDING = re.compile(r"@group\((\d+)\)\s*@binding\(\d+\)\s*var(?:<[^>]*>)?\s+(\w+)")
WGSL_FUNCTION = re.compile(r"\bfn (\w+)\(")
HLSL_FUNCTION = re.compile(r"^(?:\w+\s+)+(\w+)\(", re.M)
MODEL = re.compile(r'!\d+ = !\{!"(vs|ps|cs)", i32')
MATERIAL_EXTENT = re.compile(r"\buint4 material\[(\d+)\];")
SPIRV_NAME = re.compile(r"\b_\d+\b")


def fnv(text):
    """Match probe.js's FNV-1a over UTF-16 code units."""
    data = text.encode("utf-16-le")
    h = 0x811C9DC5
    for i in range(0, len(data), 2):
        h = ((h ^ (data[i] | data[i + 1] << 8)) * 0x01000193) & 0xFFFFFFFF
    return f"{h:08x}"


def read_dump(path):
    source, marker, metadata = path.read_bytes().decode("utf-8").partition("/* DXC compile flags */")
    model = MODEL.search(metadata)
    if not marker or not model:
        raise ValueError(f"no DXC flags or shader model in {path}")
    return source, model[1]


def hlsl_interface(text):
    result = []
    for name in ("main_inputs", "main_outputs"):
        members = struct_body(text, name)
        result.append(frozenset(re.findall(r"SPIRV_Cross_(?:Input|Output)_(\w+)\s*:\s*(\w+)", members)))
    return tuple(result)


def struct_body(text, name):
    body = re.search(r"\bstruct " + name + r"\s*\{([^}]+)\}", text)
    return body[1] if body else ""


def wgsl_interface(text, stage):
    semantics = {
        "position": "SV_Position",
        "front_facing": "SV_IsFrontFace",
        "instance_index": "SV_InstanceID",
        "vertex_index": "SV_VertexID",
        "sample_index": "SV_SampleIndex",
        "sample_mask": "SV_Coverage",
        "frag_depth": "SV_Depth",
    }
    result = []
    for side in ("Input", "Output"):
        body = struct_body(text, "SPIRV_Cross_" + side)
        prefix = "SV_Target" if stage == "ps" and side == "Output" else "TEXCOORD"
        locs = re.findall(r"@location\((\d+)\)[^\n]*?\b(\w+)\s*:", body)
        builtins = re.findall(r"@builtin\((\w+)\)[^\n]*?\b(\w+)\s*:", body)
        result.append(frozenset([(name, prefix + loc) for loc, name in locs] +
                                [(name, semantics.get(key, key)) for key, name in builtins]))
    return tuple(result)


def material_layout(text):
    """Compute slots for the scalar/vector MaterialUniforms in this corpus."""
    body = struct_body(text, "MaterialUniforms")
    fields = re.findall(r"(\w+)\s*:\s*([^,\n]+)", body)
    size = 0
    slots = set()
    for name, ty in fields:
        vector = re.fullmatch(r"vec([234])[fiu]", ty.strip())
        if ty.strip() in {"f32", "i32", "u32"}:
            width = 1
        elif vector:
            width = int(vector[1])
        else:
            return None
        align = 4 if width == 3 else width
        size = (size + align - 1) // align * align
        if re.search(r"\bmaterial\." + name + r"\b", text):
            slots.add(size // 4)
        size += width
    return (size + 3) // 4, slots


def uber_kind(label):
    match = re.fullmatch(r"pipe#\d+:SceneForwardClusteredShaderRD:(\d+)", label)
    if not match:
        return "other"
    version = int(match[1])
    if 9 <= version <= 17:
        return "uber-depth"
    if version >= 18 and version % 2:
        return "uber-color"
    return "specialized"


def load_requests(directory, sidecar):
    modules = {}
    requests = defaultdict(list)
    for line in (directory / "items.jsonl").read_text(encoding="utf-8").splitlines():
        probe = json.loads(line).get("probe")
        if not probe:
            continue
        if probe["method"] == "createShaderModule":
            modules[probe["id"]] = probe
        elif probe["method"].startswith("createRenderPipeline"):
            for stage in ("vs", "ps"):
                field, _ = STAGES[stage]
                desc = probe[field]
                if desc and desc.get("module") in modules:
                    module = modules[desc["module"]]
                    requests[stage, module["hash"]].append((module, probe))
    wgsl = json.loads(sidecar.read_text(encoding="utf-8"))
    for h in {key[1] for key in requests}:
        if h not in wgsl or fnv(wgsl[h]) != h:
            raise ValueError(f"missing or mismatched WGSL source for {h}")
    return wgsl, requests


def match_modules(text, stage, signatures):
    interface = hlsl_interface(text)
    resources = {(name.removeprefix("cbuffer_"), int(space or 0)) for name, space in REGISTER.findall(text)
                 if not name.startswith("cbuffer_tint_")}
    funcs = set(HLSL_FUNCTION.findall(text))
    slots = {int(slot) for slot in re.findall(r"\bmaterial\[(\d+)u\]", text)}
    extent = MATERIAL_EXTENT.search(text)
    layout = (int(extent[1]) if extent else 0, slots)
    runtime_word = bool(re.search(r"\bdraw_call\.Load\(\(?20u\b", text))
    candidates = []
    for h, signature in signatures.items():
        inputs_outputs, bindings, _, material, override, _ = signature
        if inputs_outputs != interface or bindings != resources:
            continue
        if stage == "vs" and material is not None and material != layout:
            continue
        # Forward+ vertex modules with override 1 bake sc_packed_1. Uber
        # modules load that word (byte 20) through the draw-call ring.
        if override is not None and override == runtime_word:
            continue
        candidates.append(h)
    if candidates:
        # Reject modules missing any preserved source function present in HLSL.
        source_funcs = set().union(*(signatures[h][2] for h in candidates))
        candidates = [h for h in candidates if funcs & source_funcs <= signatures[h][2]]
    if len(candidates) > 1:
        # A generated SPIR-V name that survives translation and is exclusive to
        # one candidate can establish provenance. Keep ties and mixed evidence.
        names = set(SPIRV_NAME.findall(text))
        witnesses = Counter(name for h in candidates for name in signatures[h][5])
        supported = [h for h in candidates if any(witnesses[n] == 1 for n in names & signatures[h][5])]
        if len(supported) == 1:
            candidates = supported
    return sorted(candidates)


def attribute(directory, sidecar):
    wgsl, requests = load_requests(directory, sidecar)
    signatures = defaultdict(dict)
    for (stage, h), refs in requests.items():
        text = wgsl[h]
        entry, stage_id = STAGES[stage]
        if not any(module["label"].endswith(f":stg{stage_id}") for module, _ in refs):
            continue
        if not any(re.search(r"@" + entry + r"\s+fn " + re.escape(pipe[entry]["entryPoint"]) + r"\(", text)
                   for _, pipe in refs):
            continue
        bindings = {(name, int(group)) for group, name in BINDING.findall(text)}
        funcs = set(WGSL_FUNCTION.findall(text)) - {"main"}
        # SPIRV-Cross emits sc_packed_1 as a function in uber mode.
        override = None
        if stage == "vs" and any(uber_kind(pipe["label"]) != "other" for _, pipe in refs):
            override = bool(re.search(r"\boverride pso_sc_packed_1\b", text))
        signatures[stage][h] = (wgsl_interface(text, stage), bindings, funcs, material_layout(text), override,
                                set(SPIRV_NAME.findall(text)))

    records = []
    for row in map(json.loads, (directory / "items.jsonl").read_text(encoding="utf-8").splitlines()):
        if row["kind"] != "hlsl":
            continue
        file = row["file"]
        text, stage = read_dump(directory / file)
        hashes = match_modules(text, stage, signatures[stage])
        pipes = {pipe["seq"]: pipe for h in hashes for _, pipe in requests[stage, h]}
        labels = sorted({pipe["label"] for pipe in pipes.values()})
        kinds = sorted({uber_kind(label) for label in labels})
        kind = "unresolved"
        if len(kinds) == 1:
            kind = kinds[0]
        elif kinds == ["uber-color", "uber-depth"]:
            kind = "uber"
        records.append(dict(file=file, stage=stage, sha=hashlib.sha256(text.encode()).hexdigest(),
                            module_hashes=hashes, labels=labels, requests=sorted(pipes),
                            kinds=kinds, kind=kind))
    return records, requests


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path)
    parser.add_argument("wgsl", type=Path)
    args = parser.parse_args()
    records, requests = attribute(args.directory, args.wgsl)
    (args.directory / "attribution.json").write_text(json.dumps(records, indent=2) + "\n", encoding="utf-8")
    print("Pipeline requests:", dict(Counter(
        uber_kind(label) for _, label in
        {(p["seq"], p["label"]) for pairs in requests.values() for _, p in pairs}
    )))
    counts = Counter((r["kind"], r["stage"]) for r in records)
    for kind, stage in sorted(counts):
        group = [r for r in records if r["kind"] == kind and r["stage"] == stage]
        print(f"{kind:12} {stage} {len(group):3} dumps, {len({r['sha'] for r in group}):2} texts, "
              f"{sum(len(r['module_hashes']) == 1 for r in group):3} unique module matches")


if __name__ == "__main__":
    main()
