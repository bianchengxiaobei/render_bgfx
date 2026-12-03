#!/usr/bin/env python3

from __future__ import annotations

import argparse
import json
import re
import sys
from pathlib import Path


def manifest_paths(node: object) -> list[str]:
    paths: list[str] = []
    if isinstance(node, str):
        paths.append(node)
    elif isinstance(node, dict):
        for value in node.values():
            paths.extend(manifest_paths(value))
    elif isinstance(node, list):
        for value in node:
            paths.extend(manifest_paths(value))
    return paths


def default_shaderc(root: Path) -> Path:
    cache = root / "build" / "vs2022" / "CMakeCache.txt"
    try:
        text = cache.read_text(encoding="utf-8", errors="replace")
    except OSError:
        text = ""
    match = re.search(r"HBG_SHADER_COMPILER:[^=]+=(.+)", text)
    if match:
        return Path(match.group(1).strip())
    return root / "build" / "vs2022" / "_deps" / "bgfx.cmake-build" / "cmake" / "bgfx" / "Debug" / "shaderc.exe"


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--root", type=Path, default=Path(__file__).resolve().parent.parent)
    parser.add_argument("--plan", type=Path, default=Path("shaders/variants.json"))
    parser.add_argument("--manifest", type=Path, default=Path("shaders/manifest.json"))
    parser.add_argument("--strict-stale", action="store_true")
    parser.add_argument("--ignore-stale", action="append", default=[],
                        help="substring of stale output paths to ignore; repeatable")
    parser.add_argument("--require-sidecars", action="store_true")
    parser.add_argument("--verify-cache", action="store_true")
    parser.add_argument("--shaderc", type=Path)
    parser.add_argument("--bgfx-src", type=Path, default=Path("build/vs2022/_deps/bgfx-src"))
    args = parser.parse_args()

    root = args.root.resolve()
    plan_path = args.plan if args.plan.is_absolute() else root / args.plan
    manifest_path = args.manifest if args.manifest.is_absolute() else root / args.manifest
    plan = json.loads(plan_path.read_text(encoding="utf-8"))
    manifest = json.loads(manifest_path.read_text(encoding="utf-8"))

    errors: list[str] = []
    warnings: list[str] = []
    plan_optimization = plan.get("optimization")
    if plan_optimization != 3:
        errors.append(f"plan optimization is {plan_optimization}, expected 3")
    if manifest.get("optimization") != plan_optimization:
        errors.append(f"manifest optimization is {manifest.get('optimization')}, expected {plan_optimization}")

    tasks = plan.get("tasks")
    if not isinstance(tasks, list):
        errors.append("plan has no tasks array")
        tasks = []

    expected: set[str] = set()
    skipped_optimization = 0
    for index, task in enumerate(tasks):
        output = task.get("output")
        if not isinstance(output, str) or not output.startswith("build/"):
            errors.append(f"task {index}: invalid output {output!r}")
            continue
        expected.add(output)
        optimization = task.get("optimization")
        skip = bool(task.get("d3dSkipOptimization"))
        if skip and task.get("backend") == "dxbc":
            skipped_optimization += 1
        elif optimization != 3:
            errors.append(f"task {index} ({output}) optimization is {optimization}, expected 3")

    manifest_expected = {
        path for path in manifest_paths(manifest.get("passes", {}))
        if path.startswith("build/")
    }
    missing_manifest = sorted(expected - manifest_expected)
    extra_manifest = sorted(manifest_expected - expected)
    if missing_manifest:
        errors.append(f"{len(missing_manifest)} plan outputs missing from manifest, e.g. {missing_manifest[:3]}")
    if extra_manifest:
        errors.append(f"{len(extra_manifest)} manifest outputs not in plan, e.g. {extra_manifest[:3]}")

    shaders_root = root / "shaders"
    missing: list[str] = []
    empty: list[str] = []
    sidecars: list[str] = []
    for relative in sorted(expected):
        output = shaders_root / relative
        if not output.is_file():
            missing.append(relative)
        elif output.stat().st_size == 0:
            empty.append(relative)
        if args.require_sidecars and not output.with_name(output.name + ".hash").is_file():
            sidecars.append(relative)
    if missing:
        errors.append(f"{len(missing)} outputs missing, e.g. {missing[:3]}")
    if empty:
        errors.append(f"{len(empty)} outputs are zero-byte, e.g. {empty[:3]}")
    if sidecars:
        errors.append(f"{len(sidecars)} outputs missing hash sidecars, e.g. {sidecars[:3]}")

    disk = {
        path.relative_to(shaders_root).as_posix()
        for path in (shaders_root / "build").glob("*/*.bin")
    }
    stale = sorted(
        path for path in (disk - expected)
        if not any(pattern in path for pattern in args.ignore_stale)
    )
    if stale:
        message = f"{len(stale)} stale outputs on disk, e.g. {stale[:3]}"
        if args.strict_stale:
            errors.append(message)
        else:
            warnings.append(message)

    cache_mismatches: list[str] = []
    if args.verify_cache:
        shaderc = args.shaderc or default_shaderc(root)
        shaderc = shaderc if shaderc.is_absolute() else root / shaderc
        bgfx_src = args.bgfx_src if args.bgfx_src.is_absolute() else root / args.bgfx_src
        if not shaderc.is_file():
            errors.append(f"shaderc not found for cache verification: {shaderc}")
        else:
            sys.path.insert(0, str(root / "tools"))
            import shader_build as builder
            for task in tasks:
                output = shaders_root / task["output"]
                source = root / task["source"]
                varying = task.get("varyingDef")
                varying_path = root / varying if isinstance(varying, str) else None
                source_digest, _ = builder.shader_dependency_state(source, root, bgfx_src)
                varying_digest = b""
                if varying_path is not None:
                    varying_digest, _ = builder.shader_dependency_state(varying_path, root, bgfx_src)
                expected_digest = builder.shader_cache_digest(
                    source, source_digest, varying_path, varying_digest, shaderc,
                    task["stage"], task["backend"], task.get("defines", []),
                    task.get("optimization"), bool(task.get("d3dSkipOptimization")))
                sidecar = builder.cache_sidecar(output)
                try:
                    actual_digest = sidecar.read_text(encoding="ascii").strip()
                except OSError:
                    actual_digest = ""
                if actual_digest != expected_digest:
                    cache_mismatches.append(task["output"])
            if cache_mismatches:
                errors.append(
                    f"{len(cache_mismatches)} outputs do not match the current O3/cache key, "
                    f"e.g. {cache_mismatches[:3]}")

    print(f"shader verify: plan={len(tasks)} tasks, manifest={len(manifest_expected)} outputs")
    print(f"shader verify: O3 tasks={len(tasks) - skipped_optimization}, dxbc skip-optimization={skipped_optimization}")
    print(f"shader verify: missing={len(missing)} zero={len(empty)} stale={len(stale)}")
    if args.verify_cache:
        print(f"shader verify: cache mismatches={len(cache_mismatches)}")
    for warning in warnings:
        print(f"shader verify warning: {warning}", file=sys.stderr)
    for error in errors:
        print(f"shader verify error: {error}", file=sys.stderr)
    return 1 if errors else 0


if __name__ == "__main__":
    raise SystemExit(main())