#!/usr/bin/env python3
"""WebGPU binding limit audit over Godot ShaderRD cache files (*.cache)."""

from __future__ import annotations

import argparse
import csv
import json
import re
import struct
import sys
import tempfile
from dataclasses import asdict, dataclass, field
from pathlib import Path
from typing import Iterable

CACHE_MAGIC = b"GDSC"
CACHE_VERSION = 4
CONTAINER_MAGIC = 0x43535247  # "GRSC"
CONTAINER_MAX_VERSION = 2
VULKAN_FORMAT = 0x43565053  # "SPVC"
PUSH_CONSTANT_GROUP = 3

PIPELINE_TYPES: dict[int, str] = {
    0: "rasterization",
    1: "compute",
    2: "raytracing",
}

SHADER_STAGES: dict[int, str] = {
    0: "vertex",
    1: "fragment",
    2: "tessellation_control",
    3: "tessellation_evaluation",
    4: "compute",
    5: "raygen",
    6: "any_hit",
    7: "closest_hit",
    8: "miss",
    9: "intersection",
}

UNIFORM_TYPES: dict[int, str] = {
    0: "SAMPLER",
    1: "SAMPLER_WITH_TEXTURE",
    2: "TEXTURE",
    3: "IMAGE",
    4: "TEXTURE_BUFFER",
    5: "SAMPLER_WITH_TEXTURE_BUFFER",
    6: "IMAGE_BUFFER",
    7: "UNIFORM_BUFFER",
    8: "STORAGE_BUFFER",
    9: "INPUT_ATTACHMENT",
    10: "UNIFORM_BUFFER_DYNAMIC",
    11: "STORAGE_BUFFER_DYNAMIC",
    12: "ACCELERATION_STRUCTURE",
}

BUFFER_BLOCK_UNIFORM_TYPES = frozenset({7, 8, 10, 11})

DEFAULT_LIMITS: dict[str, int] = {
    "maxBindGroups": 4,
    "maxBindingsPerBindGroup": 1000,
    "maxDynamicUniformBuffersPerPipelineLayout": 8,
    "maxDynamicStorageBuffersPerPipelineLayout": 4,
    "maxSampledTexturesPerShaderStage": 16,
    "maxSamplersPerShaderStage": 16,
    "maxStorageBuffersPerShaderStage": 8,
    "maxStorageTexturesPerShaderStage": 4,
    "maxUniformBuffersPerShaderStage": 12,
}

_SHA256_RE = re.compile(r"^[0-9a-fA-F]{64}$")

_CONTAINER_HEADER_FMT = struct.Struct("<5I")
# ReflectionData starts with uint64_t, so C++ pads its 60-byte body to 64 bytes.
_REFLECTION_DATA_FMT = struct.Struct("<Q13I4x")
_BINDING_DATA_FMT = struct.Struct("<5I")
_SPEC_DATA_FMT = struct.Struct("<4I")
_SHADER_HEADER_FMT = struct.Struct("<4I")
_U32_FMT = struct.Struct("<I")


class ParseError(Exception):
    """Raised when a cache file or shader container fails validation."""


@dataclass(frozen=True)
class ContainerHeader:
    magic_number: int
    version: int
    format: int
    format_version: int
    shader_count: int


@dataclass(frozen=True)
class ReflectionData:
    vertex_input_mask: int
    fragment_output_mask: int
    specialization_constants_count: int
    pipeline_type: int
    has_multiview: int
    has_dynamic_buffers: int
    compute_local_size: tuple[int, int, int]
    set_count: int
    push_constant_size: int
    push_constant_stages_mask: int
    stage_count: int
    shader_name_len: int


@dataclass(frozen=True)
class ReflectionBindingData:
    type: int
    binding: int
    stages: int
    length: int
    writable: int


@dataclass(frozen=True)
class ReflectionSpecializationData:
    type: int
    constant_id: int
    int_value: int
    stage_flags: int


@dataclass(frozen=True)
class ShaderHeader:
    shader_stage: int
    code_compressed_size: int
    code_compression_flags: int
    code_decompressed_size: int


@dataclass(frozen=True)
class ParsedContainer:
    header: ContainerHeader
    reflection: ReflectionData
    shader_name: str
    uniform_sets: tuple[tuple[ReflectionBindingData, ...], ...]
    specializations: tuple[ReflectionSpecializationData, ...]
    shader_stages: tuple[int, ...]
    shaders: tuple[ShaderHeader, ...]


@dataclass
class StageCounts:
    sampled_textures: int = 0
    samplers: int = 0
    storage_buffers: int = 0
    storage_textures: int = 0
    uniform_buffers: int = 0
    other: int = 0
    other_types: set[str] = field(default_factory=set)

    @property
    def storage_buffers_if_image_lowered(self) -> int:
        return self.storage_buffers + self.storage_textures


@dataclass(frozen=True)
class VariantStageRecord:
    cache_file: str
    shader_rd_name: str
    container_shader_name: str
    variant_index: int
    stage: str
    pipeline_type: str
    set_count: int
    push_constant_size: int
    groups_needed: int
    bindings_per_group: dict[int, int]
    max_bindings_in_group: int
    sampled_textures: int
    samplers: int
    storage_buffers: int
    storage_textures: int
    storage_buffers_if_image_lowered: int
    uniform_buffers: int
    other: int
    other_types: tuple[str, ...]
    dynamic_uniform_buffers: int
    dynamic_storage_buffers: int
    exceeded: tuple[tuple[str, int, int], ...]


@dataclass
class ShaderSummary:
    shader_rd_name: str
    variants: int = 0
    distinct_layouts: int = 0
    over_limit_variants: int = 0
    max_groups_needed: int = 0
    max_bindings_in_group: int = 0
    max_sampled_textures: int = 0
    max_samplers: int = 0
    max_storage_buffers: int = 0
    max_storage_textures: int = 0
    max_storage_buffers_if_image_lowered: int = 0
    max_uniform_buffers: int = 0
    max_dynamic_uniform_buffers: int = 0
    max_dynamic_storage_buffers: int = 0
    max_push_constant_size: int = 0
    max_other: int = 0
    other_types: list[str] = field(default_factory=list)


def _aligned_to(size: int, alignment: int = 4) -> int:
    rem = size % alignment
    return size + (alignment - rem) if rem else size


def _require_bytes(data: memoryview, offset: int, count: int, label: str) -> None:
    if offset + count > len(data):
        raise ParseError(f"Truncated {label}: need {count} bytes at offset {offset}, len={len(data)}")


def parse_container_header(data: memoryview, offset: int) -> tuple[ContainerHeader, int]:
    _require_bytes(data, offset, _CONTAINER_HEADER_FMT.size, "ContainerHeader")
    header = ContainerHeader(*_CONTAINER_HEADER_FMT.unpack_from(data, offset))
    if header.magic_number != CONTAINER_MAGIC:
        raise ParseError(f"Bad container magic: 0x{header.magic_number:08x}")
    if header.version > CONTAINER_MAX_VERSION:
        raise ParseError(f"Unsupported container version: {header.version}")
    return header, offset + _CONTAINER_HEADER_FMT.size


def parse_reflection_data(data: memoryview, offset: int) -> tuple[ReflectionData, int]:
    _require_bytes(data, offset, _REFLECTION_DATA_FMT.size, "ReflectionData")
    vals = _REFLECTION_DATA_FMT.unpack_from(data, offset)
    refl = ReflectionData(
        vertex_input_mask=vals[0],
        fragment_output_mask=vals[1],
        specialization_constants_count=vals[2],
        pipeline_type=vals[3],
        has_multiview=vals[4],
        has_dynamic_buffers=vals[5],
        compute_local_size=(vals[6], vals[7], vals[8]),
        set_count=vals[9],
        push_constant_size=vals[10],
        push_constant_stages_mask=vals[11],
        stage_count=vals[12],
        shader_name_len=vals[13],
    )
    return refl, offset + _REFLECTION_DATA_FMT.size


def parse_reflection_binding(data: memoryview, offset: int) -> tuple[ReflectionBindingData, int]:
    _require_bytes(data, offset, _BINDING_DATA_FMT.size, "ReflectionBindingData")
    return ReflectionBindingData(*_BINDING_DATA_FMT.unpack_from(data, offset)), offset + _BINDING_DATA_FMT.size


def parse_reflection_specialization(data: memoryview, offset: int) -> tuple[ReflectionSpecializationData, int]:
    _require_bytes(data, offset, _SPEC_DATA_FMT.size, "ReflectionSpecializationData")
    return ReflectionSpecializationData(*_SPEC_DATA_FMT.unpack_from(data, offset)), offset + _SPEC_DATA_FMT.size


def parse_shader_header(data: memoryview, offset: int) -> tuple[ShaderHeader, int]:
    _require_bytes(data, offset, _SHADER_HEADER_FMT.size, "ShaderHeader")
    return ShaderHeader(*_SHADER_HEADER_FMT.unpack_from(data, offset)), offset + _SHADER_HEADER_FMT.size


def parse_shader_container(raw: bytes | memoryview) -> ParsedContainer:
    data = memoryview(raw)
    offset = 0
    header, offset = parse_container_header(data, offset)
    refl, offset = parse_reflection_data(data, offset)

    if refl.shader_name_len > 0:
        _require_bytes(data, offset, refl.shader_name_len, "shader_name")
        shader_name = bytes(data[offset : offset + refl.shader_name_len]).decode("utf-8", errors="replace")
        offset = _aligned_to(offset + refl.shader_name_len, 4)
    else:
        shader_name = ""

    uniform_sets: list[tuple[ReflectionBindingData, ...]] = []
    for _ in range(refl.set_count):
        _require_bytes(data, offset, 4, "uniform_set_count")
        (uniforms_count,) = _U32_FMT.unpack_from(data, offset)
        offset += 4
        bindings: list[ReflectionBindingData] = []
        for _ in range(uniforms_count):
            binding, offset = parse_reflection_binding(data, offset)
            bindings.append(binding)
        uniform_sets.append(tuple(bindings))

    specializations: list[ReflectionSpecializationData] = []
    for _ in range(refl.specialization_constants_count):
        spec, offset = parse_reflection_specialization(data, offset)
        specializations.append(spec)

    shader_stages: tuple[int, ...] = ()
    if refl.stage_count > 0:
        stage_bytes = refl.stage_count * 4
        _require_bytes(data, offset, stage_bytes, "reflection_shader_stages")
        shader_stages = struct.unpack_from(f"<{refl.stage_count}I", data, offset)
        offset += stage_bytes

    shaders: list[ShaderHeader] = []
    for _ in range(header.shader_count):
        sh_header, offset = parse_shader_header(data, offset)
        _require_bytes(data, offset, sh_header.code_compressed_size, "shader_code")
        offset = _aligned_to(offset + sh_header.code_compressed_size, 4)
        shaders.append(sh_header)

    if offset != len(data):
        raise ParseError(f"Container byte length mismatch: parsed {offset}, actual {len(data)}")

    return ParsedContainer(
        header=header,
        reflection=refl,
        shader_name=shader_name,
        uniform_sets=tuple(uniform_sets),
        specializations=tuple(specializations),
        shader_stages=shader_stages,
        shaders=tuple(shaders),
    )


def parse_cache_file(path: Path) -> list[tuple[int, ParsedContainer]]:
    raw = path.read_bytes()
    data = memoryview(raw)
    if len(data) < 12:
        raise ParseError(f"Cache file too short ({len(data)} bytes)")
    if bytes(data[0:4]) != CACHE_MAGIC:
        raise ParseError(f"Bad cache magic: {bytes(data[0:4])!r}")
    version, variant_count = struct.unpack_from("<2I", data, 4)
    if version != CACHE_VERSION:
        raise ParseError(f"Unsupported cache version: {version} (expected {CACHE_VERSION})")

    offset = 12
    variants: list[tuple[int, ParsedContainer]] = []
    for idx in range(variant_count):
        _require_bytes(data, offset, 4, f"variant[{idx}].size")
        (variant_size,) = _U32_FMT.unpack_from(data, offset)
        offset += 4
        if variant_size == 0:
            continue
        _require_bytes(data, offset, variant_size, f"variant[{idx}].bytes")
        try:
            container = parse_shader_container(data[offset : offset + variant_size])
        except ParseError as exc:
            raise ParseError(f"variant {idx}: {exc}") from exc
        offset += variant_size
        variants.append((idx, container))

    if offset != len(data):
        raise ParseError(f"Cache file byte length mismatch: parsed {offset}, actual {len(data)}")
    return variants


def infer_shader_rd_name(cache_path: Path) -> str:
    parent_name = cache_path.parent.name
    if _SHA256_RE.match(parent_name) and cache_path.parent.parent.name:
        return cache_path.parent.parent.name
    return parent_name


def layout_signature(container: ParsedContainer) -> tuple:
    refl = container.reflection
    return (
        refl.pipeline_type,
        refl.push_constant_size > 0,
        refl.push_constant_stages_mask,
        container.uniform_sets,
    )


def _stages_from_mask(mask: int) -> list[int]:
    stages: list[int] = []
    bit = 0
    while mask:
        if mask & 1:
            stages.append(bit)
        mask >>= 1
        bit += 1
    return stages


def audit_variant(
    cache_file: str,
    shader_rd_name: str,
    variant_index: int,
    container: ParsedContainer,
    limits: dict[str, int],
) -> list[VariantStageRecord]:
    refl = container.reflection
    stage_ids: list[int] = list(container.shader_stages)
    seen_stages = set(stage_ids)

    def _ensure_stages(mask: int) -> list[int]:
        found = _stages_from_mask(mask)
        for s in found:
            if s not in seen_stages:
                seen_stages.add(s)
                stage_ids.append(s)
        return found

    stage_counts: dict[int, StageCounts] = {s: StageCounts() for s in stage_ids}
    bindings_per_group: dict[int, int] = {}
    dynamic_uniforms = 0
    dynamic_storages = 0

    for set_idx, bindings in enumerate(container.uniform_sets):
        for b in bindings:
            elem_count = 1 if b.type in BUFFER_BLOCK_UNIFORM_TYPES else max(1, b.length)
            group_slots = elem_count * 2 if b.type == 1 else elem_count
            bindings_per_group[set_idx] = bindings_per_group.get(set_idx, 0) + group_slots

            if b.type == 10:  # UNIFORM_BUFFER_DYNAMIC
                dynamic_uniforms += elem_count
            elif b.type == 11:  # STORAGE_BUFFER_DYNAMIC
                dynamic_storages += elem_count

            for s in _ensure_stages(b.stages):
                sc = stage_counts.setdefault(s, StageCounts())
                if b.type == 0:  # SAMPLER
                    sc.samplers += elem_count
                elif b.type == 1:  # SAMPLER_WITH_TEXTURE
                    sc.sampled_textures += elem_count
                    sc.samplers += elem_count
                elif b.type in (2, 9):  # TEXTURE, INPUT_ATTACHMENT
                    sc.sampled_textures += elem_count
                elif b.type == 3:  # IMAGE
                    sc.storage_textures += elem_count
                elif b.type in (4, 5, 6, 8, 11):  # *_BUFFER, STORAGE_BUFFER*
                    sc.storage_buffers += elem_count
                elif b.type in (7, 10):  # UNIFORM_BUFFER*
                    sc.uniform_buffers += elem_count
                else:
                    sc.other += elem_count
                    sc.other_types.add(UNIFORM_TYPES.get(b.type, f"UNKNOWN({b.type})"))

    if refl.push_constant_size > 0:
        dynamic_uniforms += 1
        bindings_per_group[PUSH_CONSTANT_GROUP] = bindings_per_group.get(PUSH_CONSTANT_GROUP, 0) + 1
        for s in _ensure_stages(refl.push_constant_stages_mask):
            sc = stage_counts.setdefault(s, StageCounts())
            sc.uniform_buffers += 1

    groups_needed = (max(bindings_per_group) + 1) if bindings_per_group else 0
    max_bindings_in_group = max(bindings_per_group.values(), default=0)
    pipeline_name = PIPELINE_TYPES.get(refl.pipeline_type, f"unknown({refl.pipeline_type})")

    records: list[VariantStageRecord] = []
    for s in stage_ids:
        sc = stage_counts.setdefault(s, StageCounts())
        checks = (
            ("maxBindGroups", groups_needed),
            ("maxBindingsPerBindGroup", max_bindings_in_group),
            ("maxDynamicUniformBuffersPerPipelineLayout", dynamic_uniforms),
            ("maxDynamicStorageBuffersPerPipelineLayout", dynamic_storages),
            ("maxSampledTexturesPerShaderStage", sc.sampled_textures),
            ("maxSamplersPerShaderStage", sc.samplers),
            ("maxStorageBuffersPerShaderStage", sc.storage_buffers),
            ("maxStorageTexturesPerShaderStage", sc.storage_textures),
            ("maxUniformBuffersPerShaderStage", sc.uniform_buffers),
        )
        exceeded = tuple((name, val, limits[name]) for name, val in checks if val > limits[name])
        records.append(
            VariantStageRecord(
                cache_file=cache_file,
                shader_rd_name=shader_rd_name,
                container_shader_name=container.shader_name,
                variant_index=variant_index,
                stage=SHADER_STAGES.get(s, f"stage_{s}"),
                pipeline_type=pipeline_name,
                set_count=refl.set_count,
                push_constant_size=refl.push_constant_size,
                groups_needed=groups_needed,
                bindings_per_group=dict(sorted(bindings_per_group.items())),
                max_bindings_in_group=max_bindings_in_group,
                sampled_textures=sc.sampled_textures,
                samplers=sc.samplers,
                storage_buffers=sc.storage_buffers,
                storage_textures=sc.storage_textures,
                storage_buffers_if_image_lowered=sc.storage_buffers_if_image_lowered,
                uniform_buffers=sc.uniform_buffers,
                other=sc.other,
                other_types=tuple(sorted(sc.other_types)),
                dynamic_uniform_buffers=dynamic_uniforms,
                dynamic_storage_buffers=dynamic_storages,
                exceeded=exceeded,
            )
        )
    return records


def load_limits(path: Path | None) -> dict[str, int]:
    limits = dict(DEFAULT_LIMITS)
    if path is None:
        return limits
    overrides = json.loads(path.read_text(encoding="utf-8"))
    if not isinstance(overrides, dict):
        raise ValueError("Limits JSON must be an object")
    for key, val in overrides.items():
        if key in limits:
            limits[key] = int(val)
    return limits


def write_csv(path: Path, records: Iterable[VariantStageRecord]) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    fieldnames = [
        "cache_file",
        "shader_rd_name",
        "container_shader_name",
        "variant_index",
        "stage",
        "pipeline_type",
        "set_count",
        "push_constant_size",
        "groups_needed",
        "bindings_per_group",
        "max_bindings_in_group",
        "sampled_textures",
        "samplers",
        "storage_buffers",
        "storage_textures",
        "storage_buffers_if_image_lowered",
        "uniform_buffers",
        "other",
        "other_types",
        "dynamic_uniform_buffers",
        "dynamic_storage_buffers",
        "limits_exceeded",
    ]
    with path.open("w", newline="", encoding="utf-8") as fh:
        writer = csv.DictWriter(fh, fieldnames=fieldnames)
        writer.writeheader()
        for rec in records:
            writer.writerow(
                {
                    "cache_file": rec.cache_file,
                    "shader_rd_name": rec.shader_rd_name,
                    "container_shader_name": rec.container_shader_name,
                    "variant_index": rec.variant_index,
                    "stage": rec.stage,
                    "pipeline_type": rec.pipeline_type,
                    "set_count": rec.set_count,
                    "push_constant_size": rec.push_constant_size,
                    "groups_needed": rec.groups_needed,
                    "bindings_per_group": ";".join(f"{k}:{v}" for k, v in rec.bindings_per_group.items()),
                    "max_bindings_in_group": rec.max_bindings_in_group,
                    "sampled_textures": rec.sampled_textures,
                    "samplers": rec.samplers,
                    "storage_buffers": rec.storage_buffers,
                    "storage_textures": rec.storage_textures,
                    "storage_buffers_if_image_lowered": rec.storage_buffers_if_image_lowered,
                    "uniform_buffers": rec.uniform_buffers,
                    "other": rec.other,
                    "other_types": ";".join(rec.other_types),
                    "dynamic_uniform_buffers": rec.dynamic_uniform_buffers,
                    "dynamic_storage_buffers": rec.dynamic_storage_buffers,
                    "limits_exceeded": ";".join(f"{n}({v}>{m})" for n, v, m in rec.exceeded),
                }
            )


def run_audit(cache_dir: Path, limits: dict[str, int]) -> tuple[list[VariantStageRecord], list[ShaderSummary], list[dict], dict]:
    cache_files = sorted(cache_dir.rglob("*.cache"))
    all_records: list[VariantStageRecord] = []
    summaries: dict[str, ShaderSummary] = {}
    layouts_by_shader: dict[str, set[tuple]] = {}
    other_types_by_shader: dict[str, set[str]] = {}
    over_limit_cases: set[tuple[str, str, str, int, int]] = set()
    total_variants = 0
    total_over_limit_variants = 0

    for cache_path in cache_files:
        try:
            variants = parse_cache_file(cache_path)
        except ParseError as exc:
            print(f"ERROR parsing {cache_path}: {exc}", file=sys.stderr)
            sys.exit(2)

        shader_rd_name = infer_shader_rd_name(cache_path)
        summary = summaries.setdefault(shader_rd_name, ShaderSummary(shader_rd_name=shader_rd_name))
        layout_set = layouts_by_shader.setdefault(shader_rd_name, set())
        other_set = other_types_by_shader.setdefault(shader_rd_name, set())
        rel_path = str(cache_path.relative_to(cache_dir))

        for variant_index, container in variants:
            total_variants += 1
            summary.variants += 1
            layout_set.add(layout_signature(container))

            records = audit_variant(rel_path, shader_rd_name, variant_index, container, limits)
            all_records.extend(records)

            variant_over = False
            for rec in records:
                summary.max_groups_needed = max(summary.max_groups_needed, rec.groups_needed)
                summary.max_bindings_in_group = max(summary.max_bindings_in_group, rec.max_bindings_in_group)
                summary.max_sampled_textures = max(summary.max_sampled_textures, rec.sampled_textures)
                summary.max_samplers = max(summary.max_samplers, rec.samplers)
                summary.max_storage_buffers = max(summary.max_storage_buffers, rec.storage_buffers)
                summary.max_storage_textures = max(summary.max_storage_textures, rec.storage_textures)
                summary.max_storage_buffers_if_image_lowered = max(
                    summary.max_storage_buffers_if_image_lowered, rec.storage_buffers_if_image_lowered
                )
                summary.max_uniform_buffers = max(summary.max_uniform_buffers, rec.uniform_buffers)
                summary.max_dynamic_uniform_buffers = max(
                    summary.max_dynamic_uniform_buffers, rec.dynamic_uniform_buffers
                )
                summary.max_dynamic_storage_buffers = max(
                    summary.max_dynamic_storage_buffers, rec.dynamic_storage_buffers
                )
                summary.max_push_constant_size = max(summary.max_push_constant_size, rec.push_constant_size)
                summary.max_other = max(summary.max_other, rec.other)
                other_set.update(rec.other_types)
                if rec.exceeded:
                    variant_over = True
                    for lim_name, val, lim_max in rec.exceeded:
                        over_limit_cases.add((shader_rd_name, rec.stage, lim_name, val, lim_max))

            if variant_over:
                summary.over_limit_variants += 1
                total_over_limit_variants += 1

    ordered_summaries: list[ShaderSummary] = []
    for name in sorted(summaries):
        s = summaries[name]
        s.distinct_layouts = len(layouts_by_shader[name])
        s.other_types = sorted(other_types_by_shader[name])
        ordered_summaries.append(s)

    ordered_cases = [
        {"shader_rd_name": n, "stage": st, "limit": lim, "value": val, "limit_max": lim_max}
        for n, st, lim, val, lim_max in sorted(over_limit_cases)
    ]
    totals = {
        "cache_files": len(cache_files),
        "shaders": len(ordered_summaries),
        "variants": total_variants,
        "distinct_layouts": sum(s.distinct_layouts for s in ordered_summaries),
        "over_limit_variants": total_over_limit_variants,
    }
    return all_records, ordered_summaries, ordered_cases, totals


def print_summary(summaries: list[ShaderSummary], cases: list[dict], totals: dict) -> None:
    print(
        f"Audited {totals['cache_files']} cache files, {totals['shaders']} shaders, "
        f"{totals['variants']} variants ({totals['distinct_layouts']} distinct layouts), "
        f"{totals['over_limit_variants']} over-limit variants.\n"
    )
    name_w = max([len("ShaderRD"), *(len(s.shader_rd_name) for s in summaries)])
    header = (
        f"{'ShaderRD':<{name_w}}  {'Var':>5} {'Lay':>4} {'Over':>5} {'Grp':>3} {'Bnd':>4} "
        f"{'Tex':>3} {'Smp':>3} {'SBuf':>4} {'STex':>4} {'SB+I':>4} {'UBO':>3} "
        f"{'DynU':>4} {'DynS':>4} {'Oth':>3}"
    )
    print(header)
    print("-" * len(header))
    for s in summaries:
        print(
            f"{s.shader_rd_name:<{name_w}}  {s.variants:>5} {s.distinct_layouts:>4} "
            f"{s.over_limit_variants:>5} {s.max_groups_needed:>3} {s.max_bindings_in_group:>4} "
            f"{s.max_sampled_textures:>3} {s.max_samplers:>3} {s.max_storage_buffers:>4} "
            f"{s.max_storage_textures:>4} {s.max_storage_buffers_if_image_lowered:>4} "
            f"{s.max_uniform_buffers:>3} {s.max_dynamic_uniform_buffers:>4} "
            f"{s.max_dynamic_storage_buffers:>4} {s.max_other:>3}"
        )

    other_shaders = [(s.shader_rd_name, s.other_types) for s in summaries if s.other_types]
    if other_shaders:
        print("\nOther uniform types encountered:")
        for name, types in other_shaders:
            print(f"  {name}: {', '.join(types)}")

    print(f"\nDistinct over-limit cases ({len(cases)}):")
    if not cases:
        print("  (none)")
    for c in cases:
        print(f"  {c['shader_rd_name']} [{c['stage']}]: {c['limit']} = {c['value']} (limit {c['limit_max']})")


def _pack_synthetic_container() -> bytes:
    buf = bytearray()
    shader_name = b"Synthetic:0"  # 11 bytes -> padded to 12
    vert_code = b"VERT123"  # 7 bytes -> padded to 8
    frag_code = b"FRAG1"  # 5 bytes -> padded to 8
    vf_mask = (1 << 0) | (1 << 1)

    buf += _CONTAINER_HEADER_FMT.pack(CONTAINER_MAGIC, CONTAINER_MAX_VERSION, VULKAN_FORMAT, 1, 2)
    buf += _REFLECTION_DATA_FMT.pack(
        0,  # vertex_input_mask
        1,  # fragment_output_mask
        0,  # specialization_constants_count
        0,  # pipeline_type (rasterization)
        0,  # has_multiview
        0,  # has_dynamic_buffers
        0, 0, 0,  # compute_local_size
        2,  # set_count
        16,  # push_constant_size
        vf_mask,  # push_constant_stages_mask
        2,  # stage_count
        len(shader_name),
    )
    buf += shader_name + b"\x00" * (_aligned_to(len(shader_name), 4) - len(shader_name))

    # Set 0: SAMPLER_WITH_TEXTURE (type=1), array of 4, vertex+fragment
    buf += _U32_FMT.pack(1)
    buf += _BINDING_DATA_FMT.pack(1, 0, vf_mask, 4, 0)
    # Set 1: UNIFORM_BUFFER (type=7), byte size 64, fragment only
    buf += _U32_FMT.pack(1)
    buf += _BINDING_DATA_FMT.pack(7, 0, 1 << 1, 64, 0)

    # Reflection shader stages: vertex (0), fragment (1)
    buf += struct.pack("<2I", 0, 1)

    # Shaders
    for stage_id, code in ((0, vert_code), (1, frag_code)):
        buf += _SHADER_HEADER_FMT.pack(stage_id, len(code), 0, len(code))
        buf += code + b"\x00" * (_aligned_to(len(code), 4) - len(code))

    return bytes(buf)


def run_self_test() -> None:
    container_bytes = _pack_synthetic_container()
    cache_bytes = (
        CACHE_MAGIC
        + struct.pack("<2I", CACHE_VERSION, 2)
        + _U32_FMT.pack(0)  # skipped empty variant
        + _U32_FMT.pack(len(container_bytes))
        + container_bytes
    )

    with tempfile.TemporaryDirectory() as tmp:
        cache_path = Path(tmp) / "SyntheticShaderRD" / "test.vulkan.cache"
        cache_path.parent.mkdir(parents=True, exist_ok=True)
        cache_path.write_bytes(cache_bytes)

        records, summaries, cases, totals = run_audit(Path(tmp), DEFAULT_LIMITS)

    assert totals["variants"] == 1, totals
    assert len(records) == 2, records
    by_stage = {r.stage: r for r in records}
    vert, frag = by_stage["vertex"], by_stage["fragment"]

    assert vert.shader_rd_name == "SyntheticShaderRD"
    assert vert.container_shader_name == "Synthetic:0"
    assert vert.groups_needed == 4, vert.groups_needed
    assert vert.bindings_per_group == {0: 8, 1: 1, 3: 1}, vert.bindings_per_group
    assert vert.dynamic_uniform_buffers == 1 and vert.dynamic_storage_buffers == 0
    assert (vert.sampled_textures, vert.samplers, vert.uniform_buffers) == (4, 4, 1)
    assert (frag.sampled_textures, frag.samplers, frag.uniform_buffers) == (4, 4, 2)
    assert not vert.exceeded and not frag.exceeded and not cases
    assert summaries[0].distinct_layouts == 1

    # Verify trailing bytes trigger ParseError.
    try:
        parse_shader_container(container_bytes + b"\x00\x00\x00\x00")
    except ParseError:
        pass
    else:
        raise AssertionError("Expected ParseError for trailing bytes")

    print("Self-test passed.")


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Audit Godot ShaderRD cache files against WebGPU limits.")
    parser.add_argument("cache_dir", nargs="?", type=Path, help="Directory tree containing *.cache files")
    parser.add_argument("--csv", type=Path, help="Write per-(file, variant, stage) CSV report")
    parser.add_argument("--json", type=Path, help="Write summary JSON report")
    parser.add_argument("--limits", type=Path, help="JSON file overriding default WebGPU limits")
    parser.add_argument("--self-test", action="store_true", help="Run built-in synthetic self-test")
    args = parser.parse_args(argv)

    if args.self_test:
        run_self_test()
        if args.cache_dir is None:
            return 0

    if args.cache_dir is None:
        parser.error("cache_dir is required unless --self-test is specified")

    limits = load_limits(args.limits)
    records, summaries, cases, totals = run_audit(args.cache_dir, limits)
    print_summary(summaries, cases, totals)

    if args.csv is not None:
        write_csv(args.csv, records)
    if args.json is not None:
        args.json.parent.mkdir(parents=True, exist_ok=True)
        payload = {
            "limits": limits,
            "totals": totals,
            "shaders": [asdict(s) for s in summaries],
            "over_limit_cases": cases,
        }
        args.json.write_text(json.dumps(payload, indent=2) + "\n", encoding="utf-8")

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
