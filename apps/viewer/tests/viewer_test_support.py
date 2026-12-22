"""Shared diagnostics and evidence helpers for Viewer acceptance scripts."""

import hashlib
import math
import os
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[3]))
from tools.d3d12_diagnostics import D3D12_DEBUG_ENV, d3d12_evidence
from tools.vulkan_layers import check_layers, layer_environment, layer_settings

PREFIX = "ORIGO_VIEWER "


def require(condition, message):
    if not condition:
        raise ValueError(message)


def verify_device(device, backend, adapter):
    ids = device["adapter"]
    require(device["backend"] == backend and any(
        adapter.lower() == ids.get(key, "").lower() for key in ("uuid", "luid")),
        "window ran on a different backend or adapter")


def expected_conditions(window_fps, vsync=None):
    hz = None if window_fps == "uncapped" else int(window_fps or 60)
    request = "on" if vsync is None else vsync
    require(request in ("on", "off"), "invalid VSync request")
    return {"framePacing": "uncapped" if hz is None else "fixed-rate", "targetHz": hz,
            "vsyncRequested": request, "presentMode": "fifo" if request == "on" else "immediate"}


def verify_conditions(records, window_fps, workload=None, *, vsync=None):
    # Fresh diagnostics and exports cannot use the offline reader's legacy exceptions.
    expected = expected_conditions(window_fps, vsync)
    device, = [row for row in records if row["event"] == "device"]
    active = None
    at_start = None
    for row in records:
        if row["event"] == "window-presentation-error":
            raise ValueError(f"failed window presentation: {row}")
        if row["event"] == "window-conditions":
            generation = active[0] + 1 if active else 1
            require(type(row["generation"]) is int and row["generation"] == generation
                    and expected.items() <= row.items()
                    and row.get("adapter") == device["adapter"] and row.get("backend") == device["backend"],
                    f"incorrect window conditions: {row}")
            active = generation, row["extent"]
        elif row["event"] == "window-output":
            require(active == (row["generation"], row["extent"]), "output does not match the active surface")
        elif row["event"] == "measurement-start":
            # A resize may already have published a new surface by the time the report is exported.
            at_start = active
    require(active, "missing window conditions")
    if workload is not None:
        require(expected.items() <= workload.items() and at_start == (workload["generation"], workload["extent"]),
                "window report differs from launch or the surface at measurement start")


def add_work_options(parser, fixed_shots=False):
    parser.add_argument("--geometry-work", help="auto or a capacity; prefix with detailed: for checks")
    parser.add_argument("--work-budget", type=int, help="outstanding geometry work readback bytes")
    if fixed_shots:
        parser.add_argument("--work-poll-interval", type=int, help="fixed shot submissions per Poll")


def work_options(args):
    options = []
    if args.geometry_work is not None:
        options.extend(("--geometry-work", args.geometry_work))
    if args.work_budget is not None:
        options.extend(("--work-budget", str(args.work_budget)))
    interval = getattr(args, "work_poll_interval", None)
    if interval is not None:
        require(interval > 0, "work poll interval must be positive")
        options.extend(("--work-poll-interval", str(interval)))
    return options


def work_request(option, maps):
    detailed = option.startswith("detailed:")
    limit = option.split(":", 1)[-1] if detailed else option
    return ("Detailed" if detailed else "Statistics", maps if limit == "auto" else int(limit))


ITEM_FIELDS = ("instanceSlot", "instanceGeneration", "geometryGeneration", "sectionIndex")
CHECK_FIELDS = ITEM_FIELDS + ("mapSlot", "geometrySlot", "materialSlot", "materialGeneration",
                              "firstTriangle", "triangleCount", "index0", "index1", "index2", "status")
POSITIONS = ("localPosition", "worldPosition")
ARRAYS = ("fixed", "list", "checks")
UNKNOWN_STATUS = 0xffffffff


def verify_projection(entry):
    width, height = entry["extent"]
    scale = 1 / math.tan(entry["verticalFovRadians"] / 2)
    view = entry["worldToView"]
    clip = entry["worldToClip"]
    require(len(view) == len(clip) == 16, "expected two 4x4 camera matrices")
    for i in range(0, 16, 4):
        x, y, z, w = view[i:i + 4]
        expected = (x * scale * height / width, y * scale, w * entry["nearPlaneMeters"], -z)
        require(all(math.isclose(a, b, rel_tol=2e-6, abs_tol=2e-6)
                    for a, b in zip(clip[i:i + 4], expected)), "work projection differs from the view")


def verify_details(data, maps, capacity, failures):
    fixed, items, checks = (data[name] for name in ARRAYS)
    require(len(fixed) == maps and len(items) == len(checks) == capacity,
            "incorrect Detailed array lengths")
    blocks = {}
    empty = dict.fromkeys(ITEM_FIELDS, 0)
    for index, item in enumerate(fixed):
        if item == empty:
            continue
        slot = item["instanceSlot"]
        block = blocks.setdefault(slot, [])
        require(item["instanceGeneration"] > 0 and item["geometryGeneration"] > 0
                and item["sectionIndex"] == len(block) and (not block or block[-1] == index - 1),
                f"invalid fixed section at map {index}")
        block.append(index)
    require(len(blocks) == data["passedInstances"]
            and sum(map(len, blocks.values())) == data["requestedCount"],
            "fixed work and append counts disagree")

    # Reservations can occur in any order. Only the final block may be partial.
    effective = data["effectiveCount"]
    remaining = set(blocks)
    previous_end = 0
    for index, (item, check) in enumerate(zip(items, checks)):
        require(all(type(check[field]) is int and 0 <= check[field] <= UNKNOWN_STATUS
                    for field in CHECK_FIELDS)
                and all(len(check[key]) == 4 and all(math.isfinite(v) for v in check[key])
                        for key in POSITIONS), f"invalid check[{index}] fields")
        if index >= effective:
            require(item == empty and not any(check[k] for k in CHECK_FIELDS)
                    and all(check[k] == [0] * 4 for k in POSITIONS), f"dirty work tail at {index}")
            continue
        slot, section = item["instanceSlot"], item["sectionIndex"]
        if section == 0:
            require(slot in remaining and previous_end == index,
                    f"repeated or interleaved block at list[{index}]")
            remaining.remove(slot)
            previous_end = index + len(blocks[slot])
        else:
            require(index and items[index - 1]["instanceSlot"] == slot
                    and items[index - 1]["sectionIndex"] + 1 == section,
                    f"missing or out-of-order section at list[{index}]")
        require(0 <= section < len(blocks[slot]), f"invalid section at list[{index}]")
        map_slot = blocks[slot][section]
        status = failures.get((slot, section), 1)
        require(item == fixed[map_slot] and all(check[k] == item[k] for k in ITEM_FIELDS)
                and check["status"] == status, f"unexpected item or status at check[{index}]: {check}")
        if status in (1, UNKNOWN_STATUS):
            require(check["mapSlot"] == map_slot and check["materialGeneration"] > 0
                    and check["triangleCount"] > 0 and all(check[k][3] == 1 for k in POSITIONS),
                    f"incomplete consumption at check[{index}]")
    require(not remaining or data["overflow"], "untruncated work omitted a passed instance")


def verify_observation(entry, option, failures=None):
    maps = entry["materialMapCapacity"]
    inspection, capacity = work_request(option, maps)
    require(entry["inspection"] == inspection and entry["frustumCulling"]
            and 0 <= capacity == entry["capacity"] <= maps, "wrong work request")
    verify_projection(entry)
    if failures is None:
        require("error" not in entry and "evidence" not in entry, f"work failure: {entry.get('error')}")
        data, failures = entry, {}
    else:
        require(entry["error"] and inspection == "Detailed", "expected a rejected Detailed observation")
        data = entry["evidence"]
    requested = data["requestedCount"]
    effective = min(capacity, requested)
    require(data["observedSequence"] == entry["sequence"]
            and 0 <= data["passedInstances"] <= data["testedInstances"]
            and data["passedInstances"] <= requested <= maps
            and data["effectiveCount"] == effective and data["droppedCount"] == requested - effective
            and data["overflow"] == int(requested > capacity) and not data["numericFallbacks"]
            and not data["invalidInputs"] and data["invalidWorkItems"] == len(failures),
            f"bad work counts for sequence {entry['sequence']}")
    if inspection == "Detailed":
        verify_details(data, maps, capacity, failures)
    else:
        require(not any(key in data for key in ARRAYS), "unexpected Detailed data in Statistics")
    return data


def outputs_by_scene(records):
    outputs = {}
    for entry in records:
        if entry["event"] in ("window-output", "window-no-output", "courtyard-capture"):
            key = (entry["scene"], entry["sceneSubmissionSequence"])
            require(key not in outputs, f"duplicate output association: {key}")
            outputs[key] = entry
    return outputs


def verify_work(records, capacity):
    pending = {}
    delivered = []
    outputs = outputs_by_scene(records)
    for entry in records:
        if entry["event"] not in ("window-publication", "courtyard-capture"):
            continue
        status = entry["geometryWorkStatus"]
        require(status in ("None", "Submitted", "BudgetFull"), "unknown work status")
        if capacity is None:
            require(status == "None", "unsolicited geometry work")
        if status == "Submitted":
            key = (entry["scene"], entry.get("revision", entry.get("sceneRevision")),
                   entry.get("sequence", entry.get("sceneSubmissionSequence")),
                   entry.get("point", entry.get("sceneSubmissionPoint")))
            require(key not in pending, "duplicate scene identity")
            pending[key] = entry
    for entry in records:
        if entry["event"] != "geometry-work":
            continue
        key = tuple(entry[k] for k in ("scene", "revision", "sequence", "point"))
        frame = pending.pop(key, None)
        require(frame and entry["queue"] == "graphics"
                and all(entry[k] == frame[k] for k in ("worldToView", "extent", "nearPlaneMeters",
                                                        "verticalFovRadians", "directionalLight", "clearColor"))
                and entry.get("light") == frame.get("light"), f"unmatched work result: {key}")
        output = outputs.get((entry["scene"], entry["sequence"]))
        require(output is not None, f"missing output association for work: {key}")
        skipped = output["event"] == "window-no-output"
        require(entry["colorRevision"] == frame["colorRevision"] == output["colorRevision"]
                and entry["outputSubmissionPoint"] == (None if skipped else output["outputSubmissionPoint"])
                and entry["point"] == output["sceneSubmissionPoint"]
                and entry["revision"] == output["revision" if skipped else "sceneRevision"],
                f"work associated with the wrong output: {key}")
        verify_observation(entry, capacity)
        delivered.append(entry)
    require(not pending and bool(delivered) == (capacity is not None), "missing work delivery")
    return delivered


def artifact_hashes(viewer, overlay, detailed=False):
    artifacts = [Path(viewer.name)]
    artifacts.extend(Path("shaders/SceneShaders") / f"{name}.orsc" for name in
                     ("ClearSceneTable", "ScatterSceneTable", "ProbeScene", "Geometry", "Composite",
                      "ClearGeometry", "ClearCompactWork", "AppendWork", "FinalizeWork"))
    # Older statistics-only deployments have none of the four Detailed programs.
    extra = [Path("shaders/SceneShaders") / f"{name}.orsc" for name in
             ("ClearFixedWork", "BuildFixedWork", "ClearWorkChecks", "ConsumeWork")]
    if detailed or any((viewer.parent / path).is_file() for path in extra):
        artifacts.extend(extra)
    if overlay:
        artifacts.append(Path("shaders/DevtoolsOverlay/ImGui.orsc"))
    return {path.as_posix(): hashlib.sha256((viewer.parent / path).read_bytes()).hexdigest()
            for path in artifacts}


def measurement_environment():
    """Disable implicit layers for runs used as timing evidence."""
    env = os.environ.copy()
    for key in ("VK_INSTANCE_LAYERS", "VK_LOADER_LAYERS_ENABLE", "VK_LOADER_LAYERS_ALLOW",
                "VK_LOADER_DEBUG"):
        env.pop(key, None)
    env.update(VK_LOADER_LAYERS_DISABLE="~all~", ORIGO_D3D12_DEBUG_LAYER="0")
    return env



def validation_environment(backend, strict):
    if strict and backend == "vulkan":
        return layer_environment(layer_settings("sync"))
    env = os.environ.copy()
    if strict:
        env[D3D12_DEBUG_ENV] = "1"
    return env


def validation_evidence(text, backend, strict):
    if not strict:
        return {"status": "not-requested"}
    if backend == "vulkan":
        return {"status": "passed", "mode": "sync", "layers": check_layers(text, "sync")}
    evidence = d3d12_evidence(text, allowed_warnings=())
    require(evidence["status"] == "passed", evidence.get("error", "D3D12 validation failed"))
    return evidence
