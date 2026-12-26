"""Drive the Viewer through Win32 input and verify the presented frames and GPU probes."""

import argparse
import json
import math
from pathlib import Path
import subprocess
import sys
import tempfile
import time

from courtyard_reference import AMBER, FIXED, INSTANCES, verify_pose
from viewer_test_support import (
    PREFIX, add_work_options, artifact_hashes, require, validation_environment, validation_evidence,
    verify_conditions, verify_device, verify_work, work_options, work_request,
)
from tools.win32_window import MK_LBUTTON, Win32Window
from tools.window_checks import WindowDriver


RED = [255, 0, 0]
GREEN = [0, 255, 0]
BACKGROUND = [71, 86, 99]  # Linear (16, 24, 32) / 255, encoded once to sRGB.
# Leave half a frame between the short deadline and the next eligible start.
START_TEST_HZ = 5
START_DEADLINE_MS = 1000 // (2 * START_TEST_HZ)


def project(publication, x, y, z=0):
    width, height = publication["extent"]
    matrix = publication["worldToView"]
    view_x, view_y, view_z = (matrix[row] * x + matrix[4 + row] * y + matrix[8 + row] * z
                             + matrix[12 + row] for row in range(3))
    pixels_per_meter = height / (-2 * view_z * math.tan(publication["verticalFovRadians"] / 2))
    return round(width / 2 + pixels_per_meter * view_x), round(height / 2 - pixels_per_meter * view_y)


class Driver(WindowDriver):
    def __init__(self, process, stream, window_pixels):
        super().__init__(process, stream, Win32Window(process.pid, "OrigoViewerWindow"), PREFIX,
                         frame_event="window-output", frames_per_action=3, poll_interval=0.02)
        self.window_pixels = window_pixels
        self.samples = {}

    def probe_group(self, publication, right_x, right_visible=True, right_material_override=False):
        seq = publication["sequence"]

        def group():
            entries = [entry for entry in self.records
                       if entry["event"] == "window-probe" and entry["sequence"] == seq]
            return entries if len(entries) >= 4 else None

        probes = self.wait(f"four GPU probes for scene submission {seq}", group)
        require([(probe["key"], probe["section"]) for probe in probes] ==
                [("left", 0), ("left", 1), ("right", 0), ("right", 1)],
                "unexpected probe identities")
        for entry in probes:
            right = entry["key"] == "right"
            section = 0 if right and right_material_override else entry["section"]
            require("error" not in entry and entry["revision"] == publication["revision"]
                    and entry["point"] == publication["point"]
                    and entry["rasterEnabled"] == (not right or right_visible)
                    and entry["geometry"] == probes[0]["geometry"]
                    and entry["material"] == probes[section]["material"]
                    and entry["rgba"] == ([1, 0, 0, 1] if section == 0 else [0, 1, 0, 1])
                    and entry["transformedPoint"] == [right_x if right else -1, 2, 3, 1],
                    f"wrong GPU data for scene submission {seq}: {entry}")
        return probes

    def presented(self, start=0, **match):
        def expected(entry):
            return (entry["status"] in ("presented", "suboptimal") and entry["draws"] > 0
                    and all(entry[key] == value for key, value in match.items()))

        return self.wait(f"presented output submission {match}",
                         lambda: self.event("window-output", start, expected))

    def check_pair(self, scene, expect_graph=False):
        output = self.presented(sceneSubmissionSequence=scene["sequence"])
        require(output["sceneSubmissionPoint"] == scene["point"] and output["scene"] == scene["scene"]
                and output["outputSubmissionPoint"] > scene["point"]
                and output["colorRevision"] == scene["colorRevision"]
                and output["extent"] == scene["extent"], f"wrong output source: {output}")
        if expect_graph:
            require(output["graph"] and output["passes"] == ["Composite scene color", "Viewer overlay"]
                    and output["presentExport"], f"wrong output graph: {output}")
        return output

    def check_pixels(self, name, scene, right_x=2, right_colors=(RED, GREEN), vacated=None):
        width, height = scene["extent"]
        locations = [project(scene, center + x, y) for center in (-2, right_x)
                     for x, y in ((0.3, -0.45), (-0.3, 0.45))]
        locations.append((width * 4 // 5, height // 5))
        colors = [RED, GREEN, *right_colors, BACKGROUND]
        if vacated is not None:
            locations.append(project(scene, vacated, 0))
            colors.append(BACKGROUND)
        self.verify_pixels(name, locations, colors)

    def verify_pixels(self, name, locations, colors):
        if not self.window_pixels:
            return
        samples = None

        def expected():
            nonlocal samples
            samples = self.window.sample_pixels(locations)
            return samples if samples and all(
                all(abs(a - b) <= 2 for a, b in zip(sample["rgb"], color))
                for sample, color in zip(samples, colors)) else None

        try:
            self.samples[name] = self.wait(f"{name} window pixels at {locations}", expected)
        except ValueError as error:
            raise ValueError(f"{error}: expected {colors}, sampled {samples}") from error

    def check_camera(self, initial):
        start = len(self.records)
        self.window.drag((285, 24), (620, 120))
        self.window.wheel(300, 75)
        self.wait_frames(start, "panel drag and wheel")
        require(all(entry["worldToView"] == initial["worldToView"] for entry in self.records[start:]
                    if entry["event"] == "window-publication"), "UI input moved the camera")

        previous = initial
        for name, action in (
            ("orbit", lambda: self.window.drag((580, 300), (604, 316))),
            ("pan", lambda: self.window.drag((600, 300), (610, 289), pan=True)),
            ("zoom", lambda: self.window.wheel(650, 350)),
            ("reset", lambda: self.click("Reset camera")),
        ):
            start = len(self.records)
            action()
            scene = self.wait(f"camera {name}", lambda: self.event("window-publication", start,
                lambda entry: entry["worldToView"] != previous["worldToView"]))
            same_orientation = all(math.isclose(a, b, abs_tol=1e-5) for a, b in
                                   zip(scene["worldToView"][:12], previous["worldToView"][:12]))
            require(scene["revision"] == initial["revision"] and scene["bytes"] == 0
                    and scene["geometryBytes"] == 0 and scene["sequence"] > previous["sequence"]
                    and ((name in ("pan", "zoom")) == same_orientation),
                    f"camera {name} edited the scene or changed the wrong camera components")
            self.check_pair(scene)
            self.check_pixels(name, scene)
            previous = scene
        require(previous["worldToView"] == initial["worldToView"], "reset did not restore the camera")

    def check_courtyard(self, initial):
        require(initial["preset"] == "First World courtyard" and initial["directionalLight"]
                and initial["animationPhaseSeconds"] == 0 and not initial["animationPlaying"]
                and initial["uploads"] == [9, 5, 8, 25] and initial["geometryUploads"] == 5 and initial["geometryBytes"] == 74664
                and initial["rasterDraws"] == 25 and initial["triangles"] == 4250,
                "courtyard did not draw all nine instances from five resident meshes")
        ring = self.wait("standing ring probe", lambda: self.event("window-probe",
            match=lambda entry: entry["sequence"] == initial["sequence"]))
        require(ring["key"] == "standing-ring" and ring["section"] == 0 and ring["rasterEnabled"],
                "courtyard did not probe the standing ring first")

        # Interior points away from silhouettes and the overlay: position, lit, unlit.
        block_top = (-3.4, 2.259, -0.15)
        paving = [61, 73, 75]
        points = [((1.162, 2.68, -0.445), [59, 157, 147], [66, 177, 166]),  # ring rim
                  ((0, 2.68, -0.65), BACKGROUND, BACKGROUND),               # open ring center
                  ((3.25, 1.88, -1.2), [148, 179, 206], [154, 184, 212]),  # main orb
                  ((2.55, 0.6048, 2), [222, 182, 113], [224, 184, 114]),   # shared orb with override
                  (block_top, [213, 175, 109], [224, 184, 114]),            # block top
                  ((-1.9, 0.784, 2.15), [213, 175, 109], [224, 184, 114]), # shared block
                  ((0.5, 1.30, 0.1), [127, 122, 114], [134, 129, 120]),     # plinth cap
                  ((0, 0.5, 0.47), [77, 81, 85], [91, 96, 101]),           # plinth side
                  ((0, 0, 3.5), paving, [66, 77, 79])]                     # paving
        locations = [project(initial, *p) for p, _, _ in points]
        self.verify_pixels("courtyard-lit", locations, [lit for _, lit, _ in points])
        for enabled in (False, True):
            start = len(self.records)
            self.click("Directional light")
            view = self.wait("light toggle", lambda: self.event("window-publication", start,
                lambda entry: entry["directionalLight"] == enabled))
            require(view["revision"] == initial["revision"] and not view["bytes"]
                    and not view["geometryUploads"] and view["rasterDraws"] == initial["rasterDraws"]
                    and view["worldToView"] == initial["worldToView"],
                    "light toggle changed the camera, scene tables or resident geometry")
            self.check_pair(view)
            if enabled:
                self.verify_pixels("courtyard-relit", locations, [lit for _, lit, _ in points])
            else:
                self.verify_pixels("courtyard-unlit", locations, [unlit for _, _, unlit in points])

        self.click("Inspect graphs")
        start = len(self.records)
        self.click("Amber block")
        before = self.wait("selected block probe", lambda: self.event("window-probe", start,
            lambda entry: entry["key"] == "amber-block" and entry["section"] == 0))
        self.click("X")
        self.window.type_number(5)
        self.click("Apply")
        moved = self.wait("courtyard instance upload", lambda: self.event("window-publication", start,
            lambda entry: entry["uploads"] == [1, 0, 0, 0]))
        require(moved["revision"] == initial["revision"] + 1 and moved["bytes"] == 112
                and moved["geometryUploads"] == 0 and moved["rasterDraws"] == 25,
                "moving the block did not preserve shared mesh residency")
        after = self.wait("edited block probe", lambda: self.event("window-probe", start,
            lambda entry: entry["sequence"] == moved["sequence"] and entry["section"] == 0))
        expected = before["transformedPoint"].copy()
        expected[0] += 8.4  # -3.4 -> 5; the sculpture's original rotation and scale stay intact.
        require(before["instance"] == after["instance"] and before["geometry"] == after["geometry"]
                and all(math.isclose(a, b, abs_tol=1e-5) for a, b in
                        zip(after["transformedPoint"], expected)),
                "edited courtyard probe lost instance identity, rotation, or scale")
        self.check_pair(moved, expect_graph=True)
        self.verify_pixels("courtyard-moved", [project(moved, *block_top)], [paving])
        edit = self.wait("Amber block translation", lambda: self.event("edit", start))
        self.check_animation(moved, after, edit["translation"])

    def check_animation(self, moved, rest_probe, translation):
        def held_frame(start):
            held = self.wait("paused animation", lambda: self.event("window-publication", start,
                lambda entry: not entry["animationPlaying"]))
            later = self.wait("unchanged paused frame", lambda: self.event("window-publication", start,
                lambda entry: entry["sequence"] >= held["sequence"] + 2))
            require(not later["animationPlaying"] and later["revision"] == held["revision"]
                    and later["animationPhaseSeconds"] == held["animationPhaseSeconds"]
                    and later["bytes"] == later["geometryBytes"] == 0,
                    "paused animation changed the scene or advanced its phase")
            return held

        start = len(self.records)
        self.click("Animate sculpture")
        held = held_frame(start)
        require(held["revision"] == moved["revision"] and held["animationPhaseSeconds"] == 0,
                "enabling animation while its sculpture is selected must keep the pose")

        start = len(self.records)
        self.click("Standing ring")
        running = self.wait("animated instance upload", lambda: self.event("window-publication", start,
            lambda entry: entry["animationPlaying"] and entry["animationPhaseSeconds"] > 0.04))
        require(running["revision"] > moved["revision"] and running["uploads"] == [1, 0, 0, 0]
                and running["bytes"] == 112 and running["geometryBytes"] == 0
                and running["rasterDraws"] == moved["rasterDraws"],
                "a playing frame must update only the animated instance")
        self.check_pair(running, expect_graph=True)

        start = len(self.records)
        self.click("Amber block")
        held = held_frame(start)
        probe = self.wait("held sculpture probe", lambda: self.event("window-probe", start,
            lambda entry: entry["key"] == "amber-block" and entry["section"] == 0
            and entry["revision"] == held["revision"]))
        phase = held["animationPhaseSeconds"]
        angle = math.tau * phase / 16
        dx, dy, dz = (point - center for point, center in
                      zip(rest_probe["transformedPoint"], translation))
        x, y, z = translation
        expected = [x + math.cos(angle) * dx + math.sin(angle) * dz,
                    y + dy, z - math.sin(angle) * dx + math.cos(angle) * dz, 1]
        require(phase >= running["animationPhaseSeconds"] and probe["instance"] == rest_probe["instance"]
                and probe["geometry"] == rest_probe["geometry"]
                and all(math.isclose(a, b, abs_tol=1e-5)
                        for a, b in zip(probe["transformedPoint"], expected)),
                "GPU pose must rotate around the edited center and hold when selected")

        self.click("Animate sculpture")
        self.click("Standing ring")
        stopped = held_frame(len(self.records))
        require(stopped["animationPhaseSeconds"] == phase and stopped["revision"] == held["revision"],
                "the manual animation switch must keep the sculpture paused after deselection")

    def drive(self, backend, courtyard=False, work=None, once=False):
        self.wait("Viewer window", self.window.find)
        device = self.wait("device", lambda: self.event("device"))
        require(device["backend"] == backend, "wrong Viewer backend")
        initial = self.wait("first scene view", lambda: self.event("window-publication"))
        first = self.check_pair(initial)
        if work is not None:
            inspection, _ = work_request(work, initial["rasterDraws"])
            result = self.wait("initial work", lambda: self.event("geometry-work",
                match=lambda entry: entry["sequence"] == initial["sequence"]))
            require((result["testedInstances"], result["passedInstances"], result["requestedCount"])
                    == ((9, 9, 25) if courtyard else (2, 2, 4)), "incorrect initial work counts")
            if inspection == "Detailed" and result["effectiveCount"]:
                self.wait("follow control", lambda: self.event("control", match=lambda e: e["name"] == "Follow item"))
                self.click("Follow item")
                first_item = self.wait("follow item", lambda: self.event("follow-item"))
                later = self.wait("follow next submission", lambda: self.event("follow-item",
                    match=lambda e: e["sequence"] > first_item["sequence"]))
                keys = ("scene", "instanceSlot", "instanceGeneration", "sectionIndex")
                require(all(first_item[k] == later[k] for k in keys), "follow changed instance or section")
                for item in (first_item, later):
                    data = self.event("geometry-work", match=lambda e: e["sequence"] == item["sequence"])
                    matches = [i for i, entry in enumerate(data["list"][:data["effectiveCount"]])
                               if all(entry[k] == item[k] for k in keys[1:])]
                    require(matches == ([] if item["index"] is None else [item["index"]]),
                            "followed item not located by identity in the delivered prefix")
                self.click("Follow item")
            if once:
                self.wait("Statistics after target", lambda: self.event("geometry-work",
                    match=lambda entry: entry["sequence"] == 3))
            for status in ("None", "Submitted"):
                start = len(self.records)
                self.click(inspection)
                scene = self.wait(f"work {status}", lambda: self.event("window-publication", start,
                    lambda entry: entry["geometryWorkStatus"] == status))
                require(scene["bytes"] == scene["geometryBytes"] == 0
                        and scene["rasterDraws"] == initial["rasterDraws"], "work toggle changed geometry")
                self.check_pair(scene)
        if courtyard:
            self.check_courtyard(initial)
            self.finish()
            return
        require(not initial["directionalLight"] and initial["rasterDraws"] == 4
                and initial["triangles"] == 4 and initial["geometryBytes"] == 72,
                "initial unlit view did not draw both sections and upload the shared geometry once")
        self.probe_group(initial, 3)
        self.check_pixels("initial", initial)
        self.check_camera(initial)
        self.click("Inspect graphs")
        self.click("Right")
        self.click("X")
        self.window.type_number(5)
        self.click("Apply")
        edit = self.wait("Right transform edit", lambda: self.event("edit"))
        require(edit["key"] == "right" and edit["translation"] == [5, 0, 0],
                f"ImGui applied the wrong edit: {edit}")
        changed = self.wait("112-byte scene submission", lambda: self.event(
            "window-publication", match=lambda entry: entry["bytes"] == 112))
        require(changed["uploads"] == [1, 0, 0, 0]
                and changed["revision"] == initial["revision"] + 1 and changed["hostRead"],
                "the edit did not record a single instance update and a HostRead barrier")
        edited_probes = self.probe_group(changed, 6)
        require(edited_probes[2]["instance"] == edit["instance"], "edited the wrong instance")
        self.check_pair(changed, expect_graph=True)
        self.check_pixels("moved", changed, right_x=5, vacated=2)

        start = len(self.records)
        self.click("Read GPU")
        repeated = self.wait("zero-byte readback scene submission", lambda: self.event(
            "window-publication", start, lambda entry: entry["probeStatus"] == 1))
        require(repeated["bytes"] == 0 and repeated["uploads"] == [0, 0, 0, 0]
                and repeated["revision"] == changed["revision"] and repeated["hostRead"],
                "explicit GPU read changed the scene")
        self.probe_group(repeated, 6)

        self.click("Section 1 Red")
        material = self.wait("section override", lambda: self.event(
            "window-publication", match=lambda entry: entry["uploads"] == [0, 0, 0, 1]))
        require(material["revision"] == changed["revision"] + 1 and not material["geometryBytes"],
                "section override did not update just the material map")
        self.probe_group(material, 6, right_material_override=True)
        self.check_pair(material, expect_graph=True)
        self.check_pixels("override", material, right_x=5, right_colors=(RED, RED))
        self.click("Raster enabled")
        hidden = self.wait("hidden Right", lambda: self.event(
            "window-publication", match=lambda entry: entry["rasterDraws"] == 2))
        require(hidden["revision"] == material["revision"] + 1 and hidden["uploads"] == [1, 0, 0, 0],
                "hiding Right did not update just the instance")
        self.probe_group(hidden, 6, right_visible=False, right_material_override=True)
        self.check_pair(hidden, expect_graph=True)
        self.check_pixels("hidden", hidden, right_x=5, right_colors=(BACKGROUND, BACKGROUND))

        # Do not let Win32 coalesce the two resizes into one rebuild.
        previous = first
        for extent in ([880, 670], [1080, 720]):
            start = len(self.records)
            self.window.resize(*extent)
            resized = self.presented(start, extent=extent)
            require(resized["generation"] > previous["generation"], f"no new generation at {extent}")
            scene = self.event("window-publication", start,
                               lambda entry: entry["sequence"] == resized["sceneSubmissionSequence"])
            require(scene is not None, f"missing scene for resized output at {extent}")
            self.check_pair(scene, expect_graph=True)
            self.check_pixels(f"resize-{extent[0]}", scene, right_x=5, right_colors=(BACKGROUND, BACKGROUND))
            previous = resized

        start = len(self.records)
        self.window.minimize()
        minimized = self.wait("minimized", lambda: self.event("minimized", start))
        minimized_at = self.records.index(minimized, start)
        time.sleep(0.20)
        self.collect()
        require(not self.event("window-publication", minimized_at)
                and not self.event("window-output", minimized_at),
                "Viewer submitted a new frame while minimized")
        start = len(self.records)
        self.window.restore()
        resumed = self.wait("restored", lambda: self.event("restored", start))
        restored = self.presented(self.records.index(resumed, start) + 1, extent=previous["extent"])
        require(restored["generation"] > previous["generation"],
                "restore did not resume at a new swapchain generation")
        start = len(self.records)
        self.click("Read GPU")
        after_restore = self.wait("readback after restore", lambda: self.event(
            "window-publication", start, lambda entry: entry["probeStatus"] == 1))
        self.probe_group(after_restore, 6, right_visible=False, right_material_override=True)
        self.check_pair(after_restore, expect_graph=True)
        self.check_pixels("restored", after_restore, right_x=5, right_colors=(BACKGROUND, BACKGROUND))
        self.finish()

    def check_profile_details(self, interact):
        # Default window and font. ImGui tabs need a preceding frame of hover. A zero-delta
        # wheel message supplies the client position without moving the desktop cursor.
        def click(name, x, y):
            interact("hover " + name, lambda: self.window.wheel(x, y, 0))
            interact(name, lambda: self.window.click(x, y))

        def find_mark(name, color, top, bottom, left, right):
            if not self.window_pixels:
                return

            def mark():
                capture = self.window.capture_rgb()
                if not capture:
                    return None
                (width, _), rgb = capture
                for y in range(top, bottom):
                    start = (width * y + left) * 3
                    end = (width * y + right) * 3
                    offset = rgb.find(bytes(color), start, end)
                    if offset >= 0 and offset % 3 == 0:
                        return [{"client": [offset // 3 % width, y], "rgb": color}]
                return None

            self.samples[name] = self.wait(name, mark)

        click("focus details", 60, 473)
        click("scene GPU", 78, 514)
        click("first pass", 127, 571)
        click("sort by time", 108, 535)
        click("timeline", 40, 534)
        find_mark("selected pass", [251, 184, 103], 560, 580, 216, 485)
        click("output GPU", 161, 514)
        click("counters", 226, 514)
        click("pin first counter", 21, 554)
        click("work", 287, 514)
        click("observation", 356, 514)
        click("identity", 425, 514)
        click("show history", 39, 473)
        find_mark("pinned counter", [246, 205, 119], 593, 611, 460, 990)

    def click_profile_detail(self, name, x, y):
        for send in (lambda: self.window.wheel(x, y, 0), lambda: self.window.click(x, y)):
            self.collect()
            start = len(self.records)
            send()
            self.wait_frames(start, name)
        self.wait_frames(len(self.records), name)
        return next(e for e in reversed(self.records) if e["event"] == "profile-ui")

    def check_profile_graphs(self, backend):
        self.wait("Viewer window", self.window.find)
        device = self.wait("device", lambda: self.event("device"))
        require(device["backend"] == backend and self.window.client_extent() == (1000, 780),
                "unexpected backend or profiler layout")
        settled = self.wait("settled courtyard", lambda: self.event(
            "window-publication", match=lambda e: e["sequence"] >= 12))
        self.click("Profiler")
        self.wait("profiler", lambda: self.event("profile-ui"))

        click = self.click_profile_detail

        def record_next(role, y):
            start = len(self.records)
            selection = click("record next " + role, 554, y)
            publication = self.event("profile-graph", start)
            require(publication, f"no {role} graph published before Jump")
            require(publication["role"] == role, f"expected {role} graph, recorded {publication['role']}")
            require(publication["graph"], f"{role} graph was not retained")
            return selection, publication["operation"]

        tab_y, record_y, jump_y = 514, 550, 568
        held = click("hold", 755, 128)
        click("focus", 60, 473)
        click("scene", 78, tab_y)
        selected = click("consume work", 120, 687)
        require(selected["selection"] == "Hold" and selected["scenePass"] == 7
                and selected["operation"] == held["operation"], "unexpected timed pass")
        click("track pass", 656, record_y)
        previous, scene_op = record_next("scene", record_y)
        require(previous["operation"] == held["operation"] and previous["scenePass"] == 7,
                "graph request replaced the source")
        scene = click("jump to retained graph", 514, jump_y)
        require(scene["operation"] == scene_op > held["operation"] and scene["scenePass"] is None,
                "Jump did not select the new scene or reused the original pass")
        first = click("first recorded node", 578, 680)
        require(first["scenePass"] == 0, "recorded node did not select its timing")
        consume = click("consume time", 112, 721)
        require(consume["scenePass"] == 7 and consume["sceneGraph"] == scene["sceneGraph"],
                "timing selected the wrong graph")
        click("color output", 778, 533)
        composite = click("composite", 120, 569)
        require(composite["outputPass"] == 0 and composite["scenePass"] == 7
                and composite["operation"] == scene["operation"], "color link lost its source")
        click("scene source", 784, 533)
        frozen = click("freeze", 117, 449)
        require(frozen["selection"] == "Freeze" and frozen["scenePass"] == 7
                and frozen["sceneGraph"] == consume["sceneGraph"], "round trip changed execution")
        # Freeze adds a snapshot size line until Record next graph replaces the selection result.
        snapshot_row = 17  # Default ImGui font height plus item spacing.
        click("output", 161, tab_y + snapshot_row)
        previous, output_op = record_next("output", record_y + snapshot_row)
        require(previous["selection"] == "Freeze" and previous["operation"] == scene["operation"],
                "next output discarded Freeze")
        output = click("jump to output", 514, jump_y)
        require(output["operation"] == output_op > scene["operation"], "Jump did not select the new output")
        require(output["version"] == held["version"], "output navigation changed timing configuration")
        click("select composite", 120, 569)
        changed = click("time this occurrence", 770, record_y)
        require(changed["version"] == held["version"] + 1, "explicit Selected plan not applied")
        click("show tracked history", 52, 474)
        tracked = click("older consume work instance", 719, 602)
        require(tracked["scenePass"] == 7 and tracked["outputPass"] is None
                and held["operation"] < tracked["operation"] < output["operation"]
                and tracked["version"] == changed["version"], "track lost the selected instance")
        self.click("Profiler")
        hidden = len(self.records)
        self.wait_frames(hidden, "hidden recording")
        require(not self.event("profile-ui", hidden), "hidden profiler still drew controls")
        start = self.click("Profiler")
        reopened = self.wait("reopened track", lambda: self.event("profile-ui", start))
        require(reopened["recording"] and reopened["history"] > tracked["history"]
                and not reopened["height"] and all(reopened[k] == tracked[k] for k in
                    ("run", "version", "selection", "operation", "sceneGraph", "scenePass",
                     "outputGraph", "outputPass", "tracked")), "hiding retargeted the tracked pass")
        self.finish()
        rows = [e for e in self.records if e["event"] == "window-profile"]
        scenes = [r for r in rows if r["sceneGraphRetained"]]
        outputs = [r for r in rows if r["outputGraphRetained"]]
        require(len(scenes) == len(outputs) == 1 and scenes[0]["sceneGraph"] == scene["sceneGraph"]
                and outputs[0]["outputGraph"] == output["outputGraph"],
                "retention did not match the requested roles and executions")
        for event in ("window-publication", "window-output"):
            require(sum(e["graph"] for e in self.records if e["event"] == event) == 1,
                    "implicit graph recording")
        require(all(not e["probeStatus"] and e["worldToView"] == settled["worldToView"]
                    and e["revision"] == settled["revision"] for e in self.records
                    if e["event"] == "window-publication" and e["sequence"] > 12),
                "historical navigation triggered probes or edited the view")
        for row in rows:
            operation = row["operation"]
            require(not row["pending"], f"incomplete collection for operation {operation}")
            require(row["scenePoint"] == row["producerPoint"], f"wrong color source for operation {operation}")
            if row["configuration"] == held["version"]:
                expected = row["scenePassCount"] > 7 and row["outputPassCount"] == 2
            else:
                expected = (row["configuration"] == changed["version"] and not row["sceneTimed"]
                            and row["outputPassCount"] == 1 and row["outputTimed"])
            require(expected, f"unexpected pass timings for operation {operation}: "
                    f"version={row['configuration']}, scene={row['scenePassCount']}, "
                    f"output={row['outputPassCount']}, workBudgetFull={row['workBudgetFull']}")
        require(rows[-1]["configuration"] == changed["version"], "Selected plan never reached history")

    def edit_measurement(self, name, value, start):
        # InputInt includes the +/- buttons and label in its outer rect.
        field = self.event("control", start, lambda e: e["name"] == name)
        x, y, _, bottom = field["rect"]
        self.window.click(int(x + 20), int((y + bottom) / 2))
        self.wait_frames(len(self.records), name + " focus")
        self.window.type_number(value)
        self.wait_frames(len(self.records), name + " edit")

    def check_measurement_start(self, backend):
        self.wait("Viewer window", self.window.find)
        self.wait_frames(0, "first scene")
        require(self.event("device")["backend"] == backend and not self.window.is_foreground(),
                "wrong backend or diagnostic window took focus")
        width, height = self.event("window-conditions")["extent"]
        self.click("Profiler")
        self.click("Measure")
        self.edit_measurement("Warm-up", 0, 0)
        self.edit_measurement("Members", 1, 0)
        self.edit_measurement("Deadline ms", START_DEADLINE_MS, 0)
        for moving in (False, True):
            if moving:
                self.click("New measurement")
            start = len(self.records)
            button = next((e for e in reversed(self.records)
                           if e["event"] == "control" and e["name"] == "Start measurement"), None)
            require(button, "missing Start measurement control")
            x0, y0, x1, y1 = button["rect"]
            # Driver.click waits several frames, which would miss the early wake.
            self.window.click(int((x0 + x1) / 2), int((y0 + y1) / 2))
            request = self.wait("measurement start", lambda: self.event("measurement-start", start))
            if moving:
                require(not self.event("window-publication", start, lambda e: e["sequence"] > request["sequence"]),
                        "missed the input window before the first measured operation")
                self.window.move_pointer(2 * width // 3, height // 3)
            result = self.wait("measurement review", lambda: self.event("measurement-review", start))
            require(result["success"] and result["members"] == result["attempts"] == 1
                    and not result["warmed"] and result["startSequence"] == request["sequence"],
                    f"measurement did not start on the next operation (moving={moving}): {result}")
            self.wait_frames(len(self.records), "review")
        self.finish()
        rows = [e for e in self.records if e["event"] == "window-profile"]
        starts = [e["sequence"] for e in self.records if e["event"] == "measurement-start"]
        require([r["sequence"] for r in rows] == [s + 1 for s in starts],
                "measurement skipped its first eligible operation")

    def check_measurement(self, backend, cwd, output, window_fps, vsync):
        from run_measurement import verify, window_negatives

        self.wait("Viewer window", self.window.find)
        require(self.wait("device", lambda: self.event("device"))["backend"] == backend,
                "wrong Viewer backend")
        self.wait("settled courtyard", lambda: self.event(
            "window-publication", match=lambda e: e["sequence"] >= 12))

        def control(name, start):
            self.wait(name, lambda: self.event("control", start, lambda e: e["name"] == name))
            self.wait_frames(len(self.records), name)

        def open_panel():
            start = len(self.records)
            self.click("Profiler")
            control("Measure", start)
            self.click("Measure")

        def review(start):
            return self.wait("measurement review", lambda: self.event(
                "measurement-review", start), timeout=40)

        def export(receipt, stop, filename=None):
            start = len(self.records)
            self.click("Export JSON")
            event = self.wait("report", lambda: self.event("measurement-export", start))
            path = Path(event["path"])
            require(path.parent == cwd and event["exportNs"] > 0, "wrong report location or duration")
            data = path.read_bytes()
            (output / ((filename or stop) + ".json")).write_bytes(data)
            doc = json.loads(data)
            header, summary = doc["header"], doc["summary"]
            doc["members"].reverse()
            verify(doc)
            workload = header["workload"]
            verify_conditions(self.records, window_fps, workload, vsync=vsync)
            require(header["schema"] == "origo.measurement/3" and summary["stop"] == stop and header["host"] == "viewer"
                    and header["workload"]["event"] == "viewer-window"
                    and header["device"] == self.event("device")
                    and int(header["run"]) == receipt["run"]
                    and int(header["cutoff"]) == receipt["cutoff"]
                    and header["attempts"] == receipt["attempts"]
                    and header["warmed"] == receipt["warmed"]
                    and header["failedAttempts"] == receipt["failures"]
                    and summary["success"] == event["success"] == receipt["success"]
                    and summary["sceneAndWork"] == receipt["joint"]
                    and summary["pendingAtCutoff"] == receipt["expired"]
                    and all(summary[k] == receipt[k] for k in (
                        "members", "excluded", "missingRequired", "businessValid"))
                    and all(summary[key]["count"] == receipt[label] for key, label in (
                        ("sceneNs", "scene"), ("outputNs", "output"), ("effectiveItems", "work"),
                        ("sceneNsPerEffectiveItem", "nonzeroWork"))), "review and report differ")
            return doc, path

        open_panel()
        control("Start measurement", 0)
        self.click("CPU only")
        self.click("Start measurement")
        require(not self.event("measurement-start"), "accepted a required GPU time in CPU mode")
        self.click("Graph")
        self.click("Require work")
        self.click("Output time")
        start = len(self.records)
        self.click("Start measurement")
        request = self.wait("start", lambda: self.event("measurement-start", start))
        control("Stop measurement", start)
        self.click("Profiler")
        hidden = len(self.records)
        receipt = review(start)
        require(not self.event("profile-ui", hidden) and receipt["members"] == 300
                and receipt["startSequence"] == request["sequence"], "hidden measurement failed")
        open_panel()
        control("Export JSON", hidden)
        require(not next(e for e in reversed(self.records)
                         if e["event"] == "profile-ui")["recording"], "recording not restored")
        # Preserve the actual admission results even when the GPU ran out of timing pages.
        doc, path = export(receipt, "complete")
        require(receipt["success"] and receipt["joint"] == 300,
                f"incomplete hidden coverage, inspect complete.json: {receipt}")
        header, summary = doc["header"], doc["summary"]
        rows = {int(row["operation"]): row for row in doc["members"]}
        require(header["requireSceneTime"] and header["requireOutputTime"] and header["requireWork"]
                and header["warmup"] == 2 and receipt["attempts"] == 302
                and int(header["workload"]["startSequence"]) == request["sequence"]
                and min(rows) == receipt["firstMember"] > receipt["firstWarmup"]
                and int(rows[min(rows)]["sequence"]) == request["sequence"] + 3,
                "Start admitted a partial operation or shifted warm-up")
        self.wait_frames(len(self.records), "saved path")
        for label, metric, rank in (("Scene ns", "sceneNs", "p50"),
                                    ("Scene ns", "sceneNs", "p95"),
                                    ("Scene ns", "sceneNs", "max"),
                                    ("Items", "effectiveItems", "p95")):
            expected = int(summary[metric][rank + "Operation"])
            last = next((e for e in reversed(self.records) if e["event"] == "measurement-selection"), {})
            if last.get("operation") == expected:
                self.click("CPU ns P50" if int(summary["cpuNs"]["p50Operation"]) != expected
                           else "CPU ns Max")
            start = len(self.records)
            self.click(label + " " + rank.capitalize())
            selected = self.wait("rank selection", lambda: self.event("measurement-selection", start))
            require(selected["operation"] == expected
                    and selected[metric] == summary[metric][rank]
                    and selected["sequence"] == int(rows[expected]["sequence"])
                    and selected["scenePoint"] == int(rows[expected]["sceneGraph"]["point"]),
                    "rank click selected a different frozen member")
        start = len(self.records)
        self.click("Export JSON")
        self.wait("existing path", lambda: self.event("measurement-export-error", start))
        self.wait_frames(len(self.records), "export error")
        original = (output / "complete.json").read_bytes()
        require(not self.event("measurement-export", start) and path.read_bytes() == original
                and not path.with_suffix(".json.partial").exists(), "failed export published a report")
        path.rename(cwd / "original.json")
        _, retried = export(receipt, "complete", "retry")
        require(retried == path and retried.read_bytes() == original, "retry changed the frozen report")

        for stop in ("stopped", "configuration-changed", "deadline"):
            self.wait_frames(len(self.records), "review")
            start = len(self.records)
            self.click("New measurement")
            control("Start measurement", start)
            if stop == "deadline":
                self.edit_measurement("Deadline ms", 600, start)
            self.click("Start measurement")
            control("Stop measurement", start)
            if stop == "stopped":
                self.click("Stop measurement")
            elif stop == "configuration-changed":
                self.window.resize(1080, 720)
            result = review(start)
            require(not result["success"] and 0 < result["members"] < 300, "lost partial review")
            control("Export JSON", start)
            partial, _ = export(result, stop)
            if stop == "deadline":
                require(partial["header"]["deadlineMs"] == 600, "wrong collection deadline")
            if result["expired"]:
                self.wait_frames(len(self.records), "saved partial report")
                start = len(self.records)
                self.click("Filter members")
                gap = self.wait("missing member", lambda: self.event("measurement-selection", start))
                # All three channels are required here. A BudgetFull result can precede
                # the pending tail. The filter selects the earliest issue of either kind.
                def issue(row):
                    return (not row["valid"] or row["presentation"] in ("pending", "failed")
                            or any(row[key]["state"] != "available" for key in ("sceneGraph", "outputGraph", "work"))
                            or not row["work"]["effective"])

                first_issue = min(int(row["operation"]) for row in partial["members"] if issue(row))
                require(gap["operation"] == first_issue, "filter skipped the first missing or excluded member")
        # Zero warm-up must include the very next output even with both GPU clocks off.
        start = len(self.records)
        self.click("New measurement")
        control("Start measurement", start)
        self.edit_measurement("Deadline ms", 30000, start)
        self.edit_measurement("Warm-up", 0, start)
        self.edit_measurement("Members", 8, start)
        self.click("Scene time")
        self.click("Output time")
        self.click("CPU only")
        self.click("Measure anchor")
        control("Output submission", start)
        self.click("Output submission")
        self.click("Start measurement")
        cpu = review(start)
        control("Export JSON", start)
        report, _ = export(cpu, "complete", "cpu")
        require(cpu["success"] and cpu["members"] == cpu["work"] == 8
                and not cpu["scene"] and not cpu["output"] and not cpu["warmed"]
                and report["header"]["anchor"] == "output-submission"
                and report["summary"]["cpuNs"]["count"] == 8
                and min(int(r["sequence"]) for r in report["members"]) == cpu["startSequence"] + 1,
                "wrong CPU-only output measurement")
        self.finish()
        warmup = self.event("window-profile", match=lambda e: e["operation"] == receipt["firstWarmup"])
        require(warmup and warmup["sequence"] == request["sequence"] + 1,
                "first warm-up was not the next complete operation")
        window_negatives(doc)

    def check_profiler(self, backend):
        self.wait("Viewer window", self.window.find)
        device = self.wait("device", lambda: self.event("device"))
        require(device["backend"] == backend, "wrong Viewer backend")
        initial = self.wait("first scene", lambda: self.event("window-publication"))
        self.wait_frames(len(self.records), "initial layout")
        require(self.window.client_extent() == (1000, 780), "expected default profiler layout")

        def ui():
            self.collect()
            return next(record for record in reversed(self.records) if record["event"] == "profile-ui")

        def interact(name, action):
            self.collect()
            start = len(self.records)
            action()
            self.wait_frames(start, name)

        def open_recording():
            # An auto-sized popup can take a second layout pass to become visible.
            # Never reuse the previous popup's coordinates after a display change.
            self.collect()
            start = len(self.records)
            self.click("Recording")
            self.wait("record settings layout", lambda: self.event(
                "control", start, lambda e: e["name"] == "Stop"))

        self.click("Profiler")
        self.wait("empty profiler", lambda: self.event("profile-ui"))
        require(not ui()["recording"] and not ui()["history"], "opening profiler started recording")
        open_recording()
        self.click("All")
        self.click("Apply recording")
        self.wait("rolling history", lambda: self.event("profile-ui", match=lambda e: e["history"] >= 12))
        require(ui()["recording"] and not ui()["height"], "recording changed the display")
        self.verify_pixels("compact", [project(initial, x, y) for x, y in
                           ((-1.7, -0.45), (-2.3, 0.45), (2.3, -0.45), (1.7, 0.45))],
                           [RED, GREEN, RED, GREEN])
        # Hit a compact row, then drag outside the history into the viewport.
        interact("summary", lambda: self.window.click(755, 128))
        self.wait("expanded", lambda: self.event("profile-ui", match=lambda e: e["height"] > 0))
        held = ui()
        require(held["selection"] == "Hold" and held["height"] == 351, "row did not select its source")
        self.check_profile_details(interact)
        require(ui()["selection"] == "Hold" and ui()["operation"] == held["operation"]
                and ui()["version"] == held["version"], "details changed selection or recording")
        interact("history drag", lambda: self.window.drag((420, 570), (620, 300)))
        interact("history wheel", lambda: self.window.wheel(650, 585))
        interact("history pan", lambda: self.window.drag((555, 605), (665, 305), pan=True))
        interact("freeze", lambda: self.window.click(119, 449))
        frozen = ui()
        require(frozen["selection"] == "Freeze", "could not freeze a history point")
        interact("press splitter", lambda: self.window.press(665, 432))
        interact("resize profiler", lambda: self.window.move_pointer(665, 355, MK_LBUTTON))
        interact("release splitter", lambda: self.window.release(665, 355))
        self.wait("splitter at release", lambda: abs(ui()["height"] - 425) <= 1)
        self.click("Profiler")
        start = len(self.records)
        self.click("Profiler")
        self.wait("compact reopened", lambda: self.event("profile-ui", start,
                  lambda e: e["height"] == 0 and e["history"] > frozen["history"]))
        require(ui()["operation"] == frozen["operation"] and ui()["selection"] == "Freeze"
                and ui()["history"] > frozen["history"] and not ui()["height"],
                "hiding or collapsing discarded Freeze or paused the host")
        open_recording()
        self.click("Stop")
        self.wait("recording stopped", lambda: self.event("profile-ui",
                  match=lambda e: e["version"] > held["version"] and not e["recording"]))
        stopped = ui()
        self.wait_frames(len(self.records), "stopped")
        require(ui()["history"] == stopped["history"] and stopped["history"] > 0,
                "stopping lost history or admitted another operation")
        fields = ("worldToView", "extent", "verticalFovRadians", "revision", "rasterDraws", "triangles")
        require(all(all(entry[key] == initial[key] for key in fields) and not entry["graph"]
                    for entry in self.records if entry["event"] == "window-publication"),
                "profiler changed the scene, enabled graph capture or moved the camera")
        start = len(self.records)
        self.window.drag((570, 310), (790, 170))
        self.wait("camera drag over compact", lambda: self.event("window-publication", start,
                  lambda e: e["worldToView"] != initial["worldToView"]))
        self.click("Profiler")
        start = len(self.records)
        previous = next(e for e in reversed(self.records) if e["event"] == "window-publication")
        self.check_pixels("hidden", previous)
        self.window.wheel(790, 170)
        self.wait("wheel over hidden panel", lambda: self.event("window-publication", start,
                  lambda e: e["worldToView"] != previous["worldToView"]))
        self.finish()
        rows = [e for e in self.records if e["event"] == "window-profile"]
        require(any(row["profileDeliveryCalls"] for row in rows) and all(
            row["profileDeliveryCalls"] == row["pollCalls"]
            and row["profileDeliveryNs"] <= row["pollNs"] for row in rows),
            "profile delivery must be measured inside poll")
        require(len(rows) == stopped["history"] and all(
            row["configuration"] == held["version"] and row["scopes"] and row["counters"]
            and row["sceneTimed"] and row["outputTimed"] and not row["pending"] for row in rows),
            "recording version, CPU samples or settled graphs did not match the request")


    def finish(self):
        self.window.close()
        require(self.process.wait(timeout=10) == 0, "Viewer failed to shut down")
        self.collect()
        require(self.records[-1] == {"event": "complete", "status": "passed"},
                "missing successful Viewer shutdown")


def verify_interactive_work(records, delivered):
    frames = {frame["sequence"]: frame for frame in records if frame["event"] == "window-publication"}
    original = min(frame["revision"] for frame in frames.values())
    amber_revisions = set()
    for item in delivered:
        frame = frames[item["sequence"]]
        revision = frame["revision"]
        # The driver changes only Amber X, then enables rotation around the new center.
        phase = frame["animationPhaseSeconds"]
        verify_pose(item, phase, (5, 1.51, -0.15) if revision != original else None)
        if item["inspection"] == "Detailed" and item["capacity"] == len(FIXED):
            sections = {c["sectionIndex"] for c in item["checks"] if c["instanceSlot"] == AMBER}
            require(sections == set(range(len(INSTANCES[AMBER][1]))), "missing Amber consumption")
            if phase == 0:
                amber_revisions.add(revision)
    if delivered and delivered[0]["inspection"] == "Detailed" and delivered[0]["capacity"] == len(FIXED):
        require({original, original + 1} <= amber_revisions,
                "missing full-capacity Amber observations before and after the edit")


def verify_once(records, over_limit):
    jobs = [r for r in records if r["event"] == "work-once"]
    require(len(jobs) == 1, "missing or repeated one-shot job")
    job = jobs[0]
    rows = {r["sequence"]: r for r in records if r["event"] == "submission-evidence"}
    work = {r["sequence"]: r for r in records if r["event"] == "geometry-work"}
    target = rows[2]
    require(job["run"] == target["run"] and job["operation"] == target["operation"] and
            job["requiredBytes"] == 3248 and job["capacity"] == 25 and job["reader"] == 1 and
            job["released"] and job["complete"] == (not over_limit), "wrong one-shot target")
    require(all(seq in work for seq in (1, 2, 3)), "missing original business observation")
    if over_limit:
        require(job["decision"] == "over-limit" and job["submission"] is None and
                job["point"] is None and job["list"] is None, "rejected request was bound")
        return None
    require(job["decision"] == "granted" and job["point"] == target["primary"]["point"] and
            job["submission"] == target["primary"]["submission"] and
            job["list"] == work[2]["list"] and work[2]["effectiveCount"] == 25, "wrong one-shot delivery")
    return 2


def verify_submission_evidence(records):
    def by_sequence(name, key="sequence"):
        items = [r for r in records if r["event"] == name]
        rows = {r[key]: r for r in items}
        require(len(rows) == len(items), f"duplicate {name}")
        return rows

    publications = by_sequence("window-publication")
    outputs = by_sequence("window-output", "sceneSubmissionSequence")
    skips = by_sequence("window-no-output", "sceneSubmissionSequence")
    work = by_sequence("geometry-work")
    profiles = by_sequence("window-profile")
    evidence = by_sequence("submission-evidence")
    settled = [r for r in records if r["event"] == "submission-settlement"]
    require(len(settled) == 1 and settled[0]["rejected"] == settled[0]["pending"] == 0
            and settled[0]["run"] > 0,
            "rejected or missing submission evidence")
    require(evidence and publications.keys() == evidence.keys() == outputs.keys() | skips.keys()
            and not outputs.keys() & skips.keys(), "missing or unrelated output")
    identities = set()

    def unique(value):
        require(value > 0 and value not in identities, "missing or reused execution identity")
        identities.add(value)

    for sequence, row in evidence.items():
        source = publications[sequence]
        require(row["run"] == settled[0]["run"] and row["queue"] == "graphics" and
                all(row[k] == source[k] for k in ("scene", "revision", "colorRevision")) and
                row["primary"]["point"] == source["point"], "wrong publication")
        unique(row["operation"])
        target = row["output"]
        if sequence in outputs:
            actual = outputs[sequence]
            require(target and row["acquire"] == "acquired" and
                    row["presentation"] == actual["status"] and
                    actual["sceneSubmissionPoint"] == source["point"] and
                    actual["colorRevision"] == source["colorRevision"] and
                    target["point"] == actual["outputSubmissionPoint"], "wrong output")
        else:
            require(target is None and row["presentation"] == "no-output" and
                    row["acquire"] == skips[sequence]["acquireSkip"], "borrowed output")

        expected = {"Submitted": "available", "None": "not-selected",
                    "BudgetFull": "budget-full"}[source["geometryWorkStatus"]]
        require(row["work"] == expected, "wrong Work status")
        if expected == "available":
            result = work[sequence]
            require(result["point"] == source["point"] and
                    (row["requested"], row["effective"]) ==
                    (result["requestedCount"], result["effectiveCount"]), "wrong Work result")
        else:
            require(sequence not in work and row["requested"] is None and row["effective"] is None,
                    "invented Work counts")
        profile = profiles.get(sequence)
        for graph, role in ((row["primary"], "scene"), (target, "output")):
            if graph is None:
                continue
            unique(graph["graph"])
            unique(graph["submission"])
            timed = graph["timing"] == "available"
            require(graph["timing"] in ("not-selected", "budget-full", "available", "failed") and
                    (graph["ns"] is not None) == timed, "invalid timing settlement")
            if profile:
                require(profile["run"] == row["run"] and profile["operation"] == row["operation"]
                        and profile[role + "Graph"] == graph["graph"] and
                        profile[role + "Point"] == graph["point"] and profile[role + "Timed"] == timed,
                        "graph differs from profiler history")
                if role == "scene":
                    require(profile["sceneSubmission"] == graph["submission"] and
                            (not timed or profile["sceneNs"] == graph["ns"]), "wrong scene timing")
            elif not profiles:
                require(graph["timing"] == "not-selected", "invented timing without profiling")

    verify_history(settled[0]["history"], evidence, profiles, work)


def verify_history(history, evidence, profiles, work):
    # Reconstruct retention from the independent stream, never from delivery order.
    ordered = sorted(evidence.values(), key=lambda row: row["operation"])
    retained = ordered[-64:]
    rows = history["rows"]
    require([row["evidence"] for row in rows] == retained,
            "history lost, reordered or changed a settled submission")
    require(history["peakRecords"] == len(retained) and
            history["evicted"] == len(ordered) - len(retained) and
            history["evictedThrough"] == (ordered[-65]["operation"] if len(ordered) > 64 else 0) and
            history["rejected"] == history["profileGaps"] == 0 and
            history["position"] >= len(ordered) + history["evicted"] and
            0 < history["summaryReservation"] <= 65536 and history["payloadReservation"] == 8192,
            "invalid history coverage or reservation")

    detailed = {seq: result for seq, result in work.items() if result["inspection"] == "Detailed"}
    prefixes = [row["sequence"] for row in ordered
                if row["sequence"] in detailed and 0 < row["effective"] <= 64]
    payload_bytes = 0
    positions = []
    for item in rows:
        sequence = item["evidence"]["sequence"]
        profile = item["profile"]
        require((profile is not None) == (sequence in profiles), "incorrect profile coverage")
        if profile is not None:
            require(not profile["recovered"] and profile["generation"] > 0 and profile["position"] > 0,
                    "missing profile source revision")
            positions.append((profile["generation"], profile["position"]))
        state, prefix = "absent", None
        if sequence in detailed:
            result = detailed[sequence]
            count = result["effectiveCount"]
            if count > 64:
                state = "too-large"
            elif count and sequence not in prefixes[-8:]:
                state = "expired"
            else:
                state, prefix = "available", result["list"][:count]
                payload_bytes += count * 16
        require(item["payload"] == state and item["list"] == prefix, "incorrect Work prefix")
    require(positions == sorted(set(positions)), "reused or reversed profile position")
    require(history["payloadBytes"] == payload_bytes <= history["peakPayloadBytes"]
            <= history["payloadReservation"] and
            history["payloadEvicted"] == len(prefixes) - sum(
                bool(item["list"]) for item in rows) and
            history["payloadRejected"] == sum(r["effectiveCount"] > 64 for r in detailed.values()),
            "incorrect Work payload accounting")


def run(args):
    viewer = args.viewer.resolve()
    output = args.output.resolve()
    output.mkdir(parents=True, exist_ok=False)
    env = validation_environment(args.backend, strict=True)
    command = [str(viewer), "--backend", args.backend, "--window-diagnostics"]
    command.extend(work_options(args))
    if args.capture_submissions:
        command.append("--capture-submissions")
    if args.capture_work_once:
        command.extend(("--capture-work-once", "2"))
    if args.window_fps is not None:
        command.extend(("--window-fps", args.window_fps))
    if args.vsync is not None:
        command.extend(("--vsync", args.vsync))
    if args.courtyard or args.profiler_graphs or args.profiler_measure or args.profiler_start:
        command.extend(("--animation-time", "0"))
        if args.profiler_graphs:
            command.extend(("--profile-window", "all"))
    else:
        command.append("--raster-fixture")
    if args.adapter:
        command.extend(["--adapter", args.adapter])
    path = output / "native.log"
    with tempfile.TemporaryDirectory(prefix="origo-viewer-window-") as cwd:
        with path.open("wb") as log, path.open("rb") as reader:
            child = subprocess.Popen(command, cwd=cwd, env=env, stdout=log, stderr=subprocess.STDOUT)
            driver = Driver(child, reader, args.window_pixels)
            try:
                if args.profiler_start:
                    driver.check_measurement_start(args.backend)
                elif args.profiler_measure:
                    driver.check_measurement(args.backend, Path(cwd), output, args.window_fps, args.vsync)
                elif args.profiler_graphs:
                    driver.check_profile_graphs(args.backend)
                elif args.profiler:
                    driver.check_profiler(args.backend)
                else:
                    driver.drive(args.backend, args.courtyard, args.geometry_work, args.capture_work_once)
                if args.adapter:
                    verify_device(driver.event("device"), args.backend, args.adapter)
                verify_conditions(driver.records, args.window_fps, vsync=args.vsync)
                once = None
                if args.capture_work_once:
                    once = verify_once(driver.records, args.work_budget == 96)
                else:
                    require(not any(r["event"] == "work-once" for r in driver.records),
                            "unrequested one-shot observation")
                delivered = verify_work(driver.records, args.geometry_work, detailed_sequence=once)
                if args.capture_submissions:
                    verify_submission_evidence(driver.records)
                else:
                    require(not any(r["event"] in ("submission-evidence", "submission-settlement")
                                    for r in driver.records), "unexpected submission capture")
                if args.courtyard:
                    verify_interactive_work(driver.records, delivered)
            finally:
                if child.poll() is None:
                    try:
                        if driver.window.find():
                            driver.window.close()
                        child.wait(timeout=6)
                    except (OSError, subprocess.TimeoutExpired):
                        child.kill()
                        child.wait()
    text = path.read_text(encoding="utf-8", errors="replace")
    validation = validation_evidence(text, args.backend, strict=True)
    manifest = {"backend": args.backend, "validation": validation, "windowPixels": driver.samples,
                "sha256": artifact_hashes(viewer, overlay=True,
                                          detailed=args.capture_work_once or (args.geometry_work or "").startswith("detailed:")),
                "records": [record for record in driver.records if record["event"] != "control"]}
    (output / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    checks = ("courtyard lighting, animation, selection, and GPU readback" if args.courtyard else
              "camera, edits, GPU readback, graph pairing, resize and restore")
    if args.profiler:
        checks = "profiler display, recording, selection, camera routing and settlement"
    if args.profiler_graphs:
        checks = "graph navigation, one-shot recording, pass tracking and timing selection"
    if args.profiler_measure:
        checks = "interactive measurement, hidden collection, ranked lookup and export"
    if args.profiler_start:
        checks = "measurement start with and without an early pointer wake"
    print(f"{args.backend}: {checks} passed"
          + (" with window pixel checks" if args.window_pixels else ""))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--viewer", required=True, type=Path)
    parser.add_argument("--backend", required=True, choices=("vulkan", "d3d12"))
    parser.add_argument("--output", required=True, type=Path, help="new evidence directory")
    parser.add_argument("--adapter", help="Vulkan UUID or D3D12 LUID")
    parser.add_argument("--capture-work-once", action="store_true",
                        help="check one Detailed attempt between two Statistics publications")
    parser.add_argument("--capture-submissions", action="store_true",
                        help="check submission identities against native window diagnostics")
    parser.add_argument("--window-pixels", action="store_true", help="verify pixels captured from the window")
    parser.add_argument("--window-fps", help="Viewer frame limit in Hz or uncapped")
    parser.add_argument("--vsync", choices=("on", "off"))
    add_work_options(parser)
    scenario = parser.add_mutually_exclusive_group()
    scenario.add_argument("--courtyard", action="store_true", help="verify the default First World courtyard")
    scenario.add_argument("--profiler", action="store_true", help="exercise the profiler on the raster fixture")
    scenario.add_argument("--profiler-graphs", action="store_true",
                          help="exercise linked graph inspection on the detailed courtyard")
    scenario.add_argument("--profiler-measure", action="store_true",
                          help="exercise the Viewer measurement window and verify its frozen reports")
    scenario.add_argument("--profiler-start", action="store_true",
                          help=f"check the first measured operation at {START_TEST_HZ} Hz with a short deadline")
    args = parser.parse_args()
    if args.capture_work_once and (not args.capture_submissions or not args.courtyard
                                   or args.geometry_work != "auto" or args.work_budget not in (None, 96)):
        parser.error("one-shot check requires --capture-submissions --courtyard --geometry-work auto "
                     "and either default budget or --work-budget 96")
    if args.profiler_start:
        if (args.window_fps not in (None, str(START_TEST_HZ)) or args.window_pixels
                or args.geometry_work is not None or args.work_budget is not None):
            parser.error(f"--profiler-start uses {START_TEST_HZ} Hz, default workload and diagnostic events")
        args.window_fps = str(START_TEST_HZ)
    if args.profiler_graphs or args.profiler_measure:
        if args.geometry_work not in (None, "detailed:8") or args.window_pixels or args.work_budget is not None:
            parser.error("courtyard profiler checks use detailed:8, default budgets and diagnostic events")
        args.geometry_work = "detailed:8"
    try:
        run(args)
    except (OSError, ValueError, KeyError, subprocess.TimeoutExpired) as error:
        print(f"Viewer window check failed: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
