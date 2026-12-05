#!/usr/bin/env python3
#
# Copyright (C) 2026-present, Celestia Development Team
#
# This program is free software; you can redistribute it and/or
# modify it under the terms of the GNU General Public License
# as published by the Free Software Foundation; either version 2
# of the License, or (at your option) any later version.

"""Run matched native macOS GL/Dawn captures and optional latency/throughput timings."""

import argparse
import csv
import hashlib
import json
import platform
import statistics
import subprocess
from pathlib import Path


SCENES = ("earth", "earth-close", "earth-night", "saturn", "stars",
          "m31", "m13", "sun", "iss", "cassini")
DIAGNOSTIC_SCENES = ("earth-surface", "earth-no-clouds", "earth-close-surface", "earth-close-no-clouds")


def percentile(values, fraction):
    ordered = sorted(values)
    index = (len(ordered) - 1) * fraction
    lower = int(index)
    upper = min(lower + 1, len(ordered) - 1)
    return ordered[lower] + (ordered[upper] - ordered[lower]) * (index - lower)


def summarize(values):
    return {
        "count": len(values),
        "mean": statistics.mean(values),
        "min": min(values),
        "p50": percentile(values, 0.50),
        "p95": percentile(values, 0.95),
        "p99": percentile(values, 0.99),
        "max": max(values),
    }


def provenance(binary):
    root = Path(__file__).resolve().parents[2]

    def git(*args):
        return subprocess.check_output(
            ["git", "-C", str(root), *args], stderr=subprocess.STDOUT)

    digest = hashlib.sha256(git("diff", "--binary", "HEAD"))
    for name in sorted(git("ls-files", "--others", "--exclude-standard",
                           "src", "test", "support").decode().splitlines()):
        digest.update(name.encode())
        digest.update(b"\0")
        digest.update((root / name).read_bytes())
    cache = binary.parent.parent / "CMakeCache.txt"
    options = {}
    if cache.exists():
        wanted = {
            "CMAKE_BUILD_TYPE", "CMAKE_OSX_ARCHITECTURES", "CMAKE_CXX_COMPILER",
            "ENABLE_LTO", "CMAKE_INTERPROCEDURAL_OPTIMIZATION",
        }
        for line in cache.read_text().splitlines():
            if ":" in line and "=" in line:
                key = line.split(":", 1)[0]
                if key in wanted:
                    options[key] = line.split("=", 1)[1]
    return {
        "git_head": git("rev-parse", "HEAD").decode().strip(),
        "working_tree_sha256": digest.hexdigest(),
        "build_options": options,
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, required=True)
    parser.add_argument("--data", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--scenes", nargs="+", choices=SCENES + DIAGNOSTIC_SCENES, default=SCENES)
    parser.add_argument("--sizes", nargs="+", type=int, default=[512])
    parser.add_argument("--samples", nargs="+", type=int, choices=[1, 4], default=[4])
    parser.add_argument("--lighting", choices=["linear", "legacy"], default="linear")
    parser.add_argument("--frames", type=int, default=0,
                        help="Measured frames per run; zero captures without benchmarking.")
    parser.add_argument("--warmup", type=int, default=180)
    parser.add_argument("--in-flight", type=int, choices=range(1, 9), default=1,
                        help="1 measures serialized completion; 2..8 measure steady-state frame intervals.")
    parser.add_argument("--runs", type=int,
                        help="Runs per configuration; default 1 for captures, 3 for timings.")
    args = parser.parse_args()
    runs = args.runs if args.runs is not None else (3 if args.frames else 1)
    if not 0 <= args.frames <= 100000 or not 1 <= args.warmup <= 10000 or runs < 1:
        parser.error("Use frames 0..100000, warmup 1..10000 and positive runs.")
    if any(size < 64 or size > 4096 for size in args.sizes):
        parser.error("Sizes must be 64..4096.")
    binary, data, output = (path.resolve() for path in (args.binary, args.data, args.output))
    if not binary.is_file() or not data.is_dir():
        parser.error("The binary and installed data directory must exist.")
    output.mkdir(parents=True, exist_ok=True)
    hardware = {"os": platform.platform(), "architecture": platform.machine()}
    if platform.system() == "Darwin":
        for key in ("hw.model", "machdep.cpu.brand_string", "hw.memsize"):
            hardware[key] = subprocess.check_output(["sysctl", "-n", key], text=True).strip()
    report = {
        "hardware": hardware,
        "source": provenance(binary),
        "binary": str(binary),
        "data": str(data),
        "methodology": (
            "Separate processes, fixed J2000 (Cassini JD2453371.5), RNG seed 2026, "
            "identical camera/assets/settings, warmed caches, alternating backend order. "
            f"Frames in flight: {args.in_flight}. "
            + ("Serialized offscreen frame completion includes queue wait. "
               if args.in_flight == 1 else
               "Steady-state offscreen frame intervals include queue waits, excluding initial "
               "pipeline fill and final drain; not input latency. ")
            + "Excludes capture readback and onscreen presentation. Not isolated GPU time or onscreen FPS. "
            "CPU time covers only the render thread, not workers or driver threads."
        ),
        "results": [],
    }
    for scene in args.scenes:
        for size in args.sizes:
            for samples in args.samples:
                measurements = {"gl": [], "webgpu": []}
                metadata = {}
                for run in range(runs):
                    order = ("gl", "webgpu") if run % 2 == 0 else ("webgpu", "gl")
                    for backend in order:
                        prefix = output / f"{backend}-{scene}-{size}-{samples}x-run{run + 1}"
                        command = [str(binary), backend, str(data), scene, str(prefix),
                                   str(size), str(samples), str(args.frames), str(args.warmup), str(args.in_flight),
                                   args.lighting]
                        with prefix.with_suffix(".log").open("w") as log:
                            result = subprocess.run(command, stdout=log, stderr=subprocess.STDOUT,
                                                    check=False)
                        if result.returncode:
                            print(prefix.with_suffix(".log").read_text())
                            raise SystemExit(f"Render check failed ({result.returncode}): {prefix}")
                        metadata[backend] = json.loads(prefix.with_suffix(".json").read_text())
                        if args.frames:
                            with prefix.with_suffix(".csv").open(newline="") as stream:
                                rows = [{key: float(value) for key, value in row.items()}
                                        for row in csv.DictReader(stream)]
                            if len(rows) != args.frames:
                                raise SystemExit(f"Incomplete timing data: {prefix}")
                            measurements[backend].append(rows)
                    comparable = {
                        backend: {key: value for key, value in metadata[backend].items()
                                  if key not in ("backend", "adapter", "webgpu_dual_source_blending")}
                        for backend in ("gl", "webgpu")
                    }
                    if comparable["gl"] != comparable["webgpu"]:
                        raise SystemExit(f"Unmatched capture settings: {scene}, {size}, {samples}x")
                entry = {"scene": scene, "size": size, "samples": samples,
                         "metadata": metadata, "runs": runs, "timings_ms": {}}
                if args.frames:
                    for backend in ("gl", "webgpu"):
                        series = measurements[backend]
                        entry["timings_ms"][backend] = {
                            key: summarize([row[key] for run_rows in series for row in run_rows])
                            for key in ("submit_ms", "completed_ms", "thread_cpu_ms")
                        }
                        entry["timings_ms"][backend]["per_run_completed_ms"] = [
                            summarize([row["completed_ms"] for row in run_rows])
                            for run_rows in series
                        ]
                        mean = entry["timings_ms"][backend]["completed_ms"]["mean"]
                        key = "serialized_fps_from_mean" if args.in_flight == 1 else "steady_state_fps_from_mean"
                        entry["timings_ms"][backend][key] = 1000 / mean
                    gl = entry["timings_ms"]["gl"]["completed_ms"]["p50"]
                    webgpu = entry["timings_ms"]["webgpu"]["completed_ms"]["p50"]
                    print(f"{scene:12} {size:4}px {samples}x: "
                          f"GL {gl:8.3f} ms, WebGPU {webgpu:8.3f} ms (p50)", flush=True)
                else:
                    print(f"Captured {scene}, {size}px, {samples}x, {runs} matched pair(s)", flush=True)
                report["results"].append(entry)
                (output / "summary.json").write_text(json.dumps(report, indent=2) + "\n")


if __name__ == "__main__":
    main()
