"""Compare the same triangle graph with GPU timing off and at three granularities."""

import argparse
import json
import math
import os
from pathlib import Path
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[3]))
from tools.d3d12_diagnostics import D3D12_DEBUG_ENV, d3d12_evidence
from tools.vulkan_layers import check_layers, layer_environment, layer_settings


def require(condition, message):
    if not condition:
        raise ValueError(message)


def check_timing(sample, names, backend):
    ticks = sample["ticks"]
    bits = sample["validBits"]
    require(sample["graphicsTimelineValue"] == 1 and 0 < bits <= 64
            and len(ticks) == 2 + 2 * len(names), "unexpected submission or marker count")
    if backend == "vulkan":
        require(sample["stage"] == "all-commands", "wrong Vulkan stage")
        period = sample["nanosecondsPerTick"]
    else:
        require(sample["stage"] == "end-of-pipe", "wrong D3D12 stage")
        period = 1e9 / sample["ticksPerSecond"]
    require(period > 0 and 0 <= sample["upperBoundNs"] < period * (1 << bits), "ambiguous clock")

    offsets = [(tick - ticks[0]) % (1 << bits) for tick in ticks]
    require(all(a <= b for a, b in zip(offsets, offsets[1:])), "misordered GPU intervals")
    graph = offsets[-1] * period
    require(math.isclose(sample["graphNanoseconds"], graph)
            and graph <= sample["upperBoundNs"] + period, "incorrect graph interval")
    require([item["name"] for item in sample["passes"]] == names, "unexpected pass selection")
    for i, item in enumerate(sample["passes"]):
        first = 1 + 2 * i
        require((item["pass"], item["begin"], item["end"]) == (i, first, first + 1)
                and math.isclose(item["nanoseconds"], (offsets[first + 1] - offsets[first]) * period)
                and item["nanoseconds"] <= graph, "incorrect pass interval")


def run(args):
    env = os.environ.copy()
    if args.strict_validation:
        if args.backend == "vulkan":
            env = layer_environment(layer_settings("sync"))
        else:
            env[D3D12_DEBUG_ENV] = "1"
    if args.output:
        args.output.mkdir(parents=True, exist_ok=False)
    reference = None
    for mode, names in (("off", []), ("graph", []), ("draw", ["DrawTriangle"]),
                        ("all", ["DrawTriangle", "ReadColor"])):
        cmd = [str(args.sandbox), "--backend", args.backend, "--capture-triangle", "--execution", "graph"]
        if args.adapter:
            cmd.extend(["--adapter", args.adapter])
        if mode != "off":
            cmd.extend(["--gpu-timing", mode])
        proc = subprocess.run(cmd, env=env, capture_output=True, timeout=30)
        text = "\n".join((proc.stdout + b"\n" + proc.stderr).decode("utf-8", errors="replace").splitlines())
        if args.output:
            (args.output / (mode + ".log")).write_text(text, encoding="utf-8")
        if proc.returncode and not args.adapter and "no adapter meets the offscreen device requirements" in text:
            return 77
        require(proc.returncode == 0 and "device teardown:" not in text, text[-2000:])
        if args.strict_validation:
            if args.backend == "vulkan":
                check_layers(text, "sync")
            else:
                evidence = d3d12_evidence(text)
                require(evidence["status"] == "passed", evidence.get("error"))
        rows = [json.loads(line[len("ORIGO_CAPTURE "):]) for line in text.splitlines()
                if line.startswith("ORIGO_CAPTURE ")]
        device, frame = rows[0], rows[-1]
        require(device["type"] == "device" and device["backendKind"] == args.backend
                and frame["type"] == "frame" and frame["graphicsTimelineValue"] == 1
                and frame["graphDump"].count("barrier ") == 3, "invalid graph capture")
        if args.adapter:
            require(args.adapter.lower() in ("luid:" + (device["luid"] or ""), device["uuid"]),
                    "wrong adapter")
        if mode == "off":
            require(len(rows) == 2, "unexpected timing when disabled")
            reference = device, frame
        else:
            require((device, frame) == reference, "device, graph, barriers, point or pixels changed")
            require(len(rows) == 3 and rows[1]["type"] == "gpuTiming", "missing GPU result")
            check_timing(rows[1], names, args.backend)
        print(args.backend, device["name"], mode, "passed")
    return 0


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sandbox", type=Path, required=True)
    parser.add_argument("--backend", choices=("vulkan", "d3d12"), required=True)
    parser.add_argument("--adapter")
    parser.add_argument("--strict-validation", action="store_true")
    parser.add_argument("--output", type=Path)
    sys.exit(run(parser.parse_args()))
