"""Verify a standalone Viewer from a different working directory and save native evidence."""

import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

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
                     ("ClearSceneTable", "ScatterSceneTable", "ProbeScene", "Geometry", "Composite"))
    if overlay:
        artifacts.append(Path("shaders/DevtoolsOverlay/ImGui.orsc"))
    return {path.as_posix(): hashlib.sha256((viewer.parent / path).read_bytes()).hexdigest()
            for path in artifacts}


def verify(records, backend):
    require(records and records[-1] == {"event": "complete", "status": "passed"},
            "missing successful shutdown")

    def events(kind):
        return [record for record in records if record["event"] == kind]

    device, = events("device")
    require(device["backend"] == backend, "Viewer ran the wrong backend")
    expected_profile = "spirv_1_6" if backend == "vulkan" else "sm_6_6"
    require(device["profile"] == expected_profile, "Viewer used the wrong profile")
    initial, moved, repeat = events("publication")
    require([entry["sequence"] for entry in (initial, moved, repeat)] == [1, 2, 3]
            and [entry["step"] for entry in (initial, moved, repeat)] ==
            ["initial", "move-right", "read-again"]
            and initial["revision"] + 1 == moved["revision"] == repeat["revision"]
            and initial["scene"] == moved["scene"] == repeat["scene"] != 0
            and initial["point"] < moved["point"] < repeat["point"]
            and initial["uploads"] == [2, 1, 2, 4] and initial["bytes"] > 0
            and moved["uploads"] == [1, 0, 0, 0] and moved["bytes"] == 112
            and repeat["uploads"] == [0, 0, 0, 0] and repeat["bytes"] == 0,
            "unexpected scene submission revisions, upload sizes or sequence")
    edit, = events("edit")
    require(edit["key"] == "right" and edit["translation"] == [5, 0, 0], "unexpected edit")
    probes = events("probe")
    require(len(probes) == 12 and records.index(probes[0]) > records.index(moved),
            "missing probes or original probe collected before the edited publication")
    identities = {}
    geometry = probes[0]["geometry"]
    materials = [probes[0]["material"], probes[1]["material"]]
    for scene_submission, right_x in ((initial, 3), (moved, 6), (repeat, 6)):
        group = [probe for probe in probes if probe["sequence"] == scene_submission["sequence"]]
        require([(probe["key"], probe["section"]) for probe in group] ==
                [("left", 0), ("left", 1), ("right", 0), ("right", 1)],
                "probe queries do not match the fixed instance and section order")
        for probe in group:
            key, section = probe["key"], probe["section"]
            identity = identities.setdefault(key, probe["instance"])
            require(probe["point"] == scene_submission["point"]
                    and probe["revision"] == scene_submission["revision"]
                    and identity["scene"] == scene_submission["scene"] and probe["instance"] == identity
                    and probe["geometry"] == geometry and probe["material"] == materials[section]
                    and probe["rasterEnabled"] is True
                    and probe["rgba"] == ([1, 0, 0, 1] if section == 0 else [0, 1, 0, 1])
                    and probe["transformedPoint"] == [-1 if key == "left" else right_x, 2, 3, 1],
                    "wrong GPU identity, color or transformed point for this scene submission")
    require(identities["left"] != identities["right"] == edit["instance"]
            and materials[0] != materials[1], "probe identities did not match the scene edit")
    outputs = events("output")
    require(len(outputs) == 2, "expected two output submission captures")
    for output, scene_submission in zip(outputs, (initial, repeat)):
        require(output["scene"] == scene_submission["scene"]
                and output["sceneSubmissionSequence"] == scene_submission["sequence"]
                and output["sceneSubmissionPoint"] == scene_submission["point"]
                and output["outputSubmissionPoint"] == scene_submission["point"] + 1
                and output["extent"] == [7, 5] and output["pixelsMatched"] == 35
                and output["rgba"] == [16, 24, 32, 255] and output["capture"] == "HostRead",
                "unexpected output submission association or capture")


def verify_world(records, backend):
    require(records and records[-1] == {"event": "complete", "status": "passed"},
            "missing successful shutdown")
    device, = [record for record in records if record["event"] == "device"]
    require(device["backend"] == backend, "Viewer ran the wrong backend")
    frames = [record for record in records if record["event"] == "world-frame"]
    basic, lighting = frames[:9], frames[9:]
    require([frame["step"] for frame in basic] ==
            ["shared", "moved", "default-material", "hidden", "camera",
             "rebind", "near-first", "far-first", "background"]
            and not any(frame["directionalLight"] for frame in basic),
            "unexpected unlit world frame sequence")
    require([frame["geometryUploads"] for frame in basic] == [1, 0, 0, 0, 0, 1, 0, 0, 0]
            and [frame["geometryBytes"] for frame in basic] == [72, 0, 0, 0, 0, 72, 0, 0, 0]
            and [frame["draws"] for frame in basic] == [4, 4, 4, 2, 2, 2, 4, 4, 0],
            "unexpected geometry uploads or draws")
    require([frame["step"] for frame in lighting] == ["lit-mirrored", "relight-mirrored", "lit-smooth"]
            and all(frame["directionalLight"] for frame in lighting)
            and [frame["geometryBytes"] for frame in lighting] == [120, 0, 120]
            and [frame["draws"] for frame in lighting] == [2, 2, 1],
            "unexpected lit frames, geometry uploads, or draws")
    lit, relit, _ = lighting
    require(lit["sceneRevision"] == relit["sceneRevision"] and relit["tableBytes"] == 0
            and [sample["rgba"] for sample in lit["samples"][:2]] ==
                [sample["rgba"] for sample in reversed(relit["samples"][:2])],
            "reversing the light did not exchange the mirror pair's colors without a scene edit")
    require(frames[0]["tableBytes"] == frames[4]["tableBytes"] == 0
            and frames[1]["tableBytes"] == 112
            and frames[3]["sceneRevision"] == frames[4]["sceneRevision"]
            and frames[6]["samples"] == frames[7]["samples"],
            "unexpected table updates or reverse-Z samples")
    previous = 0
    for frame in frames:
        require(previous < frame["sceneSubmissionPoint"] < frame["outputSubmissionPoint"]
                and frame["colorRevision"] > 0 and frame["samples"],
                "missing scene-to-output association or samples")
        previous = frame["outputSubmissionPoint"]


def run(args):
    action = "--world-check" if args.world else "--offscreen-check"
    argv = [str(args.viewer.resolve()), "--backend", args.backend, action]
    if args.adapter:
        argv.extend(["--adapter", args.adapter])
    env = os.environ.copy()
    if args.strict_validation:
        if args.backend == "vulkan":
            env = layer_environment(layer_settings("sync"))
        else:
            env[D3D12_DEBUG_ENV] = "1"
    if args.output:
        args.output.mkdir(parents=True, exist_ok=False)
    with tempfile.TemporaryDirectory(prefix="origo-viewer-") as cwd:
        with tempfile.TemporaryFile() as log:
            try:
                result = subprocess.run(argv, cwd=cwd, env=env, stdout=log,
                                        stderr=subprocess.STDOUT, timeout=40)
            finally:
                log.seek(0)
                raw = log.read()
                if args.output:
                    (args.output / "native.log").write_bytes(raw)
                # Windows native diagnostics can contain CRLF from the C runtime.
                text = "\n".join(raw.decode("utf-8", errors="replace").splitlines()) + "\n"
                print(text, end="")
    if result.returncode == 77 and not args.strict_validation:
        return 77
    require(result.returncode == 0, f"Viewer exited with {result.returncode}")
    records = [json.loads(line[len(PREFIX):]) for line in text.splitlines() if line.startswith(PREFIX)]
    if args.world:
        verify_world(records, args.backend)
    else:
        verify(records, args.backend)
    validation = {"status": "not-requested"}
    if args.strict_validation:
        if args.backend == "vulkan":
            validation = {"status": "passed", "mode": "sync", "layers": check_layers(text, "sync")}
        else:
            validation = d3d12_evidence(text, allowed_warnings=())
            require(validation["status"] == "passed", validation.get("error", "D3D12 validation failed"))
    if args.output:
        (args.output / "manifest.json").write_text(json.dumps(
            {"backend": args.backend, "validation": validation, "records": records}, indent=2) + "\n",
            encoding="utf-8")
    if args.world:
        print(f"{args.backend}: scene color, edits, reverse-Z and directional light pixels passed")
    else:
        print(f"{args.backend}: 3 publications, 12 probes and 2 x 35 background pixels passed")
    return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--viewer", required=True, type=Path)
    parser.add_argument("--backend", required=True, choices=("vulkan", "d3d12"))
    parser.add_argument("--adapter", help="Vulkan UUID or D3D12 LUID")
    parser.add_argument("--strict-validation", action="store_true")
    parser.add_argument("--world", action="store_true", help="run the First World pixel fixture")
    parser.add_argument("--output", type=Path, help="new evidence directory")
    try:
        return run(parser.parse_args())
    except (OSError, ValueError, KeyError, subprocess.TimeoutExpired) as error:
        print(f"Viewer offscreen check failed: {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
