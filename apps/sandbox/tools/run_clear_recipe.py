"""Run or independently verify the two-frame offscreen clear recipe."""

import argparse
import ast
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import uuid

ROOT = Path(__file__).resolve().parents[3]
if not __package__:  # Allow direct execution as well as python -m.
    sys.path.insert(0, str(ROOT))

from tools.d3d12_diagnostics import D3D12_DEBUG_ENV, D3D12_VALIDATION, d3d12_evidence
from tools.rhi_diagnostics import check_teardown
from tools.vulkan_layers import check_layers, layer_environment, layer_settings


DEFAULT_RECIPE = ROOT / "apps/sandbox/recipes/red-cyan.json"
DEFAULT_SANDBOX = ROOT / "build/windows-vs2026-x64/Develop/origo-sandbox.exe"
TRIANGLE_FIXTURE = "offscreen-draw-triangle/v1"
FIXTURE_FRAMES = {"offscreen-clear/v1": ("red", "cyan"), TRIANGLE_FIXTURE: ("triangle",)}
NPY_MAGIC = b"\x93NUMPY\x01\x00"
NPY_HEADER_LENGTH = struct.Struct("<H")
NPY_PREAMBLE_SIZE = len(NPY_MAGIC) + NPY_HEADER_LENGTH.size
NPY_HEADER_ALIGNMENT = 64
# Version 3 identifies the backend and separates its instance and adapter details.
SCHEMA_VERSION = 3
VERIFIABLE_SCHEMA_VERSIONS = (1, 2, 3)
VULKAN_VALIDATION = "sync"
D3D12_ROW_ALIGNMENT = 256
D3D12_OFFSET_ALIGNMENT = 512


def read_adapter(value):
    if value.startswith("luid:"):
        if re.fullmatch(r"luid:[0-9a-fA-F]{16}", value):
            return value.lower()
        raise argparse.ArgumentTypeError("Expected luid: and 16 hexadecimal digits")
    try:
        return str(uuid.UUID(value))
    except ValueError as error:
        raise argparse.ArgumentTypeError("Expected an adapter UUID or LUID") from error


def read_recipe(path):
    source = path.read_bytes()
    recipe = json.loads(source)
    setup = {"target": "offscreen", "format": "RGBA8_UNORM", "resolution": [7, 5]}
    fixture = recipe["fixture"]
    if (recipe["recipeVersion"] != 1 or fixture not in FIXTURE_FRAMES
            or recipe["setup"] != setup):
        raise ValueError("Expected a supported fixture with a 7x5 offscreen RGBA8_UNORM target")
    steps = recipe["steps"]
    if tuple(step["id"] for step in steps) != FIXTURE_FRAMES[fixture]:
        raise ValueError(f"Unexpected steps for {fixture}")
    for step in steps:
        clear, expected = step["clear"], step["expectRGBA8"]
        if (step["capture"] != "color" or len(clear) != 4 or len(expected) != 4
                or not all(type(c) in (int, float) and 0 <= c <= 1 for c in clear)
                or not all(type(c) is int and 0 <= c <= 255 for c in expected)):
            raise ValueError(f"Invalid color step: {step['id']}")
        if fixture == TRIANGLE_FIXTURE and clear != [0, 0, 0, 1]:
            raise ValueError("DrawTriangle uses an opaque black clear")
        if "toleranceRGBA8" in step and (fixture != TRIANGLE_FIXTURE or
                                        step["toleranceRGBA8"] != [0, 1, 0, 0]):
            raise ValueError("DrawTriangle allows one quantization level in green")
    return recipe, hashlib.sha256(source).hexdigest()


def write_rgba8_npy(stream, data, width, height, offset, row_pitch):
    row_bytes = width * 4
    if (width <= 0 or height <= 0 or offset < 0 or row_pitch < row_bytes
            or offset + (height - 1) * row_pitch + row_bytes > len(data)):
        raise ValueError("RGBA8 rows exceed the readback range or overlap")
    header = repr({"descr": "|u1", "fortran_order": False, "shape": (height, width, 4)}).encode("ascii")
    newline = b"\n"
    padding = -(NPY_PREAMBLE_SIZE + len(header) + len(newline)) % NPY_HEADER_ALIGNMENT
    header += b" " * padding + newline
    stream.write(NPY_MAGIC + NPY_HEADER_LENGTH.pack(len(header)) + header)
    for y in range(height):
        start = offset + y * row_pitch
        stream.write(data[start:start + row_bytes])


def read_rgba8_npy(stream, width, height):
    if stream.read(len(NPY_MAGIC)) != NPY_MAGIC:
        raise ValueError("Expected an NPY 1.0 array")
    length = stream.read(NPY_HEADER_LENGTH.size)
    if len(length) != NPY_HEADER_LENGTH.size:
        raise ValueError("Truncated NPY header length")
    header_size, = NPY_HEADER_LENGTH.unpack(length)
    header = ast.literal_eval(stream.read(header_size).decode("ascii").strip())
    if header != {"descr": "|u1", "fortran_order": False, "shape": (height, width, 4)}:
        raise ValueError(f"Unexpected NPY type, shape or order: {header!r}")
    size = width * height * 4
    data = stream.read(size + 1)
    if len(data) != size:
        raise ValueError(f"Expected {size} bytes of RGBA8 pixels")
    return data


def compare_artifact(path, width, height, expected, tolerance=None):
    with path.open("rb") as stream:
        pixels = read_rgba8_npy(stream, width, height)
    comparison = {"expectedRGBA8": expected, "total": width * height, "matched": 0}
    color = bytes(expected)
    if tolerance is not None:
        comparison["toleranceRGBA8"] = tolerance
    for i in range(width * height):
        actual = pixels[i * 4:i * 4 + 4]
        if actual == color or (tolerance is not None and
                              all(abs(a - b) <= limit for a, b, limit in zip(actual, color, tolerance))):
            comparison["matched"] += 1
        elif "firstMismatch" not in comparison:
            comparison["firstMismatch"] = {"x": i % width, "y": i // width, "actualRGBA8": list(actual)}
    return comparison


def require_match(frame_id, comparison):
    if "firstMismatch" in comparison:
        pixel = comparison["firstMismatch"]
        raise ValueError(f"{frame_id} mismatch at ({pixel['x']}, {pixel['y']}): "
                         f"expected {comparison['expectedRGBA8']}, got {pixel['actualRGBA8']}")


def capture_records(args, recipe, report, *, launch_from_path=False):
    if args.backend == "d3d12":
        env = os.environ.copy()
        env[D3D12_DEBUG_ENV] = "1" if args.strict_validation else "0"
        settings = (D3D12_DEBUG_ENV,)
        log_name = "d3d12.log"
    else:
        strict_settings = layer_settings("sync") if args.strict_validation else {}
        env = layer_environment(strict_settings) if strict_settings else os.environ.copy()
        debug = list(filter(None, env.get("VK_LOADER_DEBUG", "").split(",")))
        if "layer" not in debug and "all" not in debug:
            debug.append("layer")
        env["VK_LOADER_DEBUG"] = ",".join(debug)
        settings = ("VK_LOADER_DEBUG", "VK_INSTANCE_LAYERS", "VK_LOADER_LAYERS_ENABLE",
                    "VK_LOADER_LAYERS_DISABLE", "VK_LOADER_LAYERS_ALLOW", "VK_LAYER_PATH", "VK_ADD_LAYER_PATH", *strict_settings)
        log_name = "loader.log"
    loader = {"log": log_name, "environment": {k: env[k] for k in settings if k in env}}
    report["loader"] = loader
    sandbox = args.sandbox.resolve()
    command = [str(sandbox)]
    if recipe["fixture"] == TRIANGLE_FIXTURE:
        command.append("--capture-triangle")
        if report["executionPath"] == "graph":
            command.extend(["--execution", "graph"])
    else:
        command.append("--capture-clears")
        for step in recipe["steps"]:
            command.extend(str(c) for c in step["clear"])
    if args.row_alignment is not None:
        command.extend(["--readback-row-alignment", str(args.row_alignment)])
    if args.adapter:
        command.extend(["--adapter", str(args.adapter)])
    command.extend(["--backend", args.backend])
    launch = {}
    if launch_from_path:
        env["PATH"] = os.pathsep.join(filter(None, (str(sandbox.parent), env.get("PATH"))))
        executable = shutil.which(sandbox.name, path=env["PATH"])
        if executable is None or Path(executable).resolve() != sandbox:
            raise ValueError(f"PATH did not resolve to {sandbox}")
        # Supply the resolved executable separately so Windows receives the bare name as argv[0].
        command[0] = sandbox.name
        launch = {"executable": executable, "cwd": args.output.resolve()}
    log_path = args.output / loader["log"]
    with log_path.open("xb") as log:
        result = subprocess.run(command, env=env, stdout=log, stderr=subprocess.STDOUT, timeout=60,
                                **launch)
    report["sandboxExitCode"] = result.returncode
    return read_capture_log(log_path, loader if args.backend == "vulkan" else None)


def read_capture_log(log_path, loader):
    inserted = {"instance": [], "device": []}
    observed = {"instance": False, "device": False}
    layer_types = {}
    stack_layer = None
    records = []
    with log_path.open(encoding="utf-8", errors="replace") as log:
        for line in log:
            if line.startswith("ORIGO_CAPTURE "):
                records.append(json.loads(line[len("ORIGO_CAPTURE "):]))
            elif loader is not None and "[Vulkan Loader]" in line:
                match = re.search(r'Insert(?:ed)? (instance|device) layer "([^"]+)"', line)
                if match:
                    scope, name = match.groups()
                    if name not in inserted[scope]:
                        inserted[scope].append(name)
                    observed[scope] = True
                stack = re.search(r"vkCreate(Instance|Device) layer callstack", line)
                if stack:
                    observed[stack[1].lower()] = True
                # The loader prints each active layer name followed by its manifest type.
                layer_type = re.search(r"Type:\s+(Implicit|Explicit)\s*$", line)
                if stack_layer and layer_type:
                    layer_types[stack_layer] = layer_type[1].lower()
                entry = re.search(r"(?:LAYER|DRIVER):\s+(VK_LAYER_\S+)\s*$", line)
                stack_layer = entry[1] if entry else None
    # null means the loader did not report its chain; [] means it reported an empty chain.
    if loader is not None:
        loader["insertedLayers"] = {
            scope: [{"name": name, "type": layer_types.get(name)} for name in names] if observed[scope] else None
            for scope, names in inserted.items()
        }
    return records


def process_frames(args, recipe, report, records):
    width, height = recipe["setup"]["resolution"]
    steps = recipe["steps"]
    previous = 0
    for record in records:
        kind = record["type"]
        if kind == "error":
            report["backendError"] = record
            index = record["frameIndex"]
            report["stage"] = (f"{steps[index]['id']}: GPU"
                               if type(index) is int and 0 <= index < len(steps)
                               else "device initialization")
            raise ValueError(f"{record['operation']}: {record['message']}")
        if kind == "device" and "device" not in report:
            if record["backendKind"] != args.backend:
                raise ValueError("Selected backend differs from the requested backend")
            if record.get("executionPath", "manual") != report["executionPath"]:
                raise ValueError("Sandbox used a different execution path")
            report["device"] = {k: v for k, v in record.items() if k not in ("build", "type")}
            report["build"]["configuration"] = record["build"]
            if args.adapter:
                requested = str(args.adapter)
                field = "luid" if requested.startswith("luid:") else "uuid"
                if record[field] != requested.split(":")[-1]:
                    raise ValueError(f"Selected GPU differs from the requested {field.upper()}")
            continue
        index = len(report["frames"])
        if (kind != "frame" or "device" not in report or index >= len(steps)
                or record["index"] != index):
            raise ValueError("Unexpected sandbox capture record or frame order")
        step = steps[index]
        name = step["id"]
        point = record["graphicsTimelineValue"]
        report["stage"] = f"{name}: readback"
        if (record["width"], record["height"], record["format"]) != (width, height, recipe["setup"]["format"]):
            raise ValueError("Readback geometry or format differs from the recipe")
        if args.row_alignment is not None and record["rowPitchBytes"] % args.row_alignment:
            raise ValueError("Readback row pitch does not satisfy the requested alignment")
        if args.backend == "d3d12" and (
                record["rowPitchBytes"] % D3D12_ROW_ALIGNMENT
                or record["offsetBytes"] <= 0
                or record["offsetBytes"] % D3D12_OFFSET_ALIGNMENT):
            raise ValueError("D3D12 readback did not exercise the aligned placed footprint")
        if type(point) is not int or point <= previous:
            raise ValueError(f"Graphics completion point {point} did not advance past {previous}")
        previous = point
        path = args.output / (name + ".npy")
        frame = {"id": name, "clear": step["clear"], "artifact": path.name,
                 "completion": {"queue": "graphics", "value": point},
                 "offsetBytes": record["offsetBytes"], "rowPitchBytes": record["rowPitchBytes"]}
        if report["executionPath"] == "graph":
            if not record.get("graphDump"):
                raise ValueError("Graph capture omitted its execution plan")
            frame["graphDump"] = record["graphDump"]
        report["frames"].append(frame)
        report["stage"] = f"{name}: export"
        with path.open("xb") as output:
            write_rgba8_npy(output, bytes.fromhex(record["bytes"]), width, height,
                            frame["offsetBytes"], frame["rowPitchBytes"])
        report["stage"] = f"{name}: compare"
        frame["comparison"] = compare_artifact(path, width, height, step["expectRGBA8"],
                                               step.get("toleranceRGBA8"))
        require_match(name, frame["comparison"])
    report["stage"] = "sandbox completion"
    if report["sandboxExitCode"] or len(report["frames"]) != len(steps):
        raise ValueError(f"Incomplete capture (sandbox exit {report['sandboxExitCode']}); "
                         f"see {report['loader']['log']}")
    check_teardown((args.output / report["loader"]["log"]).read_text(encoding="utf-8", errors="replace"))


def sync_evidence(directory):
    text = (directory / "loader.log").read_text(encoding="utf-8", errors="replace")
    try:
        layers = check_layers(text, "sync")
    except ValueError as error:
        return {"mode": VULKAN_VALIDATION, "status": "failed", "error": str(error)}
    return {"mode": VULKAN_VALIDATION, "status": "passed", "observedDeviceLayers": layers}


def validation_mode(backend):
    return D3D12_VALIDATION if backend == "d3d12" else VULKAN_VALIDATION


def validation_evidence(directory, mode):
    if mode == D3D12_VALIDATION:
        return d3d12_evidence((directory / "d3d12.log").read_text(encoding="utf-8", errors="replace"))
    return sync_evidence(directory)


def validation_stage(mode):
    return "D3D12 Debug Layer validation" if mode == D3D12_VALIDATION else "synchronization validation"


def capture(args, *, launch_from_path=False):
    args.output.mkdir(parents=True, exist_ok=True)
    manifest = args.output / "manifest.json"
    # Claim a run before writing its artifacts, including when two runners start together.
    with manifest.open("x", encoding="utf-8") as stream:
        json.dump({"schemaVersion": SCHEMA_VERSION, "status": "running"}, stream)
    mode = validation_mode(args.backend) if args.strict_validation else "not-required"
    execution = getattr(args, "execution", None) or "manual"
    report = {"schemaVersion": SCHEMA_VERSION, "status": "failed", "stage": "recipe",
              "executionPath": execution,
              "requestedAdapter": str(args.adapter) if args.adapter else "auto", "frames": [],
              "validation": {"mode": mode, "status": "not-checked"}}
    try:
        recipe, digest = read_recipe(args.recipe)
        if execution == "graph" and recipe["fixture"] != TRIANGLE_FIXTURE:
            raise ValueError("The graph execution path requires the DrawTriangle recipe")
        report["recipe"] = {"version": recipe["recipeVersion"], "fixture": recipe["fixture"], "sha256": digest}
        report["setup"] = recipe["setup"]
        report["stage"] = "sandbox launch"
        report["build"] = {"executable": args.sandbox.name,
                           "sha256": hashlib.sha256(args.sandbox.read_bytes()).hexdigest()}
        records = capture_records(args, recipe, report, launch_from_path=launch_from_path)
        if args.strict_validation:
            report["stage"] = validation_stage(mode)
            report["validation"] = validation_evidence(args.output, mode)
        report["stage"] = "sandbox capture"
        process_frames(args, recipe, report, records)
        if report["validation"]["status"] == "failed":
            report["stage"] = validation_stage(mode)
            raise ValueError(report["validation"]["error"])
        report["status"] = "passed"
        del report["stage"]
    except (OSError, ValueError, KeyError, TypeError, SyntaxError, subprocess.TimeoutExpired) as error:
        report["error"] = str(error)
    # Publish the final status only after closing and checking both files.
    with tempfile.NamedTemporaryFile(mode="w", dir=args.output, delete=False, encoding="utf-8") as stream:
        json.dump(report, stream, indent=2, ensure_ascii=False)
        stream.write("\n")
    os.replace(stream.name, manifest)
    if report["status"] != "passed":
        raise ValueError(f"{report['stage']}: {report['error']}")
    return report


def verify(args):
    recipe, digest = read_recipe(args.recipe)
    report = json.loads((args.verify / "manifest.json").read_text(encoding="utf-8"))
    execution = report.get("executionPath", "manual")
    requested = getattr(args, "execution", None)
    if (execution not in ("manual", "graph") or (requested and requested != execution)
            or report.get("device", {}).get("executionPath", "manual") != execution):
        raise ValueError("Run has an unexpected execution path")
    if (report["schemaVersion"] not in VERIFIABLE_SCHEMA_VERSIONS or report["status"] != "passed"
            or report["recipe"]["sha256"] != digest
            or report["setup"] != recipe["setup"] or len(report["frames"]) != len(recipe["steps"])):
        raise ValueError("Expected a completed run of this recipe")
    validation = report.get("validation", {})
    mode = validation_mode(report.get("device", {}).get("backendKind", "vulkan"))
    if args.strict_validation or validation.get("mode") in (VULKAN_VALIDATION, D3D12_VALIDATION):
        if validation.get("mode") != mode or validation.get("status") != "passed":
            raise ValueError(f"Expected a capture with passing {validation_stage(mode)}")
        observed = validation_evidence(args.verify, mode)
        if observed != validation:
            raise ValueError(observed.get("error", "Recorded validation differs from the native log"))
    width, height = recipe["setup"]["resolution"]
    previous = 0
    for frame, step in zip(report["frames"], recipe["steps"]):
        if execution == "graph" and not frame.get("graphDump"):
            raise ValueError("Graph capture omitted its execution plan")
        name = step["id"]
        completion = frame["completion"]
        if (frame["id"] != name or frame["artifact"] != name + ".npy" or frame["clear"] != step["clear"]
                or completion["queue"] != "graphics" or type(completion["value"]) is not int
                or completion["value"] <= previous):
            raise ValueError(f"Invalid artifact identity or completion point for {name}")
        previous = completion["value"]
        comparison = compare_artifact(args.verify / frame["artifact"], width, height, step["expectRGBA8"],
                                      step.get("toleranceRGBA8"))
        require_match(name, comparison)
        if frame["comparison"] != comparison:
            raise ValueError(f"{name}: recorded comparison differs from the artifact")
    return report


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--output", type=Path, help="capture into a new run")
    mode.add_argument("--verify", type=Path, help="recheck the published arrays without a GPU")
    parser.add_argument("--sandbox", type=Path, help="sandbox executable for capture")
    parser.add_argument("--recipe", type=Path, default=DEFAULT_RECIPE)
    parser.add_argument("--adapter", type=read_adapter, help="adapter UUID or luid:<16 hex digits>")
    parser.add_argument("--backend", choices=("vulkan", "d3d12"), help="capture backend (default: Vulkan)")
    parser.add_argument("--execution", choices=("manual", "graph"),
                        help="select or verify the DrawTriangle execution path")
    parser.add_argument("--row-alignment", type=int, help="require this readback row alignment in bytes")
    parser.add_argument("--strict-validation", action="store_true",
                        help="require Vulkan synchronization validation or the D3D12 Debug Layer")
    args = parser.parse_args()
    if args.verify and (args.adapter or args.backend or args.sandbox or args.row_alignment is not None):
        parser.error("--adapter, --backend, --sandbox and --row-alignment apply to capture only")
    if args.row_alignment is not None:
        alignment = args.row_alignment
        if alignment <= 0 or alignment > 0xFFFFFFFF or alignment & (alignment - 1):
            parser.error("--row-alignment must be a nonzero power of two in the uint32 range")
    if args.sandbox is None:
        args.sandbox = DEFAULT_SANDBOX
    if args.backend is None:
        args.backend = "vulkan"
    try:
        report = verify(args) if args.verify else capture(args)
        for frame in report["frames"]:
            comparison = frame["comparison"]
            print(f"{frame['id']}: {comparison['matched']}/{comparison['total']} pixels, "
                  f"graphics timeline {frame['completion']['value']}")
        print((args.verify or args.output) / "manifest.json")
        return 0
    except (OSError, ValueError, KeyError, TypeError, SyntaxError) as error:
        print(f"Clear recipe failed: {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
