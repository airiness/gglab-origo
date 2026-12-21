"""Capture two RHI clears or verify archived clear and triangle recipes without a GPU."""

import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

if not __package__:
    sys.path.insert(0, str(Path(__file__).resolve().parents[3]))

from src.rhi.tests import offscreen_recipe as recipe
from tools.d3d12_diagnostics import D3D12_DEBUG_ENV, D3D12_PREFIX
from tools.rhi_diagnostics import check_teardown
from tools.vulkan_layers import check_diagnostics, layer_environment, layer_settings


PREFIX = "ORIGO_READBACK "
NO_ADAPTER = 77
ERRORS = (OSError, ValueError, TypeError, KeyError, AttributeError, SyntaxError, subprocess.TimeoutExpired)


def launch(args, steps, report):
    exe = args.exe.resolve()
    command = [str(exe), "--backend", args.backend, "--capture-clears"]
    command.extend(str(c) for step in steps for c in step["clear"])
    if args.adapter:
        command.extend(["--adapter", args.adapter])
    if args.row_alignment:
        command.extend(["--readback-row-alignment", str(args.row_alignment)])
    if args.backend == "d3d12":
        settings = {D3D12_DEBUG_ENV: "1" if args.strict_validation else "0"}
        env = {**os.environ, **settings}
    else:
        settings = layer_settings("sync") if args.strict_validation else {}
        env = layer_environment(settings) if settings else os.environ.copy()
    log = args.output / recipe.LOGS[args.backend]
    report["build"] = {"executable": exe.name, "sha256": hashlib.sha256(exe.read_bytes()).hexdigest()}
    report["loader"] = {"log": log.name, "environment": settings}
    with log.open("xb") as stream:
        result = subprocess.run(command, cwd=args.output, env=env, stdout=stream,
                                stderr=subprocess.STDOUT, timeout=60)
    report["readbackExitCode"] = result.returncode
    return log.read_text(encoding="utf-8", errors="replace")


def export_frames(args, steps, report, records):
    if not records or not records[0].startswith("device "):
        raise ValueError("Missing readback device")
    _, backend, build, uuid, luid, name = records[0].split(" ", 5)
    if backend != args.backend:
        raise ValueError("Selected backend differs from the request")
    device = {"name": name, "backendKind": backend, "executionPath": "manual",
              "uuid": None if uuid == "-" else uuid, "luid": None if luid == "-" else luid,
              "backend": {}, "instanceBackend": {}, "queueIndex": 0}
    report["device"] = device
    report["build"]["configuration"] = build
    recipe.check_adapter(device, report["requestedAdapter"])
    details = {"runtime": "instanceBackend", "detail": "backend", "driver": "driver"}
    frames = report["frames"]
    previous = 0
    for record in records[1:]:
        kind, _, value = record.partition(" ")
        if kind in details and not frames:
            key, _, text = value.partition(" ")
            device.setdefault(details[kind], {})[key] = text
            continue
        if kind != "frame" or len(frames) >= len(steps):
            raise ValueError(f"Unexpected readback record: {kind}")
        step = steps[len(frames)]
        name = step["id"]
        report["stage"] = f"{name}: readback"
        index, point, width, height, fmt, offset, pitch, data = value.split()
        if int(index) != len(frames) or (int(width), int(height), fmt) != (
                recipe.WIDTH, recipe.HEIGHT, recipe.SETUP["format"]):
            raise ValueError("Unexpected frame order, geometry or format")
        offset, pitch = int(offset), int(pitch)
        recipe.check_layout(backend, offset, pitch, report["rowAlignment"])
        completion = {"queue": "graphics", "value": int(point)}
        previous = recipe.check_point(name, completion, previous)
        path = args.output / (name + ".npy")
        frame = {"id": name, "clear": step["clear"], "artifact": path.name, "completion": completion,
                 "offsetBytes": offset, "rowPitchBytes": pitch}
        frames.append(frame)
        report["stage"] = f"{name}: export"
        recipe.write_pixels(path, bytes.fromhex(data), offset, pitch)
        report["stage"] = f"{name}: compare"
        frame["comparison"] = recipe.compare(path, step)
        recipe.require_match(name, frame["comparison"])
    if len(frames) != len(steps):
        raise ValueError(f"Missing frame: {steps[len(frames)]['id']}")


def process_run(args, steps, report, text):
    report["stage"] = "readback completion"
    code = report["readbackExitCode"]
    records = [line[len(PREFIX):] for line in text.splitlines() if line.startswith(PREFIX)]
    if args.strict_validation:
        report["validation"] = recipe.validation_evidence(args.backend, text)
    check_teardown(text)
    if code == NO_ADAPTER and args.ctest and not args.adapter and records == ["no-adapter"]:
        check_diagnostics(text)
        if any(line.startswith(D3D12_PREFIX) and not line.startswith(
                (D3D12_PREFIX + "probe checked ", D3D12_PREFIX + "dxgi checked "))
               for line in text.splitlines()):
            raise ValueError("D3D12 diagnostics during adapter selection")
        report["status"] = "skipped"
        return
    if code != 0:
        reason = next((line for line in reversed(text.splitlines()) if line.strip()
                       and not line.startswith((PREFIX, D3D12_PREFIX, "[Vulkan Loader]"))), "")
        raise ValueError(f"Readback exit {code}: {reason}; see {report['loader']['log']}")
    report["stage"] = "device"
    export_frames(args, steps, report, records)
    if report["validation"]["status"] == "failed":
        report["stage"] = recipe.MODES[args.backend] + " validation"
        raise ValueError(report["validation"]["error"])
    if not args.strict_validation and args.backend == "vulkan":
        report["stage"] = "Vulkan diagnostics"
        check_diagnostics(text)
    report["status"] = "passed"
    del report["stage"]


def capture(args):
    args.output.mkdir(parents=True, exist_ok=True)
    manifest = args.output / "manifest.json"
    # Claim the directory before launching. A killed process leaves a non-passing manifest.
    with manifest.open("x", encoding="utf-8") as stream:
        json.dump({"schemaVersion": 3, "status": "running"}, stream)
    report = {"schemaVersion": 3, "status": "failed", "stage": "recipe", "executionPath": "manual",
              "requestedAdapter": args.adapter or "auto", "rowAlignment": args.row_alignment or 1,
              "frames": [], "validation": {"mode": recipe.MODES[args.backend], "status": "not-checked"}
              if args.strict_validation else recipe.NO_VALIDATION}
    try:
        source, report["recipe"] = recipe.read_recipe(args.recipe)
        if source["fixture"] != recipe.CLEAR:
            raise ValueError("RHI clear capture requires the offscreen-clear/v1 recipe")
        report["setup"] = source["setup"]
        report["stage"] = "readback launch"
        text = launch(args, source["steps"], report)
        process_run(args, source["steps"], report, text)
    except ERRORS as error:
        report["error"] = str(error)
    with tempfile.NamedTemporaryFile("w", dir=args.output, delete=False, encoding="utf-8") as stream:
        json.dump(report, stream, indent=2, ensure_ascii=False)
        stream.write("\n")
    os.replace(stream.name, manifest)
    if report["status"] == "failed":
        raise ValueError(f"{report['stage']}: {report['error']}")
    return report


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--output", type=Path, help="capture to a fresh run directory")
    mode.add_argument("--verify", type=Path, help="read a published run without starting a device")
    mode.add_argument("--ctest", action="store_true", help="temporary run; allow no-adapter skip on auto")
    parser.add_argument("--exe", type=Path, help="origo-rhi-readback-tests executable for capture")
    parser.add_argument("--backend", choices=tuple(recipe.LOGS))
    parser.add_argument("--adapter", type=recipe.adapter_id, help="UUID or luid:<16 hex digits>")
    parser.add_argument("--row-alignment", type=int)
    parser.add_argument("--recipe", type=Path, default=recipe.RECIPES / "red-cyan.json")
    parser.add_argument("--strict-validation", action="store_true")
    parser.add_argument("--execution", choices=("manual", "graph"), help="require this path on verification")
    args = parser.parse_args(argv)
    if args.verify:
        if args.exe or args.backend or args.adapter or args.row_alignment is not None:
            parser.error("--exe, --backend, --adapter and --row-alignment are capture options")
    elif not args.exe or not args.backend or args.execution:
        parser.error("capture requires --exe and --backend; --execution applies to --verify")
    alignment = args.row_alignment
    if alignment is not None and (not 0 < alignment <= 0xffffffff or alignment & (alignment - 1)):
        parser.error("--row-alignment must be a nonzero uint32 power of two")
    try:
        if args.ctest:
            with tempfile.TemporaryDirectory() as directory:
                args.output = Path(directory)
                try:
                    if capture(args)["status"] == "skipped":
                        print("No suitable readback adapter")
                        return NO_ADAPTER
                    report = recipe.verify(args.output, args.recipe, strict=args.strict_validation)
                except ERRORS:
                    log = args.output / recipe.LOGS[args.backend]
                    if log.exists():
                        print(log.read_text(encoding="utf-8", errors="replace"), file=sys.stderr)
                    raise
        elif args.verify:
            report = recipe.verify(args.verify, args.recipe, execution=args.execution, strict=args.strict_validation)
        else:
            report = capture(args)
        for frame in report["frames"]:
            comparison = frame["comparison"]
            print(f"{frame['id']}: {comparison['matched']}/{comparison['total']} pixels, "
                  f"graphics timeline {frame['completion']['value']}, "
                  f"offset {frame['offsetBytes']}, pitch {frame['rowPitchBytes']}")
        if not args.ctest:
            print((args.output or args.verify) / "manifest.json")
        return 0
    except ERRORS as error:
        print(f"Offscreen recipe failed: {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
