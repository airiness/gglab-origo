"""Launch an offscreen test, export its mapped rows and publish a recipe manifest."""

import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

from src.rhi.tests import offscreen_recipe as recipe
from tools.d3d12_diagnostics import D3D12_DEBUG_ENV, D3D12_PREFIX
from tools.rhi_diagnostics import check_teardown
from tools.vulkan_layers import check_diagnostics, layer_environment, layer_settings


PREFIX = "ORIGO_READBACK "
NO_ADAPTER = 77
ERRORS = (OSError, ValueError, TypeError, KeyError, AttributeError, SyntaxError, subprocess.TimeoutExpired)


def environment(backend, strict):
    if backend == "d3d12":
        settings = {D3D12_DEBUG_ENV: "1" if strict else "0"}
        return settings, {**os.environ, **settings}
    settings = layer_settings("sync") if strict else {}
    return settings, layer_environment(settings) if settings else os.environ.copy()


def launch(args, steps, report, timing):
    exe = args.exe.resolve()
    settings, env = environment(args.backend, args.strict_validation)
    command = [str(exe), "--backend", args.backend]
    if report["recipe"]["fixture"] == recipe.CLEAR:
        command.append("--capture-clears")
        command.extend(str(c) for step in steps for c in step["clear"])
    else:
        env["PATH"] = os.pathsep.join((str(exe.parent), env.get("PATH", "")))
        resolved = shutil.which(exe.name, path=env["PATH"])
        if not resolved or Path(resolved).resolve() != exe:
            raise ValueError(f"PATH did not resolve to {exe}")
        command[0] = resolved if os.name == "nt" else exe.name
        if timing != "off":
            command.extend(["--gpu-timing", timing])
    if args.adapter:
        command.extend(["--adapter", args.adapter])
    if args.row_alignment:
        command.extend(["--readback-row-alignment", str(args.row_alignment)])
    log = args.output / recipe.LOGS[args.backend]
    report["build"] = {"executable": exe.name, "sha256": hashlib.sha256(exe.read_bytes()).hexdigest()}
    report["loader"] = {"log": log.name, "environment": settings}
    with log.open("xb") as stream:
        result = subprocess.run(command, cwd=args.output, env=env, stdout=stream,
                                stderr=subprocess.STDOUT, timeout=60)
    report["readbackExitCode"] = result.returncode
    return log.read_text(encoding="utf-8", errors="replace")


def parse_device(records, execution):
    if not records or not records[0].startswith("device "):
        raise ValueError("Missing readback device")
    _, backend, build, uuid, luid, name = records[0].split(" ", 5)
    device = {"name": name, "backendKind": backend, "executionPath": execution,
              "uuid": None if uuid == "-" else uuid, "luid": None if luid == "-" else luid,
              "backend": {}, "instanceBackend": {}, "queueIndex": 0}
    details = {"runtime": "instanceBackend", "detail": "backend", "driver": "driver"}
    pos = 1
    while pos < len(records):
        kind, _, value = records[pos].partition(" ")
        if kind not in details:
            break
        key, _, text = value.partition(" ")
        device.setdefault(details[kind], {})[key] = text
        pos += 1
    return device, build, records[pos:]


def export_frames(args, steps, report, records):
    device, build, records = parse_device(records, report["executionPath"])
    backend = device["backendKind"]
    if backend != args.backend:
        raise ValueError("Selected backend differs from the request")
    report["device"] = device
    report["build"]["configuration"] = build
    recipe.check_adapter(device, report["requestedAdapter"])
    frames = report["frames"]
    triangle = report["recipe"]["fixture"] == recipe.TRIANGLE
    need_path = triangle
    previous = 0
    for record in records:
        kind, _, value = record.partition(" ")
        if kind == "path" and need_path and value == report["executionPath"]:
            need_path = False
            continue
        if need_path:
            raise ValueError("Missing or incorrect DrawTriangle execution path")
        if kind == "graph" and report["executionPath"] == "graph" and len(frames) == 1 \
                and "graphDump" not in frames[0]:
            result = json.loads(value)
            frames[0]["graphDump"] = result.pop("dump")
            if result:
                if set(result) != {"timing", "queueClock"}:
                    raise ValueError("Unexpected graph timing records")
                report["gpuTiming"] = result["timing"]
                report["queueClock"] = result["queueClock"]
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
        if triangle and previous != 1:
            raise ValueError("Expected DrawTriangle on graphics submission 1")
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
    if report["executionPath"] == "graph" and not frames[0].get("graphDump"):
        raise ValueError("Missing graph execution plan")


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


def capture(args, *, execution=None, timing="off", expected_sha256=None):
    args.output.mkdir(parents=True, exist_ok=True)
    manifest = args.output / "manifest.json"
    # Claim the directory before launching. A killed process leaves a non-passing manifest.
    with manifest.open("x", encoding="utf-8") as stream:
        json.dump({"schemaVersion": 3, "status": "running"}, stream)
    report = {"schemaVersion": 3, "status": "failed", "stage": "recipe", "executionPath": execution or "manual",
              "requestedAdapter": args.adapter or "auto", "rowAlignment": args.row_alignment or 1,
              "frames": [], "validation": {"mode": recipe.MODES[args.backend], "status": "not-checked"}
              if args.strict_validation else recipe.NO_VALIDATION}
    try:
        source, report["recipe"] = recipe.read_recipe(args.recipe)
        if expected_sha256 and report["recipe"]["sha256"] != expected_sha256:
            raise ValueError("Readback input differs from the checked recipe")
        expected = recipe.TRIANGLE if execution else recipe.CLEAR
        if source["fixture"] != expected:
            raise ValueError(f"Expected the {expected} recipe")
        report["setup"] = source["setup"]
        report["stage"] = "readback launch"
        text = launch(args, source["steps"], report, timing)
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
