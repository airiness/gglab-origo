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


def artifact_hashes(viewer, overlay):
    artifacts = [Path(viewer.name)]
    artifacts.extend(Path("shaders/SceneShaders") / f"{name}.orsc" for name in
                     ("ClearSceneTable", "ScatterSceneTable", "ProbeScene", "Geometry", "Composite", "ClearGeometry"))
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
