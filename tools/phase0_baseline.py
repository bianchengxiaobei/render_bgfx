#!/usr/bin/env python3

from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import subprocess
import sys
from pathlib import Path

PERF_PATTERN = re.compile(r"render performance: frames=(\d+) avg_frame_ms=([0-9.]+) fps=([0-9.]+)")

CASES = (
    {
        "name": "m87_base32",
        "scene": "m5_shadow_stress.gltf",
        "frames": 300,
        "width": 1280,
        "height": 720,
        "extra": ["--light-capacity=32", "--contact-shadows"],
    },
    {
        "name": "m9_64_1080p",
        "scene": "m96_stress.gltf",
        "frames": 300,
        "width": 1920,
        "height": 1080,
        "extra": ["--light-capacity=64"],
    },
    {
        "name": "m10_area",
        "scene": "m10_area.gltf",
        "frames": 3,
        "width": 1920,
        "height": 1080,
        "extra": [],
    },
    {
        "name": "m14_probe16",
        "scene": "Triangle_probe16.gltf",
        "frames": 12,
        "width": 1280,
        "height": 720,
        "extra": [],
    },
    {
        "name": "fullpost_1080p",
        "scene": "m8_lights64_perf.gltf",
        "frames": 300,
        "width": 1920,
        "height": 1080,
        "extra": ["--light-capacity=64"],
        "postprocess": "config/postprocess_quality.json",
    },
)


def find_fixture(roots: list[Path], name: str) -> Path | None:
    for root in roots:
        candidate = root / name
        if candidate.is_file():
            return candidate
    for root in roots:
        for candidate in root.rglob(name):
            if candidate.is_file():
                return candidate
    return None


def sha256(path: Path) -> str:
    digest = hashlib.sha256()
    digest.update(path.read_bytes())
    return digest.hexdigest()


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--root", type=Path, default=Path(__file__).resolve().parent.parent)
    parser.add_argument("--hbg", type=Path, default=Path("build/vs2022/Debug/hbg.exe"))
    parser.add_argument("--fixture-root", type=Path, action="append", default=[])
    parser.add_argument("--out", type=Path, default=Path("out/phase0-baseline"))
    parser.add_argument("--backend", action="append", default=[])
    parser.add_argument("--require-all", action="store_true")
    args = parser.parse_args()

    root = args.root.resolve()
    hbg = args.hbg if args.hbg.is_absolute() else root / args.hbg
    out_dir = args.out if args.out.is_absolute() else root / args.out
    out_dir.mkdir(parents=True, exist_ok=True)
    backends = args.backend or ["d3d11", "vulkan"]
    fixture_roots = [path if path.is_absolute() else root / path for path in args.fixture_root]
    if not fixture_roots:
        temp = Path(os.environ.get("TEMP", "."))
        fixture_roots = [temp, temp / "codemaker"]

    if not hbg.is_file():
        print(f"hbg not found: {hbg}", file=sys.stderr)
        return 1

    results = []
    for case in CASES:
        scene = find_fixture(fixture_roots, case["scene"])
        if scene is None:
            print(f"phase0: fixture missing, skipping {case['name']} ({case['scene']})")
            results.append({"case": case["name"], "status": "missing", "scene": case["scene"]})
            continue
        for backend in backends:
            output = out_dir / backend / case["name"]
            output.mkdir(parents=True, exist_ok=True)
            screenshot = output / "frame.png"
            command = [
                str(hbg),
                f"--backend={backend}",
                f"--render-test={scene}",
                f"--frames={case['frames']}",
                f"--width={case['width']}",
                f"--height={case['height']}",
                f"--pipeline-settings={root / 'config' / 'pipeline.json'}",
                f"--screenshot={screenshot}",
                *case.get("extra", []),
            ]
            if "postprocess" in case:
                command.append(f"--postprocess-profile={root / case['postprocess']}")
            result = subprocess.run(command, cwd=root, text=True, capture_output=True)
            (output / "stdout.log").write_text(result.stdout, encoding="utf-8")
            (output / "stderr.log").write_text(result.stderr, encoding="utf-8")
            perf = PERF_PATTERN.findall(result.stdout + "\n" + result.stderr)
            record = {
                "case": case["name"],
                "backend": backend,
                "status": "ok" if result.returncode == 0 else "failed",
                "scene": str(scene),
                "command": command,
                "frames": int(perf[-1][0]) if perf else None,
                "avg_frame_ms": float(perf[-1][1]) if perf else None,
                "fps": float(perf[-1][2]) if perf else None,
                "screenshot_sha256": sha256(screenshot) if screenshot.is_file() else None,
            }
            results.append(record)
            print(
                f"phase0: {case['name']} {backend} {record['status']} "
                f"fps={record['fps']} hash={record['screenshot_sha256']}"
            )

    (out_dir / "results.json").write_text(json.dumps(results, indent=2) + "\n", encoding="utf-8")
    missing = [entry["case"] for entry in results if entry["status"] == "missing"]
    failed = [entry for entry in results if entry["status"] == "failed"]
    print(f"phase0: {len(results) - len(missing) - len(failed)}/{len(CASES) * len(backends)} runs ok")
    if failed:
        print(f"phase0: {len(failed)} failed runs", file=sys.stderr)
    if args.require_all and missing:
        print(f"phase0: missing fixtures: {', '.join(missing)}", file=sys.stderr)
    return 1 if failed or (args.require_all and missing) else 0


if __name__ == "__main__":
    raise SystemExit(main())