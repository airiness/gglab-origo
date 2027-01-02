"""Replay interactive courtyard receipts without launching the application."""

import argparse
import json
import math
from pathlib import Path

from courtyard_reference import AMBER, INSTANCES, world_position
from run_courtyard_capture import uint, verify_geometry
from scene_consumption import (
    Graph, INITIAL_BYTES, INITIAL_REVISION, INITIAL_UPLOADS, MAPS, camera, check_device, check_drawing,
    check_work_slots, close, number, records, single,
)
from tools.window_checks import read_releases
from viewer_test_support import require, validation_evidence, verify_conditions, verify_work

RING = 2
MOVED = (5, 1.51, -0.15)
HOME = INSTANCES[AMBER][2]
INSTANCE_BYTES = 112
PERIOD = 16
ORBIT = (24, 16)
PLAYING = "animationPlaying"
PHASE = "animationPhaseSeconds"
# Linear base colors of the materials used by the two selected instances.
PROBE_COLORS = {3: (0.56, 0.28, 0.09, 1), 4: (0.75, 0.48, 0.17, 1),
                5: (0.055, 0.44, 0.38, 1), 7: (0.45, 0.18, 0.13, 1)}


def object_id(frame, slot):
    return {"scene": frame["scene"], "slot": slot, "generation": 1}


def check_publication(frame, previous, changed, eye, selected):
    verify_geometry(frame, not previous)
    uploads, size = ([1, 0, 0, 0], INSTANCE_BYTES) if changed else ([0] * 4, 0)
    if not previous:
        uploads, size = INITIAL_UPLOADS, INITIAL_BYTES
    # Color revisions belong to individual textures. A different in-flight
    # slot may repeat a value. Match the full publication in check_output.
    require((previous is not None or number(frame["revision"], INITIAL_REVISION))
            and frame["preset"] == "First World courtyard" and "shot" not in frame
            and frame["selectedInstance"] == object_id(frame, selected)
            and number(frame["bytes"], size) and frame["uploads"] == uploads
            and number(frame["sequence"], previous["sequence"] + 1 if previous else 1)
            and all(uint(frame[k], 64) and frame[k] for k in ("scene", "revision", "point", "colorRevision"))
            and (not previous or (frame["scene"] == previous["scene"]
                                  and frame["revision"] == previous["revision"] + int(changed))),
            "stale courtyard publication or wrong upload")
    require(close(frame["worldToView"], eye) and close(frame["clearColor"], (16/255, 24/255, 32/255, 1))
            and close((frame["verticalFovRadians"], frame["nearPlaneMeters"]), (math.radians(55), 0.1)),
            "wrong submitted camera")


def check_output(frame, output, last, scripted):
    skip = output["event"] == "window-no-output"
    require(frame["point"] > last and number(output["scene"], frame["scene"])
            and number(output["sceneSubmissionSequence"], frame["sequence"])
            and number(output["sceneSubmissionPoint"], frame["point"])
            and number(output["revision" if skip else "sceneRevision"], frame["revision"])
            and number(output["colorRevision"], frame["colorRevision"]), "stale output")
    if skip:
        require(output["acquireSkip"] == "not-ready"
                and not {"status", "graphSnapshot", "outputSubmissionPoint"}.intersection(output),
                "wrong skipped output")
        return frame["point"]
    point = output["outputSubmissionPoint"]
    require(output["event"] == "window-output" and output["status"] == "presented"
            and uint(point, 64) and point > frame["point"] and number(output["generation"], 1)
            and output["presentExport"] is True and frame["extent"] == output["sceneExtent"] == output["extent"]
            and output["image"] == [0, 0, *frame["extent"]] and output["graph"] is frame["graph"],
            "unsettled native-size output")
    passes = ["Composite scene color"] + ([] if scripted else ["Viewer overlay"])
    require(output["passes"] == (passes if output["graph"] else []), "wrong output passes")
    if scripted:
        Graph(output["graphSnapshot"], point).composite(frame["colorRevision"], "Swapchain")
    else:
        require(output["draws"] > 0 and "graphSnapshot" not in output, "expected interactive overlay")
    return point


def check_probe(frame, probe, translation):
    slot = frame["selectedInstance"]["slot"]
    section = probe["section"]
    geometry, materials, *_ = INSTANCES[slot]
    expected = world_position(slot, (1, 2, 3), frame[PHASE], translation)
    require(probe["instance"] == frame["selectedInstance"]
            and probe["key"] == ("standing-ring" if slot == RING else "amber-block")
            and all(number(probe[k], frame[k]) for k in ("revision", "point", "sequence"))
            and uint(section) and section < len(materials)
            and probe["geometry"] == object_id(frame, geometry)
            and probe["material"] == object_id(frame, materials[section])
            and close(probe["rgba"], PROBE_COLORS[materials[section]])
            and probe["rasterEnabled"] is True and close(probe["transformedPoint"], expected),
            "wrong GPU probe owner or pose")


def check_interaction(rows, producer, statistics):
    """One bounded, non-resizing visit. Check every frame even between actions."""
    scene, pending, last = None, None, 0
    frames = {}
    probes = {}
    observed = []
    poses = []
    selected = RING
    edits = 0
    editing = False
    inspected = False
    camera_step = 0
    settled = False
    for row in rows:
        event = row["event"]
        if event in ("control", "device", "mesh-candidate", "complete"):
            continue
        require(not settled and event in ("window-conditions", "edit", "window-publication", "window-output",
                                          "window-probe", "geometry-work", "work-settlement"),
                "unexpected host, skipped presentation or settled event")
        if event == "edit":
            require(not pending and not editing and scene and selected == AMBER
                    and row["instance"] == object_id(scene, AMBER) and row["key"] == "amber-block"
                    and edits < 2 and close(row["translation"], HOME if edits else MOVED),
                    "wrong amber translation")
            editing = True
            edits += 1
        elif event == "window-publication":
            require(not pending and "graphSnapshot" not in row and row["extent"] == [1000, 780],
                    "incomplete or wrong window")
            phase = row[PHASE]
            playing = row[PLAYING]
            selected = row["selectedInstance"]["slot"]
            require(type(playing) is bool and type(phase) in (int, float) and 0 <= phase < PERIOD
                    and (not playing or selected == RING and edits == 1)
                    and selected in (RING, AMBER) and (not editing or selected == AMBER)
                    and type(row["graph"]) is bool and (not inspected or row["graph"]),
                    "unexpected selection, graph or animation")
            inspected = row["graph"]
            prior = scene[PHASE] if scene else 0
            require(phase >= prior if playing else phase == prior, "invalid animation progression")
            orbit = close(row["worldToView"], camera(ORBIT, panel=True))
            if orbit != (camera_step == 1):
                camera_step += 1
                require(scene and not edits and camera_step <= 2, "unexpected camera change")
            check_publication(row, scene, editing or phase != prior, camera(ORBIT if orbit else (0, 0), True),
                              selected)
            check_drawing(row, producer, MAPS, True)
            work = row["geometryWorkStatus"]
            require(work in ("Submitted", "None") and uint(row["probeStatus"]) and row["probeStatus"] <= 1
                    and row["hostRead"] is (inspected and (work == "Submitted" or row["probeStatus"] == 1)),
                    "unexpected work budget or readback")
            if orbit:
                require(inspected and work == "None" and not row["hostRead"],
                        "orbit must run without Statistics or probes")
            if edits and statistics:
                require(work == "Submitted", "missing observed edit")
            if not observed or work != observed[-1]:
                observed.append(work)
            state = (camera_step, edits, selected, playing)
            if not poses or state != poses[-1]:
                poses.append(state)
            scene = pending = row
            frames[row["sequence"]] = row, edits
            editing = False
        elif event == "window-output":
            require(pending, "unpaired or missing presentation")
            last = check_output(pending, row, last, False)
            pending = None
        elif event in ("window-probe", "geometry-work"):
            require(uint(row["sequence"], 64) and row["sequence"] in frames, "delivery before publication")
            owner, edit = frames[row["sequence"]]
            require(owner is not pending, "delivery before output")
            if event == "window-probe":
                check_probe(owner, row, MOVED if edit == 1 else HOME)
                probes.setdefault(row["sequence"], []).append(row["section"])
        elif event == "work-settlement":
            require(not pending and row["canDestroy"] is True and row["terminal"] is False,
                    "incomplete work settlement")
            settled = True

    expected = [(0, 0, RING, False), (1, 0, RING, False), (2, 0, RING, False),
                (2, 0, AMBER, False), (2, 1, AMBER, False), (2, 1, RING, True),
                (2, 1, AMBER, False), (2, 2, AMBER, False)]
    require(poses == expected and not editing and not pending and inspected
            and scene[PHASE] > 0 and scene["bytes"] == 0 and settled == statistics,
            "incomplete orbit, reset, edit, animation, pause, restore or repeat")
    require(observed == (["Submitted", "None", "Submitted"] if statistics else ["None"]),
            "wrong Statistics transitions")
    sampled = set()
    for seq, (frame, edit) in frames.items():
        slot = frame["selectedInstance"]["slot"]
        sections = list(range(4 if slot == AMBER else 1)) if frame["probeStatus"] == 1 else []
        require(sorted(probes.get(seq, [])) == sections, "incomplete GPU probe delivery")
        if sections:
            sampled.add((slot, edit, frame[PHASE] > 0))
    require({(RING, 0, False), (AMBER, 0, False), (AMBER, 1, False),
             (AMBER, 1, True), (AMBER, 2, True)} <= sampled, "missing GPU pose")
    check_work_slots(rows)
    work = verify_work(rows, "auto" if statistics else None)
    require(all(w["testedInstances"] == w["passedInstances"] == len(INSTANCES)
                and number(w["observedSequence"], w["sequence"])
                and w["requestedCount"] == w["materialMapCapacity"] == MAPS for w in work),
            "unexpected visible work")
    return dict(scene=scene["scene"], frames=len(frames), finalPoint=last, finalColor=scene["colorRevision"],
                phase=scene[PHASE], probeFrames=len(probes), statistics=len(work), transitions=observed)


def verify_interactive(rows, backend, adapter, producer, statistics):
    device = check_device(rows, backend, adapter, producer)
    verify_conditions(rows, None)
    require(single((r for r in rows if r["event"] == "complete"), "completion")
            == rows[-1] == {"event": "complete", "status": "passed"}, "incomplete visit")
    return dict(schemaVersion=1, producer=producer, backend=backend, adapter=device["adapter"],
                **check_interaction(rows, producer, statistics))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", type=Path)
    parser.add_argument("--backend", required=True, choices=("vulkan", "d3d12"))
    parser.add_argument("--adapter", required=True)
    parser.add_argument("--producer", required=True, choices=("direct", "direct-unlit", "mesh"))
    parser.add_argument("--statistics", action="store_true")
    args = parser.parse_args()
    text = args.log.read_text(encoding="utf-8", errors="replace")
    require("Hub run " not in text and "Hub launch " not in text, "verify Hub visits separately")
    validation_evidence(text, args.backend, True)
    result = verify_interactive(records(text), args.backend, args.adapter, args.producer, args.statistics)
    releases = read_releases(text)
    require(set(releases) == {1} and releases[1]["reason"] == "shutdown", "wrong swapchain lifetime")
    print(json.dumps(dict(result, host="window")))


if __name__ == "__main__":
    main()
