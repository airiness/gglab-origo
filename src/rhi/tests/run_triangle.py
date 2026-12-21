"""Check DrawTriangle on the RHI, compare RenderGraph, or verify four GPU timing modes."""

import argparse
from contextlib import nullcontext
import math
from pathlib import Path
import sys
import tempfile

if not __package__:
    sys.path.insert(0, str(Path(__file__).resolve().parents[3]))

from src.rhi.tests import offscreen_recipe as recipe
from src.rhi.tests import readback, triangle_deployment


TRIANGLE = recipe.RECIPES / "draw-triangle.json"
TIMED_PASSES = {"graph": [], "draw": ["DrawTriangle"], "all": ["DrawTriangle", "ReadColor"]}


def require(condition, message):
    if not condition:
        raise ValueError(message)


def check_timing(report, mode):
    if mode == "off":
        require("gpuTiming" not in report and "queueClock" not in report, "GPU timing present when disabled")
        return
    require("gpuTiming" in report and "queueClock" in report, "Missing GPU timing result")
    sample = report["gpuTiming"]
    clock = sample["clock"]
    require(clock == report["queueClock"], "Sample clock differs from the graphics queue clock")
    bits = clock["validBits"]
    require(type(bits) is int and 0 < bits <= 64, "Invalid timestamp bit width")
    if report["device"]["backendKind"] == "vulkan":
        require(clock["stage"] == "all-commands", "Wrong Vulkan timestamp stage")
        period = clock["nanosecondsPerTick"]
        require(type(period) in (float, int) and 0 < period < math.inf, "Invalid Vulkan timestamp period")
    else:
        require(clock["stage"] == "end-of-pipe", "Wrong D3D12 timestamp stage")
        frequency = clock["ticksPerSecond"]
        require(type(frequency) is int and 0 < frequency < 1 << 64, "Invalid D3D12 timestamp frequency")
        period = 1e9 / frequency

    # A sub-wrap interval can still cross a whole counter's worth of tick boundaries.
    wrap = 1 << bits
    bound = sample["upperBoundNs"]
    require(type(bound) is int and 0 <= bound < 1 << 64 and bound + period < wrap * period,
            "Ambiguous timestamp wrap")
    ticks = sample["ticks"]
    names = TIMED_PASSES[mode]
    require(type(sample["graphicsTimelineValue"]) is int and sample["graphicsTimelineValue"] == 1,
            "Wrong GPU timing submission")
    require(len(ticks) == 2 + 2 * len(names) and all(type(t) is int and 0 <= t < 1 << 64 for t in ticks),
            "Invalid GPU markers")
    offsets = [(tick - ticks[0]) % wrap for tick in ticks]
    require(all(a <= b for a, b in zip(offsets, offsets[1:])), "Misordered GPU markers")
    duration = offsets[-1] * period
    require(duration <= bound + period and math.isclose(duration, sample["graphNanoseconds"]),
            "Incorrect graph interval")
    require([item["name"] for item in sample["passes"]] == names, "Unexpected timed pass selection")
    for index, item in enumerate(sample["passes"]):
        start = 1 + 2 * index
        require((item["pass"], item["begin"], item["end"]) == (index, start, start + 1),
                f"Wrong markers for {names[index]}")
        expected = (offsets[start + 1] - offsets[start]) * period
        require(math.isclose(expected, item["nanoseconds"]), f"Incorrect {names[index]} interval")


def check_graph(frame):
    lines = frame["graphDump"].splitlines()
    require('p0 "DrawTriangle" graphics' in lines and 'p1 "ReadColor" copy' in lines,
            "Missing DrawTriangle or ReadColor pass")
    end = frame["offsetBytes"] + (recipe.HEIGHT - 1) * frame["rowPitchBytes"] + recipe.ROW_BYTES
    expected = [
        "barrier r0 color mip[0,1) layer[0,1) before p0 Undefined -> ColorAttachment "
        "None@None -> ColorAttachmentWrite@ColorAttachmentOutput",
        "barrier r0 color mip[0,1) layer[0,1) before p1 ColorAttachment -> CopySource "
        "ColorAttachmentWrite@ColorAttachmentOutput -> CopyRead@Copy",
        f"barrier r1 bytes[0,{end}) at export CopyWrite@Copy -> HostRead@Host",
    ]
    barriers = [line.split(" h", 1)[0] for line in lines if line.startswith("barrier ")]
    require(barriers == expected, f"Unexpected DrawTriangle barriers: {barriers}")


def compare(reference, current):
    first, pixels = reference
    second, other = current
    # A different adapter can round green differently within the recipe's tolerance.
    identity = ("backendKind", "uuid", "luid")
    require(all(first["device"][key] == second["device"][key] for key in identity),
            "Cannot compare DrawTriangle captures from different backends or adapters")
    a, b = first["frames"][0], second["frames"][0]
    require(all(a[key] == b[key] for key in ("completion", "offsetBytes", "rowPitchBytes")),
            "DrawTriangle submission or footprint changed")
    if first["executionPath"] == "graph":
        require(first["device"] == second["device"] and a["graphDump"] == b["graphDump"],
                "Device, graph or barriers changed with GPU timing")
    for i, (left, right) in enumerate(zip(pixels, other)):
        if left != right:
            pixel, channel = divmod(i, recipe.RGBA_BYTES)
            y, x = divmod(pixel, recipe.WIDTH)
            raise ValueError(f"DrawTriangle difference at ({x}, {y}) {'RGBA'[channel]}: {left} vs {right}")


def verify(directory, execution, mode, strict=False):
    report = recipe.verify(directory, TRIANGLE, execution=execution, strict=strict)
    frame, = report["frames"]
    require(frame["completion"]["value"] == 1, "Expected graphics submission 1")
    if execution == "graph":
        check_graph(frame)
    else:
        require("graphDump" not in frame, "Unexpected graph on the manual path")
    check_timing(report, mode)
    return report, recipe.read_pixels(directory / frame["artifact"])


def run(args, root):
    if args.deployment:
        return triangle_deployment.run(args, root)
    if args.timing:
        runs = [(mode, "graph", mode) for mode in ("off", *TIMED_PASSES)]
    else:
        runs = [("manual", "manual", "off")]
        if args.graph or args.verify:
            runs.append(("graph", "graph", "off"))
    reference = None
    clock = None
    for name, execution, mode in runs:
        directory = root / name
        try:
            if not args.verify:
                capture = argparse.Namespace(exe=getattr(args, execution), backend=args.backend,
                    adapter=args.adapter, output=directory, ctest=args.ctest and reference is None,
                    strict_validation=args.strict_validation, recipe=TRIANGLE, row_alignment=None)
                report = readback.capture(capture, execution=execution, timing=mode)
                if report["status"] == "skipped":
                    print("No suitable DrawTriangle adapter")
                    return readback.NO_ADAPTER
            current = verify(directory, execution, mode, args.strict_validation)
            report = current[0]
            if reference is None:
                reference = current
            else:
                compare(reference, current)
            if mode != "off":
                if clock is None:
                    clock = report["queueClock"]
                require(report["queueClock"] == clock, "Graphics queue clock changed across modes")
            device = report["device"]
            comparison = report["frames"][0]["comparison"]
            print(f"{device['backendKind']} {device['name']} {execution} timing={mode}: "
                  f"{comparison['matched']}/{comparison['total']} pixels, graphics timeline 1")
        except readback.ERRORS as error:
            if args.ctest:
                log = directory / recipe.LOGS[args.backend]
                if log.exists():
                    print(log.read_text(encoding="utf-8", errors="replace"), file=sys.stderr)
            raise ValueError(f"{name}: {error}") from error
    return 0


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    output = parser.add_mutually_exclusive_group(required=True)
    output.add_argument("--ctest", action="store_true", help="temporary output; allow Auto to skip on no adapter")
    output.add_argument("--output", type=Path, help="fresh directory for captures")
    output.add_argument("--verify", type=Path, help="recheck a manual/graph pair or --timing set offline")
    parser.add_argument("--backend", choices=tuple(recipe.LOGS))
    parser.add_argument("--adapter", type=recipe.adapter_id)
    parser.add_argument("--strict-validation", action="store_true")
    parser.add_argument("--manual", type=Path, help="origo-rhi-triangle-tests")
    parser.add_argument("--graph", type=Path, help="origo-rendergraph-triangle-tests")
    action = parser.add_mutually_exclusive_group()
    action.add_argument("--timing", action="store_true", help="check off, graph, draw and all")
    action.add_argument("--deployment", action="store_true", help="exercise isolated shader failures")
    parser.add_argument("--clear", type=Path, help="origo-rhi-readback-tests for deployment checks")
    parser.add_argument("--shaderc", type=Path, help="build a container with only the opposite profile")
    parser.add_argument("--manifest", type=Path, help="triangle manifest for the opposite profile")
    parser.add_argument("--configuration", default="Release")
    parser.add_argument("--check-unavailable", action="store_true", help="expect the other backend to be absent")
    args = parser.parse_args(argv)
    if args.verify:
        if args.backend or args.adapter or args.manual or args.graph or args.deployment:
            parser.error("--verify accepts --timing and --strict-validation only")
    elif not args.backend or (not args.timing and not args.manual):
        parser.error("capture requires --backend and --manual, or --backend --timing --graph")
    elif args.timing and (not args.graph or args.manual):
        parser.error("--timing requires only the --graph executable")
    if bool(args.shaderc) != bool(args.manifest):
        parser.error("--shaderc and --manifest must be provided together")
    if args.deployment and not args.clear:
        parser.error("--deployment requires --clear")
    if not args.deployment and (args.clear or args.shaderc or args.check_unavailable):
        parser.error("--clear, --shaderc and --check-unavailable require --deployment")
    try:
        if args.output:
            args.output.mkdir(parents=True, exist_ok=False)
        with tempfile.TemporaryDirectory() if args.ctest else nullcontext(args.output or args.verify) as root:
            return run(args, Path(root))
    except readback.ERRORS as error:
        print(f"DrawTriangle failed: {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
