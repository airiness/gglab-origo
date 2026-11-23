"""Run or independently verify the two-frame offscreen clear recipe."""

import argparse
import ast
import hashlib
import io
import json
import os
from pathlib import Path
import re
import struct
import subprocess
import sys
import tempfile
import uuid

ROOT = Path(__file__).resolve().parents[3]
if not __package__:  # Allow direct execution as well as python -m.
    sys.path.insert(0, str(ROOT))

from tools.vulkan_layers import check_layers, layer_environment, layer_settings


DEFAULT_RECIPE = ROOT / "apps/sandbox/recipes/red-cyan.json"
DEFAULT_SANDBOX = ROOT / "build/windows-vs2026-x64/Develop/origo-sandbox.exe"
FRAME_IDS = ("red", "cyan")
NPY_MAGIC = b"\x93NUMPY\x01\x00"
# Version 3 identifies the backend and separates its instance and adapter details.
SCHEMA_VERSION = 3
VERIFIABLE_SCHEMA_VERSIONS = (1, 2, 3)
VULKAN_VALIDATION = "sync"
D3D12_VALIDATION = "debug-layer"
D3D12_DEBUG_ENV = "ORIGO_D3D12_DEBUG_LAYER"
D3D12_DIAGNOSTIC_PREFIX = "ORIGO_D3D12_VALIDATION "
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
    if (recipe["recipeVersion"] != 1 or recipe["fixture"] != "offscreen-clear/v1"
            or recipe["setup"] != setup):
        raise ValueError("Expected offscreen-clear/v1 with a 7x5 offscreen RGBA8_UNORM target")
    steps = recipe["steps"]
    if [step["id"] for step in steps] != list(FRAME_IDS):
        raise ValueError("Expected the red and cyan steps in that order")
    for step in steps:
        clear, expected = step["clear"], step["expectRGBA8"]
        if (step["capture"] != "color" or len(clear) != 4 or len(expected) != 4
                or not all(type(c) in (int, float) and 0 <= c <= 1 for c in clear)
                or not all(type(c) is int and 0 <= c <= 255 for c in expected)):
            raise ValueError(f"Invalid color step: {step['id']}")
    return recipe, hashlib.sha256(source).hexdigest()


def write_rgba8_npy(stream, data, width, height, offset, row_pitch):
    row_bytes = width * 4
    if (width <= 0 or height <= 0 or offset < 0 or row_pitch < row_bytes
            or offset + (height - 1) * row_pitch + row_bytes > len(data)):
        raise ValueError("RGBA8 rows exceed the readback range or overlap")
    header = repr({"descr": "|u1", "fortran_order": False, "shape": (height, width, 4)}).encode("ascii")
    # NPY 1.0 has a ten-byte preamble and a newline-terminated, aligned header.
    header += b" " * (-(10 + len(header) + 1) % 64) + b"\n"
    stream.write(NPY_MAGIC + struct.pack("<H", len(header)) + header)
    for y in range(height):
        start = offset + y * row_pitch
        stream.write(data[start:start + row_bytes])


def read_rgba8_npy(stream, width, height):
    if stream.read(8) != NPY_MAGIC:
        raise ValueError("Expected an NPY 1.0 array")
    size = stream.read(2)
    if len(size) != 2:
        raise ValueError("Truncated NPY header length")
    header = ast.literal_eval(stream.read(int.from_bytes(size, "little")).decode("ascii").strip())
    if header != {"descr": "|u1", "fortran_order": False, "shape": (height, width, 4)}:
        raise ValueError(f"Unexpected NPY type, shape or order: {header!r}")
    size = width * height * 4
    data = stream.read(size + 1)
    if len(data) != size:
        raise ValueError(f"Expected {size} bytes of RGBA8 pixels")
    return data


def check_row_export():
    source = bytes.fromhex("eeeeeeee 01020304 05060708 eeeeeeee 11121314 15161718 eeeeeeee")
    encoded = io.BytesIO()
    write_rgba8_npy(encoded, source, 2, 2, 4, 12)
    encoded.seek(0)
    if read_rgba8_npy(encoded, 2, 2) != bytes.fromhex("0102030405060708 1112131415161718"):
        raise ValueError("2x2 RGBA8 offset, pitch or channel order mismatch")


def compare_artifact(path, width, height, expected):
    with path.open("rb") as stream:
        pixels = read_rgba8_npy(stream, width, height)
    comparison = {"expectedRGBA8": expected, "total": width * height, "matched": 0}
    color = bytes(expected)
    for i in range(width * height):
        actual = pixels[i * 4:i * 4 + 4]
        if actual == color:
            comparison["matched"] += 1
        elif "firstMismatch" not in comparison:
            comparison["firstMismatch"] = {"x": i % width, "y": i // width, "actualRGBA8": list(actual)}
    return comparison


def require_match(frame_id, comparison):
    if "firstMismatch" in comparison:
        pixel = comparison["firstMismatch"]
        raise ValueError(f"{frame_id} mismatch at ({pixel['x']}, {pixel['y']}): "
                         f"expected {comparison['expectedRGBA8']}, got {pixel['actualRGBA8']}")


def capture_records(args, recipe, report):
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
    command = [str(args.sandbox.resolve()), "--capture-clears"]
    for step in recipe["steps"]:
        command.extend(str(c) for c in step["clear"])
    if args.row_alignment is not None:
        command.extend(["--readback-row-alignment", str(args.row_alignment)])
    if args.adapter:
        command.extend(["--adapter", str(args.adapter)])
    if args.backend == "d3d12":
        command.extend(["--backend", args.backend])
    log_path = args.output / loader["log"]
    with log_path.open("xb") as log:
        result = subprocess.run(command, env=env, stdout=log, stderr=subprocess.STDOUT, timeout=60)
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
    previous = 0
    for record in records:
        kind = record["type"]
        if kind == "error":
            report["backendError"] = record
            index = record["frameIndex"]
            report["stage"] = f"{FRAME_IDS[index]}: GPU" if index in (0, 1) else "device initialization"
            raise ValueError(f"{record['operation']}: {record['message']}")
        if kind == "device" and "device" not in report:
            if record["backendKind"] != args.backend:
                raise ValueError("Selected backend differs from the requested backend")
            report["device"] = {k: v for k, v in record.items() if k not in ("build", "type")}
            report["build"]["configuration"] = record["build"]
            if args.adapter:
                requested = str(args.adapter)
                field = "luid" if requested.startswith("luid:") else "uuid"
                if record[field] != requested.split(":")[-1]:
                    raise ValueError(f"Selected GPU differs from the requested {field.upper()}")
            continue
        index = len(report["frames"])
        if (kind != "frame" or "device" not in report or index >= len(FRAME_IDS)
                or record["index"] != index):
            raise ValueError("Unexpected sandbox capture record or frame order")
        step = recipe["steps"][index]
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
        report["frames"].append(frame)
        report["stage"] = f"{name}: export"
        with path.open("xb") as output:
            write_rgba8_npy(output, bytes.fromhex(record["bytes"]), width, height,
                            frame["offsetBytes"], frame["rowPitchBytes"])
        report["stage"] = f"{name}: compare"
        frame["comparison"] = compare_artifact(path, width, height, step["expectRGBA8"])
        require_match(name, frame["comparison"])
    report["stage"] = "sandbox completion"
    if report["sandboxExitCode"] or len(report["frames"]) != len(FRAME_IDS):
        raise ValueError(f"Incomplete capture (sandbox exit {report['sandboxExitCode']}); "
                         f"see {report['loader']['log']}")


def sync_evidence(directory):
    text = (directory / "loader.log").read_text(encoding="utf-8", errors="replace")
    try:
        layers = check_layers(text, "sync")
    except ValueError as error:
        return {"mode": VULKAN_VALIDATION, "status": "failed", "error": str(error)}
    return {"mode": VULKAN_VALIDATION, "status": "passed", "observedDeviceLayers": layers}


def d3d12_evidence(directory):
    counts = {"probe": [], "device": [], "dxgi": []}
    allowed_warnings = []
    errors = []
    with (directory / "d3d12.log").open(encoding="utf-8", errors="replace") as log:
        for line in log:
            if not line.startswith(D3D12_DIAGNOSTIC_PREFIX):
                continue
            diagnostic = line[len(D3D12_DIAGNOSTIC_PREFIX):].rstrip()
            checked = re.fullmatch(r"(probe|device|dxgi) checked ([0-9]+)", diagnostic)
            if checked:
                counts[checked[1]].append(int(checked[2]))
            elif re.match(r"device allowed warning 820 ", diagnostic):
                allowed_warnings.append(820)
            else:
                errors.append(diagnostic)
    if not counts["probe"] or len(counts["device"]) != 1 or len(counts["dxgi"]) != 1:
        errors.append("Expected Debug Layer evidence from probe, device and DXGI InfoQueues")
    if errors:
        return {"mode": D3D12_VALIDATION, "status": "failed", "error": "; ".join(errors)}
    return {"mode": D3D12_VALIDATION, "status": "passed", "observedMessageCounts": counts,
            "allowedWarnings": allowed_warnings}


def validation_mode(backend):
    return D3D12_VALIDATION if backend == "d3d12" else VULKAN_VALIDATION


def validation_evidence(directory, mode):
    return d3d12_evidence(directory) if mode == D3D12_VALIDATION else sync_evidence(directory)


def validation_stage(mode):
    return "D3D12 Debug Layer validation" if mode == D3D12_VALIDATION else "synchronization validation"


def capture(args):
    args.output.mkdir(parents=True, exist_ok=True)
    manifest = args.output / "manifest.json"
    # Claim a run before writing its artifacts, including when two runners start together.
    with manifest.open("x", encoding="utf-8") as stream:
        json.dump({"schemaVersion": SCHEMA_VERSION, "status": "running"}, stream)
    mode = validation_mode(args.backend) if args.strict_validation else "not-required"
    report = {"schemaVersion": SCHEMA_VERSION, "status": "failed", "stage": "recipe",
              "requestedAdapter": str(args.adapter) if args.adapter else "auto", "frames": [],
              "validation": {"mode": mode, "status": "not-checked"}}
    try:
        recipe, digest = read_recipe(args.recipe)
        report["recipe"] = {"version": recipe["recipeVersion"], "fixture": recipe["fixture"], "sha256": digest}
        report["setup"] = recipe["setup"]
        report["stage"] = "CPU row export"
        check_row_export()
        report["rowExportCheck"] = {"shape": [2, 2, 4], "offsetBytes": 4, "rowPitchBytes": 12, "passed": True}
        report["stage"] = "sandbox launch"
        report["build"] = {"executable": args.sandbox.name,
                           "sha256": hashlib.sha256(args.sandbox.read_bytes()).hexdigest()}
        records = capture_records(args, recipe, report)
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
    if (report["schemaVersion"] not in VERIFIABLE_SCHEMA_VERSIONS or report["status"] != "passed"
            or report["recipe"]["sha256"] != digest
            or report["setup"] != recipe["setup"] or len(report["frames"]) != len(FRAME_IDS)):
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
        name = step["id"]
        completion = frame["completion"]
        if (frame["id"] != name or frame["artifact"] != name + ".npy" or frame["clear"] != step["clear"]
                or completion["queue"] != "graphics" or type(completion["value"]) is not int
                or completion["value"] <= previous):
            raise ValueError(f"Invalid artifact identity or completion point for {name}")
        previous = completion["value"]
        comparison = compare_artifact(args.verify / frame["artifact"], width, height, step["expectRGBA8"])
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
