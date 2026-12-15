"""Shared diagnostics and evidence helpers for Viewer acceptance scripts."""

import hashlib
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


def verify_work(records, capacity):
    pending = {}
    delivered = []
    for entry in records:
        if entry["event"] not in ("window-publication", "courtyard-capture"):
            continue
        status = entry["geometryWorkStatus"]
        require(status in ("None", "Submitted", "BudgetFull"), "unknown work status")
        if capacity is None:
            require(status == "None", "unsolicited statistics")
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
        require(frame and "error" not in entry and entry["queue"] == "graphics"
                and entry["observedSequence"] == entry["sequence"]
                and all(entry[k] == frame[k] for k in ("worldToView", "extent", "nearPlaneMeters",
                                                        "verticalFovRadians", "directionalLight", "clearColor"))
                and entry.get("light") == frame.get("light"), f"unmatched work result: {entry}")
        maps = entry["materialMapCapacity"]
        c = maps if capacity == "auto" else int(capacity)
        requested = entry["requestedCount"]
        effective = min(c, requested)
        require(entry["frustumCulling"] and entry["capacity"] == c and requested <= maps
                and entry["passedInstances"] <= entry["testedInstances"]
                and entry["effectiveCount"] == effective and entry["droppedCount"] == requested - effective
                and entry["overflow"] == int(requested > c) and not entry["numericFallbacks"]
                and not entry["invalidInputs"] and not entry["invalidWorkItems"], f"bad work counts: {entry}")
        delivered.append(entry)
    require(not pending and bool(delivered) == (capacity is not None), "missing work delivery")
    return delivered


def artifact_hashes(viewer, overlay):
    artifacts = [Path(viewer.name)]
    artifacts.extend(Path("shaders/SceneShaders") / f"{name}.orsc" for name in
                     ("ClearSceneTable", "ScatterSceneTable", "ProbeScene", "Geometry", "Composite",
                      "ClearGeometry", "ClearCompactWork", "AppendWork", "FinalizeWork"))
    if overlay:
        artifacts.append(Path("shaders/DevtoolsOverlay/ImGui.orsc"))
    return {path.as_posix(): hashlib.sha256((viewer.parent / path).read_bytes()).hexdigest()
            for path in artifacts}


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
