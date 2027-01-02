"""Capture the First World fixed views and preserve images, native logs and graph evidence."""

import argparse
import hashlib
import json
import math
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import zlib

from courtyard_reference import FIXED, INSTANCES, SECTIONS, SHOTS, verify_courtyard_data
from viewer_test_support import (
    PREFIX, add_work_options, artifact_hashes, require, validation_environment, validation_evidence,
    verify_work, work_options, work_request,
)


EXTENT = (960, 720)
BACKGROUND = bytes((71, 86, 99))
VIEW_FIELDS = ("shot", "extent", "animationPhaseSeconds", "worldToView", "verticalFovRadians",
               "nearPlaneMeters", "clearColor", "directionalLight", "light")


def adapter_id(device):
    adapter = device["adapter"]
    return adapter.get("uuid") or adapter["luid"]


def device_identity(device):
    # Queue-family selection and swapchain retirement belong to the output path, not
    # the physical adapter. Same-path reference checks below still compare every field.
    adapter = device["adapter"]
    driver = "driverVersionRaw" if device["backend"] == "vulkan" else "driverVersion"
    return (device["backend"], device["profile"], device["binding"], adapter_id(device),
            adapter.get("luid"), adapter["name"], adapter.get("driver"), adapter["details"][driver])


def verify_view(frame, shot):
    require(frame["shot"] == shot and tuple(frame["extent"]) == EXTENT
            and frame["animationPhaseSeconds"] == SHOTS[shot], "incorrect shot inputs")


def verify_geometry(frame, first):
    fields = ("geometryUploads", "geometryBytes", "geometryDirectoryBytes", "geometrySectionBytes",
              "geometryPaddingBytes", "geometryClearBytes", "geometryClearDispatches")
    actual = [frame[name] for name in fields]
    expected = [5, 74664, 160, 96, 24, COURTYARD_GEOMETRY_BYTES, 1] if first else [0] * len(fields)
    require(actual == expected, f"unexpected geometry storage traffic {actual}")


# The Viewer wire version is independent of GraphRunRecord's in-memory schema.
COMMAND_SCHEMA_VERSION = 1
COMMAND_PAYLOAD = {"dispatch": "groups", "draw": "draw", "mesh-indirect": "meshDraw"}
ACCESS_READ = 0  # rendergraph::AccessMode::Read
INDIRECT_ARGUMENT = 10  # rendergraph::Usage::IndirectArgument
INDIRECT_BYTES = 3 * 4  # One MeshIndirectRecord of three uint32s.


def uint(value, bits=32):
    return type(value) is int and 0 <= value < 1 << bits


def verify_mesh_draw(draw, command, passes):
    require(isinstance(draw, dict) and set(draw) == {
        "argumentAccess", "offsetBytes", "sizeBytes", "viewport", "scissor"
    }, "invalid mesh draw payload")
    index = draw["argumentAccess"]
    accesses = passes[command["pass"]]["accesses"]
    require(uint(index, 64) and index in command["accesses"] and index < len(accesses),
            "invalid mesh argument access")
    usage, mode = accesses[index].get("usage"), accesses[index].get("mode")
    require(uint(usage) and usage == INDIRECT_ARGUMENT and uint(mode) and mode == ACCESS_READ,
            "invalid mesh argument access")
    offset, size = draw["offsetBytes"], draw["sizeBytes"]
    require(uint(offset, 64) and offset % 4 == 0 and uint(size, 64)
            and size == INDIRECT_BYTES and offset + size < 1 << 64, "invalid mesh argument range")
    for field in ("viewport", "scissor"):
        rect = draw[field]
        require(isinstance(rect, dict) and set(rect) == {"x", "y", "width", "height"},
                f"invalid mesh {field}")
        if field == "viewport":
            require(all(type(x) in (float, int) and 0 <= x <= 2**32 - 1 and math.isfinite(x)
                        for x in rect.values()), "invalid mesh viewport")
        else:
            require(all(uint(x) for x in rect.values()), "invalid mesh scissor")
        require(rect["width"] > 0 and rect["height"] > 0, f"empty mesh {field}")


def read_commands(graph):
    """Read tagged Viewer commands or normalize an untagged v5 dispatch/draw archive."""
    require(type(graph.get("runSchemaVersion")) is int and graph["runSchemaVersion"] == 5,
            "unsupported graph run schema")
    legacy = "commandSchemaVersion" not in graph
    if not legacy:
        require(type(graph["commandSchemaVersion"]) is int and graph["commandSchemaVersion"] == COMMAND_SCHEMA_VERSION,
                "unsupported Viewer command schema")
    require(isinstance(graph.get("commands"), list), "invalid graph command list")
    # Check the wire type before Python aliases False, 0.0 and 0 as dictionary keys.
    require(all(uint(p.get("index"), 64) for p in graph["passes"]), "invalid command pass index")
    passes = {p["index"]: p for p in graph["passes"]}
    require(len(passes) == len(graph["passes"]), "duplicate command pass")
    result = []
    for command in graph["commands"]:
        require(isinstance(command, dict), "invalid graph command")
        if legacy:
            require("kind" not in command and ("groups" in command) != ("draw" in command),
                    "ambiguous legacy command")
            kind = "dispatch" if "groups" in command else "draw"
        else:
            kind = command.get("kind")
            require(isinstance(kind, str) and kind in COMMAND_PAYLOAD, "unsupported command kind")
        payload = COMMAND_PAYLOAD[kind]
        fields = {"name", "pass", "accesses", payload}
        if not legacy:
            fields.add("kind")
        require(set(command) - {"inputs"} == fields and isinstance(command["name"], str),
                f"wrong {kind} payload")
        index = command["pass"]
        require(uint(index, 64) and index in passes and isinstance(command["accesses"], list)
                and all(uint(i, 64) and i < len(passes[index]["accesses"]) for i in command["accesses"]),
                "invalid command pass or accesses")
        value = command[payload]
        if kind == "dispatch":
            require(isinstance(value, list) and len(value) == 3 and all(uint(x) for x in value),
                    "invalid dispatch groups")
        elif kind == "draw":
            require(isinstance(value, dict)
                    and set(value) == {"firstVertex", "vertexCount", "firstInstance", "instanceCount"}
                    and all(uint(x) for x in value.values()), "invalid draw arguments")
        else:
            verify_mesh_draw(value, command, passes)
        result.append(dict(command, kind=kind))
    return result


def read_direct_commands(graph):
    commands = read_commands(graph)
    require(all(c["kind"] in ("draw", "dispatch") for c in commands),
            "unexpected command in direct courtyard evidence")
    return commands


def verify_graphs(scene, output, scene_point, output_point, revision, target):
    # verify_courtyard_work checks the scene commands against the selected recipe.
    commands = read_direct_commands(output)
    require(len(commands) == 1 and commands[0]["kind"] == "draw",
            "expected one composite draw")
    require(scene["point"] == scene_point < output_point == output["point"]
            and "Geometry Pass" in [entry["name"] for entry in scene["passes"]]
            and [entry["name"] for entry in output["passes"]] == ["Composite scene color"],
            "incorrect recorded Scene and Output graph passes or points")
    names = [entry["name"] for entry in output["resources"]]
    sampled = [access for access in output["passes"][0]["accesses"]
               if names[access["resource"]] == "Scene Color"]
    require(len(sampled) == 1 and sampled[0]["sources"][0]["importedRevision"] == revision
            and target in names, "composite must read the exact Scene Color revision")


def verify_command_inputs(graph, inspection, capacity):
    require(graph.get("shaderInputs") == "available", "missing recorded shader inputs")
    commands = read_direct_commands(graph)
    draws = [c for c in commands if c["name"] == "Draw geometry section"]
    require(len(draws) == len(FIXED), "missing geometry draws")

    def check_view(command, role, resource, size_bytes, stride_bytes, output=False):
        view = command["inputs"]["views"][role]
        index = view["access"]
        accesses = graph["passes"][command["pass"]]["accesses"]
        require(0 <= index < len(accesses) and index in command["accesses"],
                f"missing recorded access for {role}")
        planned = accesses[index]
        require(view["offsetBytes"] == 0 and view["sizeBytes"] == size_bytes
                and view["strideBytes"] == stride_bytes
                and graph["resources"][planned["resource"]]["name"] == resource
                and ("outputVersion" in planned) == output,
                f"wrong binding for {role}: {view}")
        return planned

    for command, key in zip(draws, FIXED):
        slot, section = key["instanceSlot"], key["sectionIndex"]
        start, triangles = SECTIONS[INSTANCES[slot][0]][section][:2]
        require(command["inputs"]["uint32"] == dict(instanceSlot=slot, sectionIndex=section,
                                                     firstIndex=3 * start)
                and command["draw"] == dict(firstVertex=0, vertexCount=3 * triangles,
                                            firstInstance=0, instanceCount=1),
                f"wrong geometry draw for {slot}/{section}")
        check_view(command, "geometryData", "Scene geometry", COURTYARD_GEOMETRY_BYTES, 0)

    append = [c for c in commands if c["name"] == "Append work"]
    finalize = [c for c in commands if c["name"] == "Finalize work"]
    require(len(append) == len(finalize) == int(bool(inspection)), "unexpected Append or Finalize count")
    if inspection:
        update, = append
        require(update["inputs"]["uint32"] == {"capacity": capacity, "frustumCulling": 1},
                "wrong Append constants")
        changed = check_view(update, "counts", "Work counts", WORK_HEADER_BYTES, WORK_HEADER_BYTES,
                             output=True)
        initial, = changed["sources"]
        require(changed["mode"] == ACCESS_READ_WRITE
                and update["inputs"]["views"]["counts"]["kind"] == STRUCTURED_BUFFER_UAV
                and 0 <= initial["producer"] < update["pass"] < finalize[0]["pass"]
                and graph["passes"][initial["producer"]]["name"] == "Clear compact work"
                and initial["version"] == changed["inputVersion"] > 0
                and changed["outputVersion"] == changed["inputVersion"] + 1,
                "Append must update the cleared counts in place")
        command, = finalize
        require(command["inputs"]["uint32"] == {"capacity": capacity},
                "Finalize capacity differs from the requested Work capacity")
        counts = check_view(command, "counts", "Work counts", WORK_HEADER_BYTES, WORK_HEADER_BYTES)
        bucket = check_view(command, "bucket", "Work bucket", WORK_HEADER_BYTES, WORK_HEADER_BYTES,
                            output=True)
        source, = counts["sources"]
        require(source["producer"] == update["pass"] and changed["resource"] == counts["resource"]
                and source["version"] == counts["inputVersion"] == changed["outputVersion"]
                and bucket["inputVersion"] != bucket["outputVersion"],
                "Finalize lost the Append output or bucket version")


def verify_work_graph(graph, status, inspection, capacity):
    verify_command_inputs(graph, inspection, capacity)
    dispatches = set()
    copies = set()
    if inspection:
        dispatches.update(("Clear compact work", "Append work", "Finalize work"))
        copies.update(("work counts", "work bucket", "work diagnostics"))
    if inspection == "Detailed":
        dispatches.update(("Clear fixed work", "Build fixed work"))
        copies.add("fixed work")
        if capacity:
            dispatches.update(("Clear work checks", "Consume work"))
            copies.update(("compact work", "work checks"))
    if status != "Submitted":
        copies.clear()
    expected = dispatches | {"Copy " + name for name in copies}
    passes = {p["index"]: p["name"] for p in graph["passes"] if "work" in p["name"].lower()}
    require(len(passes) == len(expected) and set(passes.values()) == expected,
            f"{status}: wrong recorded work passes: {passes}")
    readbacks = {i: resource["name"] for i, resource in enumerate(graph["resources"])
                 if "work" in resource["name"].lower() and resource["name"].endswith(" readback")}
    require(len(readbacks) == len(copies)
            and set(readbacks.values()) == {name.capitalize() + " readback" for name in copies}
            and {e["resource"] for e in graph["exports"] if e["resource"] in readbacks} == set(readbacks),
            f"{status}: wrong work readbacks or exports: {readbacks}")
    # Copy passes have resolved accesses and no recorded shader commands.
    for entry in graph["passes"]:
        if entry["name"] in passes.values() and entry["name"].startswith("Copy "):
            name = entry["name"][5:].capitalize()
            source = "Fixed geometry work" if name == "Fixed work" else name
            resources = [graph["resources"][a["resource"]]["name"] for a in entry["accesses"]]
            require(resources == [source, name + " readback"], f"wrong {name} copy: {resources}")
    if inspection:
        # All fixed inputs, including the largest check array, fit in one 64-thread group.
        commands = [command for command in graph["commands"] if command["pass"] in passes]
        require(len(commands) == len(dispatches) and {c["name"] for c in commands} == dispatches,
                f"{status}: work passes and recorded commands differ")
        for command in commands:
            require(command["accesses"] and command["groups"] == [1, 1, 1]
                    and command["name"] == passes[command["pass"]],
                    f"{status}: wrong dispatch: {command}")


# Expected wire sizes are independent of the renderer's budget planner.
COURTYARD_GEOMETRY_BYTES = 128 * 1024
# The diagnostics encode AccessMode and DescriptorKind as numeric enum values.
ACCESS_READ_WRITE = 2
STRUCTURED_BUFFER_UAV = 3
WORK_HEADER_BYTES = 16
METADATA_BYTES = 3 * WORK_HEADER_BYTES
ITEM_BYTES = 16
CHECK_BYTES = 96


def outstanding_limit(args):
    if args.work_budget is None:
        return 2
    inspection, capacity = work_request(args.geometry_work, len(FIXED))
    size = METADATA_BYTES
    if inspection == "Detailed":
        size += ITEM_BYTES * len(FIXED) + (ITEM_BYTES + CHECK_BYTES) * capacity
    return min(2, args.work_budget // size)


def expect_budget_full(args):
    return (args.work_poll_interval or 1) > 1 and outstanding_limit(args) == 1


def verify_courtyard_work(records, args, shot):
    # This recipe proves a lit Direct frame. Even a static Mesh clear can have zero
    # indirect commands, so the graph's command kinds alone cannot identify it.
    for item in records:
        if item["event"] in ("device", "courtyard-capture", "window-publication"):
            require(item.get("sceneProducer", "direct") == "direct" and "mesh" not in item,
                    "expected the Direct courtyard producer")
    work = verify_work(records, args.geometry_work)
    frames = [r for r in records if r["event"] in ("courtyard-capture", "window-publication")]
    inspection, capacity = work_request(args.geometry_work, len(FIXED)) if args.geometry_work else (None, 0)
    for frame in frames:
        verify_view(frame, shot)
        require(frame.get("directionalLight") is True and "light" in frame,
                "expected a lit Direct courtyard frame")
        status = frame["geometryWorkStatus"]
        require((status != "None") == bool(inspection), "work request silently disabled")
        if status == "BudgetFull":
            require(all(frame.get(k) is None for k in ("requestedCount", "effectiveCount",
                    "passedInstances", "testedInstances", "droppedCount")),
                    "no work counts are known for BudgetFull")
        graph = frame["sceneGraph"] if frame["event"] == "courtyard-capture" else frame["graphSnapshot"]
        verify_work_graph(graph, status, inspection, capacity)
    if not inspection:
        return work
    require(frames[0]["geometryWorkStatus"] == "Submitted", "first observation must be accepted")
    if frames[0]["event"] == "courtyard-capture":
        expected = "BudgetFull" if expect_budget_full(args) else "Submitted"
        require(frames[1]["geometryWorkStatus"] == expected, f"repeat must be {expected}")
        if (args.work_poll_interval or 1) > 1:
            initial, = [item for item in work if item["sequence"] == frames[0]["sceneSubmissionSequence"]]
            require(records.index(frames[0]) < records.index(initial) < records.index(frames[1]),
                    "first observation must be delivered while collecting the repeat")
    else:
        limit = outstanding_limit(args)
        pending = set()
        for entry in records:
            if entry["event"] == "window-publication":
                expected = "BudgetFull" if len(pending) == limit else "Submitted"
                require(entry["geometryWorkStatus"] == expected,
                        f"expected {expected} with {len(pending)} outstanding work observations")
                if expected == "Submitted":
                    pending.add(entry["sequence"])
            elif entry["event"] == "geometry-work":
                pending.remove(entry["sequence"])
        require(not pending, "work still pending at window shutdown")
        if expect_budget_full(args):
            require(any(f["geometryWorkStatus"] == "BudgetFull" for f in frames),
                    "window never exhausted the readback budget")
    for entry in work:
        require(entry["materialMapCapacity"] == len(FIXED), "incorrect material map capacity")
        verify_courtyard_data(entry, shot)
    return work


def work_evidence(work):
    # A missing instance in a truncated list tells us nothing about its Append decision.
    unknown = {}
    for entry in work:
        if entry["inspection"] == "Detailed" and entry["overflow"]:
            absent = {item["instanceSlot"] for item in entry["fixed"]}
            absent.difference_update(item["instanceSlot"] for item in entry["list"])
            unknown[str(entry["sequence"])] = sorted(absent)
    return {"work": work, "unknownAppendSlotsBySequence": unknown}


def verify_image(rgb):
    require(len(rgb) == EXTENT[0] * EXTENT[1] * 3, "unexpected RGB8 byte count")
    samples = [rgb[i:i + 3] for i in range(0, len(rgb), 64 * 3)]
    require(all(abs(a - b) <= 2 for a, b in zip(samples[0], BACKGROUND))
            and len(set(samples)) > 24, "expected the clear sky and shaded geometry, not a blank image")


def read_ppm(path):
    header = f"P6\n{EXTENT[0]} {EXTENT[1]}\n255\n".encode("ascii")
    data = path.read_bytes()
    require(data.startswith(header), "unexpected courtyard PPM header")
    return data[len(header):]


def save_png(path, rgb):
    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))

    stride = 3 * EXTENT[0]
    filtered = b"".join(b"\0" + rgb[i:i + stride] for i in range(0, len(rgb), stride))
    png = (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", *EXTENT, 8, 2, 0, 0, 0))
           + chunk(b"sRGB", b"\0") + chunk(b"IDAT", zlib.compress(filtered)) + chunk(b"IEND", b""))
    path.write_bytes(png)
    return {"path": path.name, "sha256": hashlib.sha256(png).hexdigest(),
            "rgbSha256": hashlib.sha256(rgb).hexdigest()}


def difference(a, b):
    require(len(a) == len(b), "cannot compare images with different extents")
    histogram = [0] * 256
    total = 0
    for i in range(0, len(a), 3):
        dr, dg, db = (abs(a[i + c] - b[i + c]) for c in range(3))
        histogram[max(dr, dg, db)] += 1
        total += dr + dg + db
    return {"changedPixels": sum(histogram[1:]), "pixelsOverTwo": sum(histogram[3:]),
            "maxChannelDelta": max(i for i, count in enumerate(histogram) if count),
            "meanChannelDelta": total / len(a)}


def offscreen(cmd, env, cwd, out, shot, args):
    logpath = out / "offscreen.log"
    image = Path(cwd) / f"{shot}.ppm"
    with logpath.open("wb") as log:
        result = subprocess.run([*cmd, "--capture-offscreen", str(image)], cwd=cwd, env=env,
                                stdout=log, stderr=subprocess.STDOUT, timeout=40)
    if result.returncode == 77 and not args.strict_validation:
        return None
    text = logpath.read_text(encoding="utf-8", errors="replace")
    require(result.returncode == 0, f"offscreen capture exited {result.returncode}; see {logpath}\n{text[-3000:]}")
    records = [json.loads(line[len(PREFIX):]) for line in text.splitlines() if line.startswith(PREFIX)]
    require(records[-1] == {"event": "complete", "status": "passed"}, "offscreen shutdown failed")
    device, = [record for record in records if record["event"] == "device"]
    require(device["backend"] == args.backend, "incorrect offscreen backend")
    rgb, evidence = verify_offscreen(records, image, shot, args)
    return rgb, dict(evidence, nativeLog=logpath.name,
                     validation=validation_evidence(text, args.backend, args.strict_validation))


def verify_offscreen_delivery(records, shot, args):
    device, = [record for record in records if record["event"] == "device"]
    initial, repeat = [record for record in records if record["event"] == "courtyard-capture"]
    work = verify_courtyard_work(records, args, shot)
    require(not initial["repeat"] and repeat["repeat"]
            and initial["scene"] == repeat["scene"] and initial["sceneRevision"] == repeat["sceneRevision"]
            and initial["outputSubmissionPoint"] + 1 == repeat["sceneSubmissionPoint"]
            and all(frame["sceneSubmissionPoint"] + 1 == frame["outputSubmissionPoint"]
                    for frame in (initial, repeat))
            and all(initial[k] == repeat[k] for k in VIEW_FIELDS)
            and repeat["sceneSubmissionSequence"] == initial["sceneSubmissionSequence"] + 1
            and initial["tableBytes"] == 2512 and initial["tableUploads"] == [9, 5, 8, 25]
            and repeat["tableBytes"] == 0,
            "offscreen capture must reuse all scene tables and geometry on its second frame")
    verify_geometry(initial, True)
    verify_geometry(repeat, False)
    for frame in (initial, repeat):
        verify_view(frame, shot)
        require(frame["draws"] == 25 and frame["triangles"] == 4250, "missing courtyard geometry")
        verify_graphs(frame["sceneGraph"], frame["outputGraph"], frame["sceneSubmissionPoint"],
                      frame["outputSubmissionPoint"], frame["colorRevision"], "Offscreen output")
    return device, [initial, repeat], work


def comparison_frame(frame):
    """Give Compare one command representation without rewriting either source graph."""
    def tagged(graph):
        return dict(graph, commandSchemaVersion=COMMAND_SCHEMA_VERSION,
                    commands=read_direct_commands(graph))

    return dict(frame, sceneGraph=tagged(frame["sceneGraph"]), outputGraph=tagged(frame["outputGraph"]))


def verify_offscreen_records(records, shot, args):
    device, frames, work = verify_offscreen_delivery(records, shot, args)
    return device, [comparison_frame(frame) for frame in frames], work


def verify_offscreen(records, image, shot, args):
    device, frames, work = verify_offscreen_delivery(records, shot, args)
    rgb = read_ppm(image)
    verify_image(rgb)
    return rgb, {"device": device, "frames": frames, **work_evidence(work)}


def capture_window(cmd, env, cwd, out, shot, offscreen_view, args):
    from run_window_check import Driver

    logpath = out / "window.log"
    with logpath.open("wb") as log, logpath.open("rb") as reader:
        recording = ["--profile-window", "all"] if args.profile_window else []
        process = subprocess.Popen([*cmd, "--window-diagnostics", *recording], cwd=cwd, env=env,
                                   stdout=log, stderr=subprocess.STDOUT)
        driver = Driver(process, reader, True)
        try:
            driver.wait("capture window", driver.window.find)
            device = driver.wait("window device", lambda: driver.event("device"))
            require(device["backend"] == args.backend, "incorrect window backend")
            initial = driver.wait("initial scene", lambda: driver.event("window-publication"))
            verify_view(initial, shot)
            verify_geometry(initial, True)
            require(initial["bytes"] == 2512 and initial["uploads"] == [9, 5, 8, 25],
                    "unexpected initial window uploads")

            def sample_after(min_sequence, require_full=False):
                for entry in reversed(driver.records):
                    if (entry["event"] == "window-output" and entry["status"] == "presented"
                            and entry["sceneSubmissionSequence"] >= min_sequence):
                        if require_full:
                            scene = driver.event("window-publication", match=lambda frame:
                                frame["sequence"] == entry["sceneSubmissionSequence"])
                            if not scene or scene["geometryWorkStatus"] != "BudgetFull":
                                return None
                        capture = driver.window.capture_rgb()
                        if capture and capture[0] == EXTENT and all(
                            abs(a - b) <= 2 for a, b in zip(capture[1][:3], BACKGROUND)
                        ):
                            return capture[1], entry
                        return None
                return None

            rgb, first = driver.wait("first composed image", lambda: sample_after(
                initial["sequence"] + 1, expect_budget_full(args)))
            again, second = driver.wait("unchanged composed image", lambda: sample_after(
                first["sceneSubmissionSequence"] + 1))
            verify_image(rgb)
            require(again == rgb, "paused window images must match across presented frames")
            frames = []
            for output in (first, second):
                frame = driver.event("window-publication", match=lambda entry:
                    entry["sequence"] == output["sceneSubmissionSequence"])
                require(frame and frame["scene"] == initial["scene"] == output["scene"]
                        and frame["revision"] == initial["revision"] and frame["bytes"] == frame["geometryBytes"] == 0
                        and frame["rasterDraws"] == 25 and frame["triangles"] == 4250
                        and not frame["animationPlaying"] and frame["directionalLight"]
                        and [frame[key] for key in VIEW_FIELDS] == [offscreen_view[key] for key in VIEW_FIELDS],
                        "window and offscreen must use the same view and the window must remain unchanged")
                require(output["draws"] == 0 and output["presentExport"]
                        and output["sceneSubmissionPoint"] == frame["point"]
                        and output["colorRevision"] == frame["colorRevision"],
                        "capture window must present the published color without an overlay")
                verify_graphs(frame["graphSnapshot"], output["graphSnapshot"], frame["point"],
                              output["outputSubmissionPoint"], frame["colorRevision"], "Swapchain")
                verify_geometry(frame, False)
                frames.append({"scene": frame, "output": output})
            driver.finish()
            if args.profile_window:
                settlement = driver.event("profile-settlement")
                rows = [r for r in driver.records if r["event"] == "window-profile"]
                require(settlement and not settlement["pending"] and not settlement["rejected"]
                        and len(rows) == settlement["retained"] and any(
                            r["sceneTimed"] and r["outputTimed"] and r["scenePassCount"]
                            and r["outputPassCount"] and r["scenePoint"] == r["producerPoint"]
                            and r["scenePoint"] < r["outputPoint"] for r in rows),
                        "window recording missing, incomplete or unrelated to the producer")
            work = verify_courtyard_work(driver.records, args, shot)
            require(not expect_budget_full(args) or any(
                    pair["scene"]["geometryWorkStatus"] == "BudgetFull" for pair in frames),
                    "no sampled presentation without work readbacks")
        finally:
            if process.poll() is None:
                try:
                    if driver.window.find():
                        driver.window.close()
                    process.wait(timeout=6)
                except (OSError, subprocess.TimeoutExpired):
                    process.kill()
                    process.wait()
    text = logpath.read_text(encoding="utf-8", errors="replace") if args.strict_validation else ""
    return rgb, {"device": device, "initialScene": initial, "frames": frames, **work_evidence(work),
                 "nativeLog": logpath.name,
                 "validation": validation_evidence(text, args.backend, args.strict_validation),
                 "image": save_png(out / "window.png", rgb)}


def verify_reference(candidate, reference):
    require(candidate["schemaVersion"] == reference["schemaVersion"]
            and candidate["backend"] == reference["backend"]
            and candidate["encoding"] == reference["encoding"],
            "reference manifest uses a different schema, backend or encoding")
    for shot, case in candidate["shots"].items():
        for path in ("offscreen", "window"):
            if path not in case:
                continue
            actual, expected = case[path], reference["shots"][shot][path]
            device = actual["device"]
            adapter = device["adapter"]
            driver = "driverVersionRaw" if device["backend"] == "vulkan" else "driverVersion"
            require(device["backend"] == candidate["backend"] and adapter_id(device)
                    and adapter["details"][driver]
                    and all(device[k] == expected["device"][k] for k in
                            ("backend", "profile", "binding", "adapter")),
                    f"{shot} {path}: reference uses a different backend, adapter or driver")
            require(len(actual["frames"]) == len(expected["frames"]) == 2,
                    f"{shot} {path}: missing repeated capture")
            for a, b in zip(actual["frames"], expected["frames"]):
                if path == "window":
                    require(a["output"]["targetFormat"] == b["output"]["targetFormat"]
                            and a["output"]["status"] == b["output"]["status"] == "presented",
                            f"{shot} window: reference presentation differs")
                    a, b = a["scene"], b["scene"]
                    revision = "revision"
                else:
                    require(a["repeat"] == b["repeat"], f"{shot}: different repeat identity")
                    revision = "sceneRevision"
                require(all(a[k] == b[k] for k in (*VIEW_FIELDS, revision)),
                        f"{shot} {path}: reference shot, edit, time, camera or lighting differs")
            require(actual["image"]["rgbSha256"] == expected["image"]["rgbSha256"],
                    f"{shot} {path}: exact RGB mismatch against the same-device reference")


def run(args, cwd, out):
    viewer = args.viewer.resolve()
    env = validation_environment(args.backend, args.strict_validation)
    images = {}
    cases = {}
    shots = (args.check_shot,) if args.check_shot else SHOTS
    for shot in shots:
        path = out / shot
        path.mkdir()
        cmd = [str(viewer), "--backend", args.backend, "--courtyard-shot", shot]
        cmd.extend(work_options(args))
        if args.adapter:
            cmd.extend(("--adapter", args.adapter))
        captured = offscreen(cmd, env, cwd, path, shot, args)
        if captured is None:
            return 77
        rgb, evidence = captured
        if args.check_shot:
            statuses = "/".join(frame["geometryWorkStatus"] for frame in evidence["frames"])
            print(f"{args.backend}: {shot} offscreen check and identical zero-edit repeat passed ({statuses})")
            return 0
        evidence["image"] = save_png(path / "offscreen.png", rgb)
        images[shot] = rgb
        case = {"offscreen": evidence}
        if not args.offscreen_only:
            displayed, window = capture_window(cmd, env, cwd, path, shot, evidence["frames"][0], args)
            require(device_identity(window["device"]) == device_identity(evidence["device"]),
                    "window and offscreen selected different adapters or drivers; choose one with --adapter")
            stats = difference(displayed, rgb)
            # This is a same-device window/offscreen path check, not a cross-device golden threshold.
            require(stats["pixelsOverTwo"] <= (EXTENT[0] * EXTENT[1]) // 100
                    and stats["meanChannelDelta"] <= 0.2,
                    f"window and offscreen images differ beyond the presentation tolerance: {stats}")
            case.update(window=window, windowVsOffscreen=stats)
        cases[shot] = case
    require(images["overview"] != images["reverse"], "the two camera poses produced the same image")
    reverse, edited = (cases[shot]["offscreen"]["frames"][0] for shot in ("reverse", "reverse-edited"))
    require([reverse[key] for key in VIEW_FIELDS[1:]] == [edited[key] for key in VIEW_FIELDS[1:]]
            and edited["sceneRevision"] == reverse["sceneRevision"] + 1,
            "the edited shot must differ by one scene edit at the same pose")
    edit_diff = difference(images["reverse"], images["reverse-edited"])
    area = EXTENT[0] * EXTENT[1]
    require(area // 1000 < edit_diff["pixelsOverTwo"] < area // 20,
            f"the translation must change a localized part of the image: {edit_diff}")
    manifest = {"schemaVersion": 1, "backend": args.backend, "encoding": "sRGB RGB8",
                "windowRecording": "all" if args.profile_window else "off",
                "artifacts": artifact_hashes(viewer, overlay=False,
                                             detailed=(args.geometry_work or "").startswith("detailed:")),
                "workOptions": work_options(args), "shots": cases,
                "translatedBlockVsReverse": edit_diff}
    (out / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    if args.reference:
        verify_reference(manifest, json.loads(args.reference.read_text(encoding="utf-8")))
    paths = "offscreen" if args.offscreen_only else "offscreen and window"
    print(f"{args.backend}: {len(SHOTS)} {paths} captures and identical zero-edit repeats passed")
    return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--viewer", required=True, type=Path)
    parser.add_argument("--backend", required=True, choices=("vulkan", "d3d12"))
    parser.add_argument("--adapter", help="Vulkan UUID or D3D12 LUID")
    parser.add_argument("--strict-validation", action="store_true")
    add_work_options(parser, fixed_shots=True)
    parser.add_argument("--offscreen-only", action="store_true", help="do not require a Win32 desktop")
    parser.add_argument("--profile-window", action="store_true", help="record all passes in the fixed window")
    parser.add_argument("--check-shot", choices=SHOTS,
                        help="check one offscreen shot and its repeat without creating a baseline")
    parser.add_argument("--output", type=Path, help="new evidence directory")
    parser.add_argument("--reference", type=Path, help="compare RGB hashes to a same-device manifest")
    args = parser.parse_args()
    if args.check_shot and (not args.offscreen_only or args.output or args.reference):
        parser.error("--check-shot requires --offscreen-only without --output or --reference")
    if args.profile_window and args.offscreen_only:
        parser.error("--profile-window requires a window")
    if not args.offscreen_only and args.output is None:
        parser.error("window capture requires --output")
    try:
        with tempfile.TemporaryDirectory(prefix="origo-courtyard-shot-") as cwd:
            out = args.output.resolve() if args.output else Path(cwd) / "evidence"
            out.mkdir(parents=True, exist_ok=False)
            return run(args, cwd, out)
    except (OSError, ValueError, KeyError, subprocess.TimeoutExpired) as error:
        print(f"Viewer courtyard capture failed: {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
