"""Check fixed courtyard receipts. This reader never starts an application."""

import argparse
import json
import math
from pathlib import Path

from courtyard_reference import FIXED, INSTANCES, SECTIONS, SHOTS
from run_courtyard_capture import (
    ACCESS_READ_WRITE, COURTYARD_GEOMETRY_BYTES, EXTENT, INDIRECT_BYTES, ITEM_BYTES,
    STRUCTURED_BUFFER_UAV, WORK_HEADER_BYTES, outstanding_limit, read_commands, uint, verify_geometry,
    verify_view, verify_work_graph,
)
from viewer_test_support import PREFIX, require, validation_evidence, verify_device, verify_work
from tools.window_checks import read_releases


SECTION_SIZES = [SECTIONS[INSTANCES[key["instanceSlot"]][0]][key["sectionIndex"]][1] for key in FIXED]
MAPS = len(SECTION_SIZES)
INITIAL_UPLOADS = [len(INSTANCES), len(SECTIONS), 8, MAPS]
INITIAL_REVISION = sum(INITIAL_UPLOADS[:3])  # One creation per instance, geometry and material.
INITIAL_BYTES = 2512
TRIANGLES = sum(SECTION_SIZES)
GROUP_SIZE = 16
# An allocation bound, independent of which sections actually survived culling.
GROUP_CAPACITY = sum((size + GROUP_SIZE - 1) // GROUP_SIZE for size in SECTION_SIZES)
FULLSCREEN = dict(firstVertex=0, vertexCount=3, firstInstance=0, instanceCount=1)
RECT = dict(x=0, y=0, width=EXTENT[0], height=EXTENT[1])
# RenderGraph usages in the Viewer command schema.
COLOR, SAMPLE, STORAGE_READ, STORAGE_WRITE = 0, 2, 3, 5
COPY_SOURCE, COPY_DESTINATION, HOST_READ, INDIRECT = 6, 7, 8, 10
COMPUTE_PASS, COPY_PASS = 1, 2
COMPUTE_STAGE = 1 << 5
IMPORTED = 1
SCATTER_INPUT = "Scene scatter input"
SAMPLED_TEXTURE, RAW_BUFFER_SRV, STRUCTURED_BUFFER_SRV = 0, 1, 2
WORD_BYTES = 4
GROUP_BYTES = 4 * WORD_BYTES
UNIFORM = 4
# These window visits use the default Statistics budget (ViewerWork.h, kViewerWorkGroups).
WORK_SLOTS = outstanding_limit(argparse.Namespace(geometry_work="auto", work_budget=None))


def single(items, description):
    values = list(items)
    require(len(values) == 1, f"expected one {description}, found {len(values)}")
    return values[0]


def records(text):
    return [json.loads(line[len(PREFIX):]) for line in text.splitlines() if line.startswith(PREFIX)]


def number(value, expected):
    return uint(value, 64) and value == expected


def close(values, expected):
    return len(values) == len(expected) and all(
        type(x) in (float, int) and math.isclose(x, y, abs_tol=1e-5) for x, y in zip(values, expected))


def camera(delta=(0, 0), panel=False, reverse=False):
    """Independent right-handed courtyard view in column-major order."""
    yaw, pitch, distance = (-0.95, 0.68, 18.5) if reverse else (0.35, 0.53, 17)
    yaw -= delta[0] * 0.006
    pitch += delta[1] * 0.006
    x = -4 if panel else 0
    y = 0.6
    c, s = math.cos(yaw), math.sin(yaw)
    u, v = math.cos(pitch), math.sin(pitch)
    return (c, -s*v, s*u, 0, 0, u, v, 0, -s, -c*v, c*u, 0,
            -x*c, x*s*v-y*u, -distance-x*s*u-y*v, 1)


class Graph:
    def __init__(self, graph, point):
        require(number(graph["point"], point), "wrong graph submission")
        self.commands = read_commands(graph)
        self.passes = graph["passes"]
        self.resources = graph["resources"]
        self.exports = graph["exports"]

    def stage(self, name):
        return single((p for p in self.passes if p["name"] == name), name)

    def access(self, accesses, name):
        resource = single((i for i, r in enumerate(self.resources) if r["name"] == name), name)
        return single(((i, a) for i, a in enumerate(accesses) if number(a["resource"], resource)),
                      f"{name} access")

    def write(self, stage, name, command=None, usage=COLOR, mode=1):
        index, access = self.access(stage["accesses"], name)
        require(number(access["mode"], mode) and number(access["usage"], usage)
                and uint(access["outputVersion"], 64) and access["outputVersion"] > 0,
                f"wrong {name} write")
        if usage in (STORAGE_WRITE, COPY_DESTINATION):
            # Each of these buffers has a single initialization and at most one update.
            initial = int(mode == ACCESS_READ_WRITE)
            require(number(access["inputVersion"], initial) and access["outputVersion"] == initial + 1
                    and (initial or access["sources"] == []), f"wrong {name} write version")
        if command is not None:
            require(command["pass"] == stage["index"] and command["accesses"][0] == index,
                    f"wrong recorded {name} attachment")
        return dict(producer=stage["index"], version=access["outputVersion"])

    def read(self, accesses, name, source, usage=SAMPLE, mode=0):
        index, access = self.access(accesses, name)
        require(number(access["mode"], mode) and number(access["usage"], usage)
                and ("outputVersion" in access) == (mode == ACCESS_READ_WRITE)
                and number(access["inputVersion"], source["version"])
                and access["sources"] == [source]
                and all(uint(v, 64) for v in access["sources"][0].values()),
                f"wrong {name} source")
        return index

    def direct(self):
        geometry = self.stage("Geometry Pass")
        draws = [c for c in self.commands if c["kind"] != "dispatch"]
        require(len(draws) == MAPS and all(c["kind"] == "draw" and c["draw"]["instanceCount"] == 1
                                           for c in draws)
                and sum(c["draw"]["vertexCount"] for c in draws) == 3 * TRIANGLES,
                "wrong Direct commands")
        for draw in draws:
            self.write(geometry, "Scene Color", draw)
        return self.write(geometry, "Scene Color")

    def table_dispatch(self, stage, label, slots):
        command = self.dispatch(stage, label)
        accesses = stage["accesses"]
        require(number(stage["kind"], COMPUTE_PASS) and len(accesses) == len(slots)
                and all(number(a["stages"], COMPUTE_STAGE)
                        and number(self.resources[a["resource"]]["origin"], IMPORTED) for a in accesses)
                and command["accesses"] == slots and command["groups"][1:] == [1, 1],
                f"wrong table dispatch in {stage['name']}")
        return command

    def tables(self, first, changed, previous_write, readers, scatter_base):
        # Pass indices identify nodes. The two arrays project execution order.
        order = {stage["index"]: i for i, stage in enumerate(self.passes)}
        command_order = [order[c["pass"]] for c in self.commands]
        require(command_order == sorted(command_order), "command order differs from pass order")
        sources = {}
        require(sum(r["name"] == SCATTER_INPUT for r in self.resources) == int(first or changed),
                "unexpected scatter input")
        # The initial upload writes one batch per table in order. Later edits
        # only write the first table, starting from the reused slot's revision.
        for batch, name in enumerate(("instances", "geometries", "materials", "material maps"), 1):
            edited = changed and name == "instances"
            source = dict(importedRevision=previous_write if name == "instances" else 1, version=0)
            clear = f"Clear scene table ({name})"
            scatter = f"Scatter scene table ({name})"
            require(sum(p["name"] == clear for p in self.passes) == int(first)
                    and sum(p["name"] == scatter for p in self.passes) == int(first or edited),
                    f"unexpected update to {name}")
            if first:
                stage = self.stage(clear)
                source = self.write(stage, name, usage=STORAGE_WRITE)
                target, _ = self.access(stage["accesses"], name)
                self.table_dispatch(stage, "Clear scene table", [target])
            if first or edited:
                stage = self.stage(scatter)
                if first:
                    require(order[source["producer"]] < order[stage["index"]], f"late clear of {name}")
                updates = self.read(stage["accesses"], SCATTER_INPUT,
                                    dict(importedRevision=scatter_base + batch, version=0), STORAGE_READ)
                index = self.read(stage["accesses"], name, source, STORAGE_WRITE, ACCESS_READ_WRITE)
                command = self.table_dispatch(stage, "Scatter scene table", [updates, index])
                require(command["groups"] == [1, 1, 1]
                        and number(stage["accesses"][index]["outputVersion"], source["version"] + 1),
                        f"wrong {name} scatter")
                source = dict(producer=stage["index"], version=source["version"] + 1)
            self.read(self.exports, name, source, STORAGE_READ)
            sources[name] = source
        for name in readers:
            stage = self.stage(name)
            require(all(order[s["producer"]] < order[stage["index"]] for s in sources.values()
                        if "producer" in s), f"table update after {name}")
            accesses = stage["accesses"]
            slots = {self.read(accesses, key, source, STORAGE_READ) for key, source in sources.items()}
            # The view buffer is a separate import. Its revision does not identify a camera pose.
            slots.add(self.read(accesses, "Scene View", dict(importedRevision=1, version=0), UNIFORM))
            commands = [c for c in self.commands if c["pass"] == stage["index"]]
            require(commands and all(slots <= set(c["accesses"]) for c in commands),
                    f"missing table or view access in {name}")

    def dispatch(self, stage, label=None):
        command = single((c for c in self.commands if c["pass"] == stage["index"]), stage["name"])
        require(command["kind"] == "dispatch" and command["name"] == (label or stage["name"])
                and all(command["groups"]), "missing compute work")
        return command

    def binding(self, stage, command, name, role, kind, size=WORK_HEADER_BYTES, stride=WORK_HEADER_BYTES):
        index, _ = self.access(stage["accesses"], name)
        view = command.get("inputs", {}).get("views", {}).get(role)
        require(command["pass"] == stage["index"] and command["accesses"].count(index) == 1
                and isinstance(view, dict) and number(view.get("access"), index)
                and number(view.get("kind"), kind) and number(view.get("offsetBytes"), 0)
                and number(view.get("sizeBytes"), size) and number(view.get("strideBytes"), stride),
                f"wrong {role} binding in {stage['name']}")

    def update(self, clear, update, name):
        initial = self.write(clear, name, usage=STORAGE_WRITE)
        self.read(update["accesses"], name, initial, STORAGE_WRITE, mode=ACCESS_READ_WRITE)
        # Clear compact work has no recorded views. Append only projects counts.
        for stage in (clear, update):
            index, _ = self.access(stage["accesses"], name)
            require(self.dispatch(stage)["accesses"].count(index) == 1, f"missing {name} write")
        return self.write(update, name, usage=STORAGE_WRITE, mode=ACCESS_READ_WRITE)

    def buffer(self, stage, command, role, name, source, size=WORK_HEADER_BYTES, stride=WORK_HEADER_BYTES):
        self.read(stage["accesses"], name, source, STORAGE_READ)
        self.binding(stage, command, name, role, STRUCTURED_BUFFER_SRV, size, stride)

    def readbacks(self, copies):
        expected = {name + " readback" for name in copies}
        require({r["name"] for r in self.resources if r["name"].endswith(" readback")} == expected
                and sum(e["usage"] == HOST_READ for e in self.exports) == len(copies),
                "unexpected or missing readbacks")
        order = {p["index"]: i for i, p in enumerate(self.passes)}
        for name, source in copies.items():
            stage = self.stage("Copy " + name.lower())
            target = name + " readback"
            accesses = stage["accesses"]
            require(number(stage["kind"], COPY_PASS) and len(accesses) == 2
                    and order[source["producer"]] < order[stage["index"]]
                    and all(number(a["stages"], 0) for a in accesses)
                    and not any(c["pass"] == stage["index"] for c in self.commands),
                    f"invalid {target} copy")
            self.read(accesses, name, source, COPY_SOURCE)
            written = self.write(stage, target, usage=COPY_DESTINATION)
            index = self.read(self.exports, target, written, HOST_READ)
            exported = self.exports[index]
            require(number(exported["stages"], 0)
                    and number(self.resources[exported["resource"]]["origin"], IMPORTED),
                    f"invalid {target} host export")

    def mesh(self, capacity, observed):
        clear, append, bucket = (self.stage(n) for n in ("Clear compact work", "Append work", "Finalize work"))
        first, update, last = (self.dispatch(p) for p in (clear, append, bucket))
        require(self.commands.index(first) < self.commands.index(update) < self.commands.index(last)
                and update["inputs"]["uint32"] == dict(capacity=capacity, frustumCulling=1)
                and last["inputs"]["uint32"] == dict(capacity=capacity), "wrong compact generator")
        items = self.update(clear, append, "Compact work")
        counts = self.update(clear, append, "Work counts")
        diagnostics = self.update(clear, append, "Work diagnostics")
        self.binding(append, update, "Work counts", "counts", STRUCTURED_BUFFER_UAV)
        self.buffer(bucket, last, "counts", "Work counts", counts)
        work = self.write(bucket, "Work bucket", usage=STORAGE_WRITE)
        self.binding(bucket, last, "Work bucket", "bucket", STRUCTURED_BUFFER_UAV)
        copies = {"Work counts": counts, "Work bucket": work, "Work diagnostics": diagnostics} if observed else {}
        self.readbacks(copies)

        visibility, resolve = self.stage("Mesh visibility"), self.stage("Resolve visibility")
        draws = [c for c in self.commands if c["kind"] != "dispatch"]
        require(self.passes.index(visibility) < self.passes.index(resolve), "out-of-order resolve")
        if not capacity:
            require(not draws and not any(p["name"] in ("Clear mesh groups", "Expand mesh groups",
                                                        "Finalize mesh draw") for p in self.passes)
                    and len(resolve["accesses"]) == 1, "unexpected work on empty Mesh")
            self.write(visibility, "Visibility")
            return self.write(resolve, "Scene Color")

        require([c["kind"] for c in draws] == ["mesh-indirect", "draw"]
                and draws[1]["draw"] == FULLSCREEN, "expected one indirect draw then resolve")
        indirect, fullscreen = draws
        finalize = self.stage("Finalize mesh draw")
        reset, expand = self.stage("Clear mesh groups"), self.stage("Expand mesh groups")
        init, generate, dispatch = (self.dispatch(p) for p in (reset, expand, finalize))
        order = self.commands.index
        require(dispatch["groups"] == [1, 1, 1] and order(last) < order(generate)
                and order(init) < order(generate) < order(dispatch) < order(indirect)
                and self.passes.index(finalize) < self.passes.index(visibility), "wrong finalize")
        groups = self.update(reset, expand, "Mesh groups")
        counter = self.update(reset, expand, "Mesh group counter")
        group_bytes = GROUP_CAPACITY * GROUP_BYTES
        for stage, command in ((reset, init), (expand, generate)):
            self.binding(stage, command, "Mesh groups", "groups", STRUCTURED_BUFFER_UAV, group_bytes, GROUP_BYTES)
            self.binding(stage, command, "Mesh group counter", "counter", STRUCTURED_BUFFER_UAV)
        header = self.write(finalize, "Mesh draw header", usage=STORAGE_WRITE)
        self.binding(finalize, dispatch, "Mesh draw header", "header", STRUCTURED_BUFFER_UAV)
        self.buffer(finalize, dispatch, "counter", "Mesh group counter", counter)
        self.buffer(finalize, dispatch, "counts", "Work counts", counts)
        limit = init["inputs"]["uint32"]["groupCapacity"]
        require(number(limit, GROUP_CAPACITY), "invalid group capacity")
        for stage, command in ((expand, generate), (finalize, dispatch),
                               (visibility, indirect), (resolve, fullscreen)):
            constants = command["inputs"]["uint32"]
            require(number(constants["capacity"], capacity) and number(constants["groupCapacity"], limit),
                    "recorded program capacity mismatch")
            self.buffer(stage, command, "bucket", "Work bucket", work)
            if stage is not finalize:
                self.buffer(stage, command, "items", "Compact work", items, capacity * ITEM_BYTES, ITEM_BYTES)
                _, geometry = self.access(stage["accesses"], "Scene geometry")
                require(number(geometry["usage"], STORAGE_READ) and number(geometry["mode"], 0),
                        "invalid geometry read")
                self.binding(stage, command, "Scene geometry", "geometryData", RAW_BUFFER_SRV,
                             COURTYARD_GEOMETRY_BYTES, 0)
            if stage is visibility or stage is resolve:
                self.buffer(stage, command, "groups", "Mesh groups", groups, group_bytes, GROUP_BYTES)
                self.buffer(stage, command, "header", "Mesh draw header", header)
        arguments = self.write(finalize, "Mesh arguments", usage=STORAGE_WRITE)
        self.binding(finalize, dispatch, "Mesh arguments", "arguments", STRUCTURED_BUFFER_UAV,
                     INDIRECT_BYTES, WORD_BYTES)
        argument = self.read(visibility["accesses"], "Mesh arguments", arguments, INDIRECT)
        draw = indirect["meshDraw"]
        require(draw["argumentAccess"] == argument and draw["offsetBytes"] == 0
                and draw["viewport"] == draw["scissor"] == RECT, "wrong Mesh draw")
        attachment = self.write(visibility, "Visibility", indirect)
        self.read(resolve["accesses"], "Visibility", attachment)
        self.binding(resolve, fullscreen, "Visibility", "visibility", SAMPLED_TEXTURE, 0, 0)
        return self.write(resolve, "Scene Color", fullscreen)

    def composite(self, revision, target):
        stage = self.stage("Composite scene color")
        command = single(self.commands, "composite command")
        sampled = self.read(stage["accesses"], "Scene Color", dict(version=0, importedRevision=revision))
        require(command["kind"] == "draw" and command["draw"] == FULLSCREEN
                and sampled in command["accesses"], "missing composite sample")
        self.write(stage, target, command)


def check_drawing(frame, producer, capacity, window):
    lit = producer == "direct"
    require(frame["directionalLight"] is lit and ("light" in frame) == lit, "wrong lighting")
    if producer == "mesh":
        details = frame["mesh"]
        require(frame["sceneProducer"] == "mesh" and number(frame["directDraws"], 0)
                and number(frame["directTriangles"], 0) and number(details["capacity"], capacity)
                and details["frustumCulling"] is True and details["mayTruncate"] is (capacity < MAPS)
                and number(details["indirectDraws"], int(capacity > 0))
                and details["groups"] is None and details["triangles"] is None
                and not {"draws", "rasterDraws", "triangles"}.intersection(frame),
                "wrong or ambiguous Mesh receipt")
    else:
        require(number(frame["rasterDraws" if window else "draws"], MAPS)
                and number(frame["triangles"], TRIANGLES)
                and not {"mesh", "sceneProducer", "directDraws", "directTriangles"}.intersection(frame),
                "wrong Direct receipt")


def check_scene(frame, graph, point, producer, capacity, window, previous_write=1, *, scatter_base=0):
    check_drawing(frame, producer, capacity, window)
    scene = Graph(graph, point)
    require(graph["shaderInputs"] == "available", "missing recorded shader inputs")
    observed = frame["geometryWorkStatus"] == "Submitted"
    readers = []
    if producer == "mesh" or observed:
        readers.append("Append work")
    if producer == "mesh":
        color = scene.mesh(capacity, observed)
        if capacity:
            readers.extend(("Expand mesh groups", "Finalize mesh draw", "Mesh visibility", "Resolve visibility"))
    else:
        inspection = "Statistics" if frame["geometryWorkStatus"] != "None" else None
        verify_work_graph(graph, frame["geometryWorkStatus"], inspection, capacity)
        color = scene.direct()
        readers.append("Geometry Pass")
    first = frame["sequence" if window else "sceneSubmissionSequence"] == 1
    scene.tables(first, frame["uploads" if window else "tableUploads"][0] != 0, previous_write, readers,
                 scatter_base)
    scene.read(scene.exports, "Scene Color", color)
    return color["producer"]


def check_work_slots(rows):
    """Track the host's undelivered requests in event order, independently of GPU completion."""
    pending = set()
    at_last_publication = 0
    for row in rows:
        event = row["event"]
        if event == "window-publication":
            if row["geometryWorkStatus"] == "Submitted":
                require(uint(row["sequence"], 64) and row["sequence"] not in pending and len(pending) < WORK_SLOTS,
                        "no free work slot")
                pending.add(row["sequence"])
            at_last_publication = len(pending)
        elif event == "geometry-work":
            require(uint(row["sequence"], 64) and row["sequence"] in pending, "unexpected work delivery")
            pending.remove(row["sequence"])
        elif event == "work-settlement":
            # Close can poll while retrying presentation. Its unlogged entry
            # follows the last publication but can precede the final output.
            require(uint(row["pendingAtClose"], 64) and row["pendingAtClose"] <= at_last_publication
                    and not pending and number(row["pending"], 0), "invalid work settlement count")
    require(not pending, "undelivered work")


def check_frames(rows, window, producer, capacity=MAPS, work=None, shot="overview"):
    outputs = ("window-output", "window-no-output")
    events = ("window-publication", *outputs) if window else ("courtyard-capture",)
    frames = []
    previous = 0
    generation = 0
    pending = None
    presented = 0
    for row in rows:
        event = row["event"]
        if event not in events:
            require(event not in (*outputs, "window-publication", "courtyard-capture",
                                  "window-presentation-error"), "wrong host or failed presentation")
            continue
        if event not in outputs:
            require(pending is None, "unsettled publication")
            point = row["point" if window else "sceneSubmissionPoint"]
            sequence = row["sequence" if window else "sceneSubmissionSequence"]
            revision = row["revision" if window else "sceneRevision"]
            color = row["colorRevision"]
            # Window slots have independent color revisions. Only the serial
            # offscreen pair guarantees reuse of the same texture.
            require(number(sequence, len(frames) + 1) and uint(point, 64) and point > previous
                    and all(uint(i, 64) and i for i in (row["scene"], revision, color))
                    and (not frames or (row["scene"], revision) == (frames[0]["scene"], frames[0]["revision"]))
                    and (window or not frames or color > frames[-1]["color"]), "stale or reordered publication")
            require(row["geometryWorkStatus"] in (("Submitted", "BudgetFull") if work else ("None",)),
                    "wrong observation status")
            graph = row["graphSnapshot" if window else "sceneGraph"]
            verify_view(row, shot)
            verify_geometry(row, not frames)
            pose_changes = int(shot != "overview") + int(shot == "reverse-edited")
            require(revision == INITIAL_REVISION + pose_changes
                    and close(row["worldToView"], camera(reverse=shot != "overview"))
                    and row["uploads" if window else "tableUploads"] == ([0] * 4 if frames else INITIAL_UPLOADS)
                    and number(row["bytes" if window else "tableBytes"], 0 if frames else INITIAL_BYTES),
                    "wrong fixed camera, edit revision or repeat traffic")
            source = check_scene(row, graph, point, producer, capacity, window)
            pending = dict(scene=row["scene"], revision=revision, sequence=sequence, point=point,
                           color=color, producerPass=source, observation=row["geometryWorkStatus"])
            if producer == "mesh":
                pending["mesh"] = row["mesh"]
            frames.append(pending)
            previous = point
            if window:
                require(row["graph"] is True and row["animationPlaying"] is False, "not a fixed view")
                continue
            require(row["repeat"] is (sequence == 2), "incorrect capture repeat")
        skip = event == "window-no-output"
        require(pending is not None and number(row["scene"], pending["scene"])
                and number(row["revision" if skip else "sceneRevision"], pending["revision"])
                and number(row["sceneSubmissionSequence"], pending["sequence"])
                and number(row["sceneSubmissionPoint"], pending["point"])
                and number(row["colorRevision"], pending["color"]), "wrong output owner")
        if skip:
            require(row["acquireSkip"] in ("not-ready", "timeout", "out-of-date")
                    and not {"outputSubmissionPoint", "graphSnapshot", "status"}.intersection(row),
                    "invented skipped output")
            pending.update(output=None, skip=row["acquireSkip"])
        else:
            output = row["outputSubmissionPoint"]
            require(uint(output, 64) and output > previous, "stale output submission")
            graph = Graph(row["graphSnapshot" if window else "outputGraph"], output)
            graph.composite(pending["color"], "Swapchain" if window else "Offscreen output")
            previous = output
            pending.update(output=output)
            if window:
                require(row["graph"] is True and row["presentExport"] is True
                        and tuple(row["sceneExtent"]) == EXTENT
                        and uint(row["generation"], 64) and row["generation"] >= max(1, generation)
                        and row["status"] in ("presented", "suboptimal", "out-of-date"),
                        "invalid presentation")
                generation = row["generation"]
                presented += int(row["status"] == "presented")
                pending.update(status=row["status"], generation=generation)
        pending = None
    require(pending is None and (presented > 0 if window else len(frames) == 2),
            "missing presentation, capture or output")
    delivered = verify_work(rows, work)
    require(all(e["requestedCount"] == MAPS and e["passedInstances"] == len(INSTANCES) for e in delivered),
            "wrong fixed shot statistics")
    if window and work:
        check_work_slots(rows)
        end = single((e for e in rows if e["event"] == "work-settlement"), "work settlement")
        require(end["canDestroy"] is True and end["terminal"] is False
                and all(e["event"] not in (*events, "geometry-work") for e in rows[rows.index(end)+1:]),
                "unfinished geometry work")
    return frames


def check_limits(limits):
    # Position and flat code occupy two vectors per vertex. The output arrays
    # round up to multiples of 32. One shared uint flags an invalid group.
    minimum = dict(invocations=GROUP_SIZE, outputVertices=3 * GROUP_SIZE, outputPrimitives=GROUP_SIZE,
                   outputMemoryBytes=64 * 2 * 16 + 32 * 3 * 4, sharedMemoryBytes=4,
                   totalGroupCount=GROUP_CAPACITY)
    for name, value in minimum.items():
        require(uint(limits[name], 64) and limits[name] >= value, f"insufficient {name}")
    for name, width in (("localSize", GROUP_SIZE), ("groupCount", GROUP_CAPACITY)):
        axes = limits[name]
        require(len(axes) == 3 and all(uint(x) and x for x in axes) and axes[0] >= width,
                f"insufficient {name}")


def check_device(rows, backend, adapter, producer):
    device = single((e for e in rows if e["event"] == "device"), "device")
    verify_device(device, backend, adapter)
    profile = ("spirv_1_6", "VulkanMutableV1") if backend == "vulkan" else ("sm_6_6", "D3d12DirectV1")
    require((device["profile"], device["binding"]) == profile, "wrong device binding")
    candidates = [e for e in rows if e["event"] == "mesh-candidate"]
    require(rows[:len(candidates)+1] == [*candidates, device], "misplaced device selection")
    if producer == "mesh":
        identity = "luid" if adapter.lower().startswith("luid:") else "uuid"
        candidate = single((e for e in candidates if e["adapter"].get(identity, "").lower() == adapter.lower()),
                           "selected candidate")
        limits = candidate["limits"]
        require(device["sceneProducer"] == "mesh" and candidate["rejectionReasons"] == []
                and candidate["adapter"] == device["adapter"] and limits and device["meshEnabled"] == limits,
                "unqualified or disabled Mesh selection")
        check_limits(limits)
    else:
        require(not candidates and "sceneProducer" not in device and "meshEnabled" not in device,
                "unexpected Mesh device request")
    return device


def verify_run(rows, backend, adapter, producer, window, capacity=MAPS, work=None, shot="overview"):
    device = check_device(rows, backend, adapter, producer)
    require([r for r in rows if r["event"] == "complete"] == [{"event": "complete", "status": "passed"}]
            and rows[-1]["event"] == "complete", "incomplete or repeated Viewer run")
    frames = check_frames(rows, window, producer, capacity, work, shot)
    return dict(schemaVersion=1, host="window" if window else "offscreen", producer=producer, backend=backend,
                adapter=device["adapter"], frames=frames)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", type=Path)
    parser.add_argument("--backend", required=True, choices=("vulkan", "d3d12"))
    parser.add_argument("--adapter", required=True)
    parser.add_argument("--host", required=True, choices=("window", "offscreen"))
    parser.add_argument("--producer", required=True, choices=("direct", "direct-unlit", "mesh"))
    parser.add_argument("--shot", choices=SHOTS, default="overview")
    parser.add_argument("--capacity", type=int, choices=range(MAPS + 1), default=MAPS)
    parser.add_argument("--statistics", action="store_true")
    parser.add_argument("--strict-validation", action="store_true")
    args = parser.parse_args()
    require(args.capacity == MAPS or args.producer == "mesh", "capacity requires Mesh")
    text = args.log.read_text(encoding="utf-8", errors="replace")
    require("Hub run " not in text, "check Hub visits separately")
    validation_evidence(text, args.backend, args.strict_validation)
    result = verify_run(records(text), args.backend, args.adapter, args.producer, args.host == "window",
                        args.capacity, str(args.capacity) if args.statistics else None, args.shot)
    if args.host == "window":
        releases = read_releases(text)
        last = max(releases, default=0)
        require(last and sorted(releases) == list(range(1, last + 1))
                and releases[last]["reason"] == "shutdown"
                and all(frame.get("generation", 0) <= last for frame in result["frames"]),
                "unsettled Viewer swapchain")
    print(json.dumps(result))


if __name__ == "__main__":
    main()
