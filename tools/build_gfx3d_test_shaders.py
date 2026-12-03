#!/usr/bin/env python3

from __future__ import annotations

import argparse
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

TASKS = (
    ("dxbc", "windows", "s_5_0"),
    ("spirv", "linux", "spirv"),
)
SHADERS = ("gfx_3d_write", "gfx_3d_sample")


def compile_one(shaderc: Path, bgfx_src: Path, root: Path, backend: str, platform: str, profile: str,
                name: str, optimization: int) -> None:
    source = root / "tests" / "shaders" / f"{name}.cs.sc"
    output = root / "tests" / "shaders" / "build" / backend / f"{name}.cs.bin"
    output.parent.mkdir(parents=True, exist_ok=True)
    command = [
        str(shaderc), "-f", str(source), "-o", str(output), "--type", "compute",
        "-i", str(root / "tests" / "shaders"),
        "-i", str(bgfx_src / "src"),
        "--platform", platform, "-p", profile, "-O", str(optimization), "--Werror",
    ]
    result = subprocess.run(command, cwd=root, text=True, capture_output=True)
    if result.returncode != 0 or not output.is_file() or output.stat().st_size == 0:
        print(f"gfx3d shader failed: {name} ({backend})", file=sys.stderr)
        print(result.stdout, file=sys.stderr)
        print(result.stderr, file=sys.stderr)
        raise SystemExit(1)


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--root", type=Path, default=Path(__file__).resolve().parent.parent)
    parser.add_argument("--shaderc", type=Path,
                        default=Path("build/vs2022/_deps/bgfx.cmake-build/cmake/bgfx/Release/shaderc.exe"))
    parser.add_argument("--bgfx-src", type=Path, default=Path("build/vs2022/_deps/bgfx-src"))
    parser.add_argument("--optimization", type=int, choices=range(4), default=3)
    parser.add_argument("--jobs", type=int, default=4)
    args = parser.parse_args()

    root = args.root.resolve()
    shaderc = args.shaderc if args.shaderc.is_absolute() else (root / args.shaderc)
    bgfx_src = args.bgfx_src if args.bgfx_src.is_absolute() else (root / args.bgfx_src)
    if not shaderc.is_file():
        print(f"shaderc not found: {shaderc}", file=sys.stderr)
        return 1
    if not (bgfx_src / "src" / "bgfx_compute.sh").is_file():
        print(f"bgfx source not found: {bgfx_src}", file=sys.stderr)
        return 1

    tasks = [
        (shaderc, bgfx_src, root, backend, platform, profile, name, args.optimization)
        for backend, platform, profile in TASKS
        for name in SHADERS
    ]
    with ThreadPoolExecutor(max_workers=args.jobs) as executor:
        list(executor.map(lambda task: compile_one(*task), tasks))
    print(f"gfx3d test shaders: {len(tasks)} compiled at O{args.optimization}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())