"""File contracts shared by the offscreen clear and DrawTriangle checks."""

import ast
import hashlib
import json
from pathlib import Path
import re
import struct

from tools.d3d12_diagnostics import D3D12_VALIDATION, d3d12_evidence
from tools.rhi_diagnostics import check_teardown
from tools.vulkan_layers import check_diagnostics, check_layers


RECIPES = Path(__file__).resolve().parent / "recipes"
CLEAR = "offscreen-clear/v1"
TRIANGLE = "offscreen-draw-triangle/v1"
LEGACY_CLEAR = "step0-clear/v1"
STEPS = {CLEAR: ("red", "cyan"), LEGACY_CLEAR: ("red", "cyan"), TRIANGLE: ("triangle",)}
SETUP = {"target": "offscreen", "format": "RGBA8_UNORM", "resolution": [7, 5]}
WIDTH, HEIGHT = SETUP["resolution"]
RGBA_BYTES = 4
ROW_BYTES = WIDTH * RGBA_BYTES
NPY_MAGIC = b"\x93NUMPY\x01\x00"
NPY_LENGTH = struct.Struct("<H")
NPY_ALIGNMENT = 64
NPY_HEADER = {"descr": "|u1", "fortran_order": False, "shape": (HEIGHT, WIDTH, 4)}
D3D12_ROW_ALIGNMENT = 256
D3D12_OFFSET_ALIGNMENT = 512
LOGS = {"vulkan": "loader.log", "d3d12": "d3d12.log"}
MODES = {"vulkan": "sync", "d3d12": D3D12_VALIDATION}
NO_VALIDATION = {"mode": "not-required", "status": "not-checked"}


def read_recipe(path):
    source = path.read_bytes()
    recipe = json.loads(source)
    fixture = recipe["fixture"]
    if (type(recipe["recipeVersion"]) is not int or recipe["recipeVersion"] != 1
            or fixture not in STEPS or recipe["setup"] != SETUP):
        raise ValueError("Expected a supported 7x5 RGBA8_UNORM recipe")
    if tuple(step["id"] for step in recipe["steps"]) != STEPS[fixture]:
        raise ValueError(f"Unexpected steps for {fixture}")
    for step in recipe["steps"]:
        clear, expected = step["clear"], step["expectRGBA8"]
        if (step["capture"] != "color" or not isinstance(clear, list) or len(clear) != 4
                or not all(type(c) in (int, float) and 0 <= c <= 1 for c in clear)
                or not isinstance(expected, list) or len(expected) != 4
                or not all(type(c) is int and 0 <= c <= 255 for c in expected)):
            raise ValueError(f"Invalid color step: {step['id']}")
        if fixture == TRIANGLE:
            if clear != [0, 0, 0, 1] or step.get("toleranceRGBA8") != [0, 1, 0, 0]:
                raise ValueError("DrawTriangle requires a black clear and one level of green tolerance")
        elif "toleranceRGBA8" in step:
            raise ValueError("Clear steps require exact RGBA8")
    return recipe, {"version": 1, "fixture": fixture, "sha256": hashlib.sha256(source).hexdigest()}


def check_layout(backend, offset, pitch, alignment=1):
    if (type(alignment) is not int or not 0 < alignment <= 0xffffffff or alignment & (alignment - 1)
            or type(offset) is not int or offset < 0 or type(pitch) is not int
            or not ROW_BYTES <= pitch <= 0xffffffff or pitch % alignment):
        raise ValueError(f"Invalid readback offset {offset}, row pitch {pitch} or alignment {alignment}")
    if backend == "vulkan" and (offset % RGBA_BYTES or pitch % RGBA_BYTES):
        raise ValueError("Vulkan requires a whole-texel offset and row pitch")
    if backend == "d3d12" and (not offset or offset % D3D12_OFFSET_ALIGNMENT or pitch % D3D12_ROW_ALIGNMENT):
        raise ValueError("D3D12 requires a nonzero aligned placed footprint")


def write_pixels(path, data, offset, pitch):
    if offset < 0 or pitch < ROW_BYTES or offset + (HEIGHT - 1) * pitch + ROW_BYTES > len(data):
        raise ValueError("RGBA8 rows exceed the readback range or overlap")
    header = repr(NPY_HEADER).encode("ascii")
    padding = -(len(NPY_MAGIC) + NPY_LENGTH.size + len(header) + 1) % NPY_ALIGNMENT
    header += b" " * padding + b"\n"
    with path.open("xb") as stream:
        stream.write(NPY_MAGIC + NPY_LENGTH.pack(len(header)) + header)
        for row in range(HEIGHT):
            start = offset + row * pitch
            stream.write(data[start:start + ROW_BYTES])


def read_pixels(path):
    with path.open("rb") as stream:
        magic = stream.read(len(NPY_MAGIC))
        length = stream.read(NPY_LENGTH.size)
        if magic != NPY_MAGIC or len(length) != NPY_LENGTH.size:
            raise ValueError(f"{path.name}: expected NPY 1.0")
        size, = NPY_LENGTH.unpack(length)
        raw = stream.read(size)
        if len(raw) != size or not raw.endswith(b"\n"):
            raise ValueError(f"{path.name}: truncated NPY header")
        header = ast.literal_eval(raw.decode("ascii").strip())
        if (header != NPY_HEADER or header["fortran_order"] is not False
                or not all(type(n) is int for n in header["shape"])):
            raise ValueError(f"{path.name}: unexpected NPY type, shape or order: {header!r}")
        data = stream.read(HEIGHT * ROW_BYTES + 1)
        if len(data) != HEIGHT * ROW_BYTES:
            raise ValueError(f"{path.name}: expected {HEIGHT * ROW_BYTES} RGBA8 bytes")
        return data


def compare(path, step):
    pixels = read_pixels(path)
    expected = step["expectRGBA8"]
    tolerance = step.get("toleranceRGBA8", [0] * 4)
    comparison = {"expectedRGBA8": expected, "total": WIDTH * HEIGHT, "matched": 0}
    if "toleranceRGBA8" in step:
        comparison["toleranceRGBA8"] = tolerance
    for i in range(WIDTH * HEIGHT):
        actual = pixels[RGBA_BYTES * i:RGBA_BYTES * (i + 1)]
        if all(abs(a - b) <= limit for a, b, limit in zip(actual, expected, tolerance)):
            comparison["matched"] += 1
        elif "firstMismatch" not in comparison:
            comparison["firstMismatch"] = {"x": i % WIDTH, "y": i // WIDTH, "actualRGBA8": list(actual)}
    return comparison


def require_match(name, comparison):
    if "firstMismatch" in comparison:
        pixel = comparison["firstMismatch"]
        raise ValueError(f"{name} mismatch at ({pixel['x']}, {pixel['y']}): "
                         f"expected {comparison['expectedRGBA8']}, got {pixel['actualRGBA8']}")


def validation_evidence(backend, text):
    if backend == "d3d12":
        return d3d12_evidence(text)
    try:
        layers = check_layers(text, "sync")
    except ValueError as error:
        return {"mode": "sync", "status": "failed", "error": str(error)}
    return {"mode": "sync", "status": "passed", "observedDeviceLayers": layers}


def adapter_id(value):
    if not re.fullmatch(r"luid:[0-9a-fA-F]{16}|[0-9a-fA-F]{8}(?:-[0-9a-fA-F]{4}){3}-[0-9a-fA-F]{12}", value):
        raise ValueError("Expected an adapter UUID or luid:<16 hex digits>")
    return value.lower()


def check_adapter(device, requested):
    backend = device.get("backendKind", "vulkan")
    if backend == "vulkan" and not device.get("uuid"):
        raise ValueError("Missing Vulkan device UUID")
    if backend == "d3d12" and not device.get("luid"):
        raise ValueError("Missing D3D12 device LUID")
    if requested != "auto":
        identity = adapter_id(requested)
        field = "luid" if identity.startswith("luid:") else "uuid"
        if device.get(field) != identity.split(":")[-1]:
            raise ValueError(f"Selected GPU differs from the requested {field.upper()}")


def check_point(name, completion, previous):
    point = completion["value"]
    if completion["queue"] != "graphics" or type(point) is not int or point <= previous:
        raise ValueError(f"{name}: invalid graphics completion point {point} after {previous}")
    return point


def verify(directory, recipe_path, *, execution=None, strict=False):
    recipe, identity = read_recipe(recipe_path)
    report = json.loads((directory / "manifest.json").read_text(encoding="utf-8"))
    version = report["schemaVersion"]
    if type(version) is not int or version not in (1, 2, 3):
        raise ValueError(f"Unsupported manifest version: {version}")
    if report["status"] != "passed":
        raise ValueError("Expected a completed capture")
    if report["recipe"] != identity or report["setup"] != recipe["setup"]:
        raise ValueError("Recipe identity, SHA-256 or setup mismatch")
    if len(report["frames"]) != len(recipe["steps"]):
        raise ValueError("Unexpected frame count")

    device = report["device"]
    # The first two manifest formats were Vulkan-only and predate graph execution.
    backend = device.get("backendKind", "vulkan" if version < 3 else None)
    if backend not in LOGS:
        raise ValueError("Unknown or missing capture backend")
    check_adapter(device, report["requestedAdapter"])
    path = report.get("executionPath", "manual")
    if (path not in ("manual", "graph") or (execution and execution != path)
            or device.get("executionPath", "manual") != path
            or (path == "graph" and recipe["fixture"] != TRIANGLE)):
        raise ValueError("Unexpected execution path")
    exit_fields = [key for key in ("readbackExitCode", "sandboxExitCode") if key in report]
    if len(exit_fields) != 1:
        raise ValueError("Expected one capture process exit code")
    exit_code = report[exit_fields[0]]
    if type(exit_code) is not int or exit_code != 0:
        raise ValueError(f"Unsuccessful capture process: {exit_code}")
    if report["loader"]["log"] != LOGS[backend]:
        raise ValueError("Unexpected native log path")
    log = directory / LOGS[backend]
    validation = report["validation"]
    if strict or validation != NO_VALIDATION:
        if validation["mode"] != MODES[backend] or validation["status"] != "passed":
            raise ValueError(f"Expected passing {MODES[backend]} validation")
        strict = True
    # Ordinary historical exports can consist of just the manifest and arrays.
    if strict or "readbackExitCode" in report or log.exists():
        text = log.read_text(encoding="utf-8", errors="replace")
        check_teardown(text)
        if strict:
            observed = validation_evidence(backend, text)
            if observed != validation:
                raise ValueError(observed.get("error", "Recorded validation differs from the native log"))
        elif backend == "vulkan":
            check_diagnostics(text)

    previous = 0
    for frame, step in zip(report["frames"], recipe["steps"]):
        name = step["id"]
        if frame["id"] != name or frame["clear"] != step["clear"] or frame["artifact"] != name + ".npy":
            raise ValueError(f"{name}: invalid frame order, clear or artifact path")
        if path == "graph" and not frame.get("graphDump"):
            raise ValueError(f"{name}: missing graph execution plan")
        previous = check_point(name, frame["completion"], previous)
        check_layout(backend, frame["offsetBytes"], frame["rowPitchBytes"], report.get("rowAlignment", 1))
        comparison = compare(directory / frame["artifact"], step)
        require_match(name, comparison)
        if frame["comparison"] != comparison:
            raise ValueError(f"{name}: recorded comparison differs from the artifact")
    return report
