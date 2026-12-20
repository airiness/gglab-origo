"""Validate one explicitly selected graphics queue and optionally measure timestamp overhead."""

import argparse
from collections import defaultdict
import hashlib
import json
import math
import os
from pathlib import Path
import re
from statistics import median
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[3]))
from tools.d3d12_diagnostics import D3D12_DEBUG_ENV, D3D12_PREFIX, d3d12_evidence
from tools.vulkan_layers import API_DUMP_LAYER, VALIDATION_LAYER, check_layers, layer_environment, layer_settings


DENSITIES = (0, 2, 8, 32, 128, 256)
CASES = [("off", 0)] + [(mode, n) for mode in ("cluster", "spread") for n in DENSITIES]
SAMPLES = 300
BLOCKS = 3


def require(ok, message):
    if not ok:
        raise ValueError(message)


def run(args, block=None):
    cmd = [str(args.exe), args.backend, "--adapter", args.adapter]
    env = os.environ.copy()
    path = args.output / "validation.log"
    if block is not None:
        path = args.output / f"block-{block}.log"
        cmd.extend(["--benchmark", str(block)])
        env.pop(D3D12_DEBUG_ENV, None)
        if args.backend == "vulkan":
            env = layer_environment({"VK_LOADER_DEBUG": "layer", "VK_LOADER_LAYERS_DISABLE":
                                     f"{VALIDATION_LAYER},{API_DUMP_LAYER}"})
            env.pop("VK_LOADER_LAYERS_ENABLE", None)
    elif args.backend == "vulkan":
        env = layer_environment(layer_settings("sync"))
    else:
        env[D3D12_DEBUG_ENV] = "1"
    # Loader diagnostics can arrive in the middle of a buffered CSV row during shutdown.
    diagnostics = path.with_suffix(".stderr.log")
    with path.open("wb") as log, diagnostics.open("wb") as errors:
        result = subprocess.run(cmd, env=env, stdout=log, stderr=errors, timeout=180)
    output = "\n".join(path.read_text(encoding="utf-8", errors="replace").splitlines()) + "\n"
    text = output + "\n".join(diagnostics.read_text(encoding="utf-8", errors="replace").splitlines()) + "\n"
    require(result.returncode == 0 and "\npassed\n" in output and "device teardown:" not in text,
            f"{cmd} failed ({result.returncode}), see {path}")
    if block is not None:
        require(D3D12_PREFIX not in text and not re.search(
            rf'Insert(?:ed)? (?:device|instance) layer "({VALIDATION_LAYER}|{API_DUMP_LAYER})"', text),
            "measurement included validation or API dump")
        evidence = None
    elif args.backend == "vulkan":
        evidence = {"mode": "sync", "layers": check_layers(text, "sync")}
    else:
        evidence = d3d12_evidence(text, allowed_warnings=())
        require(evidence["status"] == "passed", evidence.get("error"))

    def rows(tag):
        return [line.split(",", 2 if tag == "detail" else -1)[1:] for line in output.splitlines() if line.startswith(tag + ",")]

    device, = rows("device")
    require(device[:2] == [args.backend, args.adapter], "unexpected adapter")
    (domain, bits, period, frequency, capacity, stage), = rows("clock")
    require(int(domain) and 0 < int(bits) <= 64 and int(capacity) >= max(DENSITIES) + 2,
            "invalid timestamp capabilities")
    require(stage == ("all-commands" if args.backend == "vulkan" else "end-of-pipe"), "wrong stage")
    tick_ns = float(period) if stage == "all-commands" else 1e9 / int(frequency)
    require(0 < tick_ns < math.inf, "invalid timebase")
    identity = dict(device=device, details=dict(rows("detail")), bits=int(bits), tickNs=tick_ns,
                    frequency=int(frequency), capacity=int(capacity), stage=stage)
    if block is None:
        pages = rows("page")
        require(len(pages) == 16, "missing page generation")
        ids = [pages[0][0], pages[1][0]]
        require(ids[0] != ids[1], "aliased pages")
        for i, row in enumerate(pages):
            page, generation, point, count, start, end, delta, bound = map(int, row)
            iteration, slot = divmod(i, 2)
            expected = ((9, 2), (2, max(DENSITIES) + 2))[iteration % 2][slot]
            require(page == int(ids[slot]) and generation == iteration + 1 + slot
                    and point == 2 * iteration + 2 - slot and count == expected
                    and (end - start) % (1 << int(bits)) == delta and bound + tick_ns < (1 << int(bits)) * tick_ns
                    and delta * tick_ns <= bound + tick_ns,
                    f"incorrect page or completion: {row}")
        require([(mode, int(n)) for mode, n, *_ in rows("work")] == CASES[1:], "missing workload")
        for mode, inner, total, ticks, ns in rows("work"):
            require(int(total) == int(inner) + 2 and math.isclose(int(ticks) * tick_ns, float(ns)),
                    "wrong outer interval")
    return identity, evidence, rows("batch")


def benchmark(args, identity):
    pairs = defaultdict(list)
    gpu = defaultdict(list)
    for block in range(BLOCKS):
        actual, _, batches = run(args, block)
        require(actual == identity and len(batches) == 4 * len(CASES), "incomplete or mismatched block")
        for i in range(0, len(batches), 4):
            case = batches[i][1], int(batches[i][2])
            require(case in CASES and len(pairs[case]) == 2 * block, "wrong or repeated case")
            order = "ABBA" if (block + CASES.index(case)) % 2 == 0 else "BAAB"
            for start in (0, 2):
                times = {}
                for phase in (start, start + 1):
                    number, mode, n, j, side, placement, ns, count, *raw = batches[i + phase]
                    require((int(number), mode, int(n), int(j), side) == (block, *case, phase, order[phase])
                            and placement == (mode if side == "B" else "off"), "wrong pair order")
                    require(int(ns) > 0 and int(count) == SAMPLES
                            and len(raw) == (0 if placement == "off" else SAMPLES), "wrong sample count")
                    times[side] = int(ns) / SAMPLES / 1000
                    gpu[case].extend(map(int, raw))
                delta = times["B"] - times["A"]
                pairs[case].append(dict(block=block, order=order[start:start + 2], aUs=times["A"],
                                        bUs=times["B"], deltaUs=delta, percent=100 * delta / times["A"]))

    rows = []
    for mode, n in CASES:
        case = mode, n
        trials = pairs[case]
        require(len(trials) == 2 * BLOCKS, "missing pair")
        wall = {order: {key: median(t[key] for t in trials if order in ("all", t["order"]))
                        for key in ("deltaUs", "percent")} for order in ("AB", "BA", "all")}
        row = dict(mode=mode, inner=n, pairs=trials, serial=wall,
                   medianAbsUs=median(abs(t["deltaUs"]) for t in trials),
                   medianAbsPercent=median(abs(t["percent"]) for t in trials))
        if mode != "off":
            ticks = sorted(gpu[case])
            require(len(ticks) == 2 * BLOCKS * SAMPLES and ticks[0] >= 0, "missing or negative tick")
            tick_us = identity["tickNs"] / 1000
            p50 = ticks[math.ceil(len(ticks) * 0.5) - 1] * tick_us
            row["gpu"] = dict(samples=len(ticks), zeros=ticks.count(0), p50Us=p50,
                              p95Us=ticks[math.ceil(len(ticks) * 0.95) - 1] * tick_us,
                              maxUs=ticks[-1] * tick_us)
            if n:
                previous = rows[-1]
                row["gpu"]["extraPairUs"] = (p50 - previous["gpu"]["p50Us"]) * 2 / (n - previous["inner"])
        rows.append(row)
    return rows


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", type=Path, required=True)
    parser.add_argument("--backend", choices=("vulkan", "d3d12"), required=True)
    parser.add_argument("--adapter", required=True, type=str.lower, help="luid:... as printed by the test")
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--benchmark", action="store_true", help="also run three blocks without test layers")
    args = parser.parse_args()
    args.exe = args.exe.resolve(strict=True)
    args.output.mkdir(parents=True, exist_ok=False)
    identity, evidence, _ = run(args)
    report = dict(identity=identity, validation=evidence, exeSha256=hashlib.sha256(args.exe.read_bytes()).hexdigest())
    if args.benchmark:
        report["benchmark"] = benchmark(args, identity)
    path = args.output / "report.json"
    path.write_text(json.dumps(report, indent=2, allow_nan=False) + "\n", encoding="utf-8")
    print(*identity["device"], identity["tickNs"], "ns/tick", path)


if __name__ == "__main__":
    main()
