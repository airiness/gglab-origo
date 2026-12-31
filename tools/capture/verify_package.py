"""Check one relocated Origo capture from the archive alone."""

import argparse
import hashlib
import json
import math
import os
from pathlib import Path
import re
import stat
import sys
import time
from typing import NamedTuple

from capture_features import VIEWER
from d3d12_diagnostics import d3d12_evidence
from rhi_diagnostics import check_teardown
import measurement
import verify_snapshot
from vulkan_layers import check_diagnostics, check_layers
from work_reference import (
    ARRAYS, CHECK_FIELDS, ITEM_FIELDS, POSITIONS, verify_details, verify_projection,
)


MAX_METADATA_BYTES = 256 * 1024
MAX_PAYLOAD_BYTES = 16 * 1024 * 1024
MAX_DEPTH = 32
MAX_VALUES = 1_000_000
MAX_MEMBERS = 4096
# Frozen v3 samples store fixed CPU channels and two ticks per interval, including the graph.
MAX_SCOPES = 24
MAX_COUNTERS = 64
MAX_TIMED_PASSES = 32
MAX_TICKS = 2 * (1 + MAX_TIMED_PASSES)
MEASUREMENT_SCHEMA = "origo.measurement/3"
MEASUREMENT_FILES = (("report", "measurement.json", MEASUREMENT_SCHEMA, MAX_PAYLOAD_BYTES),)
DETAILED_SCHEMA = "origo.viewer.detailed/1"
DETAILED_FILES = (("work", "detailed.json", DETAILED_SCHEMA, MAX_METADATA_BYTES),)
RECIPE_SHA256 = "7fcac506865a7daa64e445ae8dcd7c2ae48b7c75b971dcb2ed6997de0ad9fb2e"
COLORS = (("red", [255, 0, 0, 255]), ("cyan", [0, 255, 255, 255]))
WIDTH, HEIGHT = 7, 5
ROW = WIDTH * 4
NPY = (b"\x93NUMPY\x01\x00\x76\x00"
       b"{'descr': '|u1', 'fortran_order': False, 'shape': (5, 7, 4)}").ljust(127) + b"\n"
IMAGE_BYTES = len(NPY) + HEIGHT * ROW
CLEAR_FILES = (("receipt", "receipt.json", "rhi-readback/3", MAX_METADATA_BYTES),
               ("recipe", "recipe.json", "clear-recipe/1", MAX_METADATA_BYTES),
               ("native", "native.log", "readback-log/1", MAX_PAYLOAD_BYTES),
               ("red", "red.npy", "npy/1.0", IMAGE_BYTES),
               ("cyan", "cyan.npy", "npy/1.0", IMAGE_BYTES))


def require(condition, message):
    if not condition:
        raise ValueError(message)


def same(actual, expected, name):
    # Distinguish true, 1.0 and 1 in typed fields.
    require(json.dumps(actual, sort_keys=True, allow_nan=False) ==
            json.dumps(expected, sort_keys=True, allow_nan=False), "Mismatch in " + name)


def unique(pairs):
    result = {}
    for name, value in pairs:
        require(name not in result, "Duplicate JSON member")
        result[name] = value
    return result


def integer(token):
    require(len(token) <= 20 and token != "-0", "Invalid JSON integer")
    value = int(token)
    require(-2**63 <= value < 2**64, "JSON integer out of range")
    return value


def real(token):
    value = float(token)
    require(math.isfinite(value), "Non-finite JSON number")
    return value


DECODER = json.JSONDecoder(object_pairs_hook=unique, parse_int=integer, parse_float=real,
                           parse_constant=real)
STRUCTURE = re.compile(r'"[^"\\]*"|[{}\[\],"]')
EMPTY = re.compile(r'[ \t\r\n]*[}\]]')
SURROGATE = re.compile(r'[\ud800-\udfff]')


def decode(data, *, measurement=False):
    # Bound the tree before json allocates it. Each nonempty container contributes its
    # first child, each comma one more. Keys aren't values. Leave syntax to the decoder.
    text = data.decode("utf-8")
    del data
    values = 1
    position = depth = members = 0
    while match := STRUCTURE.search(text, position):
        start, position = match.span()
        token = text[start]
        if token == '"':
            if position == start + 1:  # Escaped string: skip it with the JSON string parser.
                string, position = DECODER.raw_decode(text, start)
                require(not SURROGATE.search(string), "Invalid JSON surrogate")
            continue
        if token in '}]':
            depth -= 1
            continue
        if token in '{[':
            depth += 1
            require(depth <= MAX_DEPTH, "Excessive JSON nesting")
            if measurement and depth == 2:
                # The only top-level report array is the fixed set of members.
                members = 1 if token == '[' else 0
            if EMPTY.match(text, position):
                continue
        elif depth == 2 and members:
            members += 1
            require(members <= MAX_MEMBERS, "Too many measurement members")
        values += 1
        require(values <= MAX_VALUES, "Too many JSON values")
    return DECODER.decode(text)


def not_reparse_point(info):
    return not getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT


def read(path, limit, *, entry=False):
    info = path.lstat()
    require(stat.S_ISREG(info.st_mode) and not_reparse_point(info)
            and 0 < info.st_size <= limit, "Missing, linked or oversized file " + path.name)
    if info.st_nlink != 1:
        # Publication may have stopped before unlinking the temporary name.
        require(entry and info.st_nlink == 2, "Unexpected hard link " + path.name)
        pending = path.with_name("manifest.pending").lstat()
        require(stat.S_ISREG(pending.st_mode) and not_reparse_point(pending)
                and os.path.samestat(info, pending), "Unexpected manifest link")
    with path.open("rb") as stream:
        data = stream.read(info.st_size)
        require(len(data) == info.st_size and not stream.read(1), "File changed during read")
    return data


def digest(data):
    return hashlib.sha256(data).hexdigest()


def manifest_bytes(root):
    info = root.lstat()
    require(stat.S_ISDIR(info.st_mode) and not_reparse_point(info), "Invalid package directory")
    return read(root / "manifest.json", MAX_METADATA_BYTES, entry=True)


def parse_manifest(data):
    manifest = decode(data)
    require(manifest["format"] == "origo.capture/1", "Unsupported capture format")
    require(re.fullmatch("[0-9a-f]{32}", manifest["packageId"]), "Invalid package identity")
    return manifest


def load_manifest(root):
    return parse_manifest(manifest_bytes(root))


def inventory(root, manifest, roles):
    files = {}
    expected = []
    # Only open known basenames, even if a manifest supplies an absolute or escaping path.
    for key, name, encoding, limit in roles:
        data = read(root / name, limit)
        files[key] = data
        expected.append(dict(id=key, path=name, encoding=encoding, bytes=str(len(data)),
                             sha256=digest(data)))
    same(manifest["artifacts"], expected, "artifact paths, lengths, encodings or hashes")
    return files


def check_source(report, recipe, text, strict):
    same(report["schemaVersion"], 3, "source version")
    same(report["readbackExitCode"], 0, "readback process")
    same(report["recipe"], dict(version=1, fixture="offscreen-clear/v1", sha256=RECIPE_SHA256),
         "recipe binding")
    same(report["setup"], recipe["setup"], "setup")
    device = report["device"]
    backend = device["backendKind"]
    require(backend in ("vulkan", "d3d12") and
            device["executionPath"] == report["executionPath"] == "manual", "Execution path")
    same(device["queueIndex"], 0, "queue")
    luid, uuid = device["luid"], device["uuid"]
    if backend == "vulkan":
        require(re.fullmatch(r"[0-9a-f]{8}(?:-[0-9a-f]{4}){3}-[0-9a-f]{12}", uuid), "UUID")
    if backend == "d3d12" or luid is not None:
        require(re.fullmatch("[0-9a-f]{16}", luid), "LUID")
    request = report["requestedAdapter"]
    require(request == "auto" or (uuid and request == uuid) or (luid and request == "luid:" + luid),
            "Requested adapter differs from native device")
    build = report["build"]
    require(build["executable"] and re.fullmatch("[0-9a-f]{64}", build["sha256"]), "Invalid build")
    native = [line.split(" ", 1)[1] for line in text.splitlines() if line.startswith("ORIGO_READBACK ")]
    same(native[0], " ".join(("device", backend, build["configuration"], uuid or "-", luid or "-",
                              device["name"])), "native device")
    details = {"runtime": {}, "detail": {}, "driver": {}}
    for line in native[1:-2]:
        group, key, value = line.split(" ", 2)
        require(key not in details[group], "Duplicate native metadata")
        details[group][key] = value
    for group, field in (("runtime", "instanceBackend"), ("detail", "backend"), ("driver", "driver")):
        same(device.get(field, {}), details[group], field)
    same(report["loader"]["log"], "loader.log" if backend == "vulkan" else "d3d12.log", "native log")
    check_validation(backend, text, report["validation"], strict=strict, clear=True)
    return native[-2:]


def check_validation(backend, text, validation, *, strict, clear):
    check_teardown(text)
    if validation == {"mode": "not-required", "status": "not-checked"}:
        require(not strict, "Strict validation evidence required")
        if backend == "vulkan":
            check_diagnostics(text)
        return
    if backend == "vulkan":
        observed = dict(mode="sync", status="passed", observedDeviceLayers=check_layers(text, "sync"))
    else:
        # Only the clear fixture allows the optimized clear value warning.
        observed = d3d12_evidence(text) if clear else d3d12_evidence(text, allowed_warnings=())
    require(observed["status"] == "passed", observed.get("error", "Native validation failed"))
    same(validation, observed, "native validation")


def pixels(data, record, backend, index, point, offset, pitch, alignment):
    require(all(type(n) is int for n in (offset, pitch, alignment)) and
            0 < alignment <= 0xffffffff and not alignment & (alignment - 1) and
            0 <= offset < 2**64 and ROW <= pitch <= 0xffffffff and not pitch % alignment,
            "Invalid layout")
    if backend == "vulkan":
        require(not offset % 4 and not pitch % 4, "Vulkan texel alignment")
    else:
        require(offset and not offset % 512 and not pitch % 256, "D3D12 placed footprint")
    prefix = f"frame {index} {point} {WIDTH} {HEIGHT} RGBA8_UNORM {offset} {pitch} "
    require(record.startswith(prefix), "Native submission or layout mismatch")
    raw = bytes.fromhex(record[len(prefix):])
    require(offset + (HEIGHT - 1) * pitch + ROW <= len(raw), "Native range overflow")
    compact = b"".join(raw[start:start+ROW] for start in (offset + row*pitch for row in range(HEIGHT)))
    require(data == NPY + compact, "NPY header, shape, length or native pixel mismatch")
    return compact


def verify_clear(root, manifest, strict):
    files = inventory(root, manifest, CLEAR_FILES)
    same(manifest.get("cutoffDomain", "graphics-point"), "graphics-point", "clear cutoff domain")
    same(manifest["run"], dict(scope="import", id=digest(files["receipt"])), "run identity")
    for key in ("receipt", "recipe", "native"):
        same(manifest[key], key, key + " reference")
    same(manifest["layout"], dict(format="RGBA8_UNORM", type="|u1", shape=[HEIGHT, WIDTH, 4],
                                  order="C", rowBytes=ROW, origin="top-left", range="full",
                                  colorSpace="linear"), "compact texture layout")
    require(digest(files["recipe"]) == RECIPE_SHA256, "Unrecognized red/cyan recipe")
    recipe = decode(files["recipe"])
    report = decode(files["receipt"])
    for key in ("device", "build", "requestedAdapter", "validation"):
        same(manifest[key], report[key], key)
    native = check_source(report, recipe, files["native"].decode("utf-8", errors="replace"), strict)
    require(len(report["frames"]) == len(manifest["evidence"]) == len(COLORS), "Missing frame")
    previous = 0
    results = []
    for i, (name, expected) in enumerate(COLORS):
        frame = report["frames"][i]
        same(frame["clear"], recipe["steps"][i]["clear"], "clear command")
        require(frame["id"] == name and frame["artifact"] == name + ".npy", "Invalid frame binding")
        completion = frame["completion"]
        point = completion["value"]
        require(completion["queue"] == "graphics" and type(point) is int and previous < point < 2**64,
                "Invalid graphics point")
        previous = point
        offset, pitch = frame["offsetBytes"], frame["rowPitchBytes"]
        rgba = pixels(files[name], native[i], report["device"]["backendKind"], i, point,
                      offset, pitch, report["rowAlignment"])
        wrong = [j for j in range(WIDTH*HEIGHT) if rgba[4*j:4*j+4] != bytes(expected)]
        count = WIDTH * HEIGHT - len(wrong)
        comparison = dict(expectedRGBA8=expected, total=WIDTH*HEIGHT, matched=count)
        if wrong:
            j = wrong[0]
            comparison["firstMismatch"] = dict(x=j % WIDTH, y=j // WIDTH,
                                                actualRGBA8=list(rgba[4*j:4*j+4]))
        same(frame["comparison"], comparison, name + " comparison")
        same(manifest["evidence"][i], dict(id="readback-"+name, target="offscreen.color/1",
             step=name, source="gpu-readback", queue="graphics", point=str(point), artifact=name,
             offsetBytes=str(offset), rowPitchBytes=str(pitch), execution="complete",
             acquisition="available", coverage="complete",
             verification="content-error" if wrong else "passed"), name + " evidence")
        results.append(dict(step=name, point=str(point), **comparison))
    same(manifest["cutoff"], str(previous), "cutoff")
    passed = all("firstMismatch" not in item for item in results)
    require(report["status"] == ("passed" if passed else "failed") and
            (passed or report["stage"] == "cyan: compare" and "firstMismatch" not in results[0]),
            "Incorrect source status")
    return dict(packageId=manifest["packageId"], run=manifest["run"], device=report["device"]["name"],
                backend=report["device"]["backendKind"], validation=report["validation"]["mode"],
                cutoff=str(previous), evidence="complete", pixelsPassed=passed, frames=results)


def member_set_digest(rows):
    # verify() has checked canonical decimals, uniqueness and graph/operation identities.
    result = hashlib.sha256()
    for row in sorted(rows, key=lambda item: int(item["operation"])):
        scene, output = row["sceneGraph"], row["outputGraph"]
        fields = (row["run"], row["dictionary"], row["operation"], row["step"],
                  scene["graph"], scene["submission"], output["graph"], output["submission"])
        result.update((",".join(fields) + "\n").encode("ascii"))
    return result.hexdigest()


# Only forward summary fields covered by the independent recomputation.
DISTRIBUTIONS = {"cpuNs", "sceneNs", "outputNs", "effectiveItems", "sceneNsPerEffectiveItem"}
SUMMARY_FIELDS = DISTRIBUTIONS | {
    "method", "members", "states", "zeroWorkExcluded", "sceneAndWork", "missingRequired",
    "excluded", "pendingAtCutoff", "businessValid", "complete", "stop", "success",
}
RANK_FIELDS = {"count", "p50", "p50Operation", "p95", "p95Operation", "max", "maxOperation"}


def check_report_shape(header, rows, summary):
    require(header["schema"] == MEASUREMENT_SCHEMA,
            "Unsupported measurement schema: packages require " + MEASUREMENT_SCHEMA)
    require(isinstance(rows, list) and len(rows) <= MAX_MEMBERS, "Invalid measurement member array")
    require(header["deadlineMs"] is None or measurement.uint(header["deadlineMs"]) < 2**32,
            "Invalid deadline")
    workload = header["workload"]
    if workload["event"] == "viewer-window":
        measurement.number(workload["workBudgetBytes"])
        require(all(measurement.uint(n) < 2**32 for n in workload["extent"]), "Invalid extent")
    elif workload["event"] == "courtyard-benchmark":
        for name in ("schemaVersion", "warmup", "frames", "outputSlots", "workBudgetBytes",
                     "workBudgetGroups", "firstSequence", "lastSequence", "firstScenePoint",
                     "lastOutputPoint", "draws", "triangles", "tableBytes", "composites",
                     "observations", "budgetFull", "submittedNs", "completedNs", "collectedNs"):
            measurement.uint(workload[name])
    # These fixed capacities and widths belong to the exported v3 records. Check them
    # before the offline verifier allocates per-scope or per-timestamp working arrays.
    for row in rows:
        require(len(row["scopes"]) <= MAX_SCOPES and len(row["counters"]) <= MAX_COUNTERS,
                "Too many CPU records")
        if "workload" in row:
            require(measurement.text(row["workload"]), "Invalid member workload")
        for graph in (row["sceneGraph"], row["outputGraph"]):
            require(measurement.uint(graph["queue"]) < 2**32
                    and measurement.uint(graph.get("validBits", 0)) < 2**32
                    and measurement.uint(graph.get("passCount", 0)) <= MAX_TIMED_PASSES
                    and len(graph.get("ticks", ())) <= MAX_TICKS,
                    "Invalid graph queue or timing capacity")
        require(row["sceneGraph"]["point"] != "0" or row["work"]["state"] != "pending-at-cutoff",
                "Pending work without a submission")
    require(summary.keys() == SUMMARY_FIELDS, "Invalid measurement summary fields")
    for name in DISTRIBUTIONS:
        distribution = summary[name]
        require(distribution.keys() == (RANK_FIELDS if distribution["count"] else {"count"}),
                "Invalid distribution fields: " + name)


def verify_measurement(root, manifest):
    document = decode(inventory(root, manifest, MEASUREMENT_FILES)["report"], measurement=True)
    header, rows, summary = document["header"], document["members"], document["summary"]
    check_report_shape(header, rows, summary)
    # The return value is a list of courtyard records, not a measurement verdict.
    measurement.verify(document)
    same(manifest["run"], dict(scope="native", id=header["run"]), "measurement run")
    same(manifest["cutoffDomain"], "history-position", "measurement cutoff domain")
    same(manifest["cutoff"], header["cutoff"], "measurement cutoff")
    window = dict(dictionary=header["dictionary"], host=header["host"], mode=header["mode"],
                  anchor=header["anchor"], targetMembers=header["target"], members=len(rows),
                  memberSetSha256=member_set_digest(rows), stop=summary["stop"])
    same(manifest["evidence"], [dict(id="window", target="measurement.window/1", artifact="report",
                                     **window)], "measurement window evidence")
    result = dict(packageId=manifest["packageId"], profile=manifest["profile"], run=manifest["run"],
                  cutoffDomain=manifest["cutoffDomain"], cutoff=header["cutoff"], **window)
    result.update(summary)
    if header["workload"]["event"] == "viewer-window":
        result["windowConditions"] = measurement.window_conditions(header["workload"])
    return result


def word(value):
    require(type(value) is int and 0 <= value < 2**32, "Invalid Detailed uint32")
    return value


def vector(values, size, *, position=False):
    require(type(values) is list and len(values) == size, "Invalid Detailed vector length")
    for value in values:
        if position and isinstance(value, dict):
            exponent = 0x7f800000
            require(len(value) == 1 and word(value["fp32Bits"]) & exponent == exponent,
                    "Invalid non-finite coordinate")
        else:
            measurement.finite(value)


def check_delivery(document):
    from courtyard_reference import FIXED, INSTANCES, SHOTS
    device, receipt, work = (document[k] for k in ("device", "receipt", "work"))
    require(document["schema"] == DETAILED_SCHEMA and document["shot"] in SHOTS
            and device["event"] == "device" and measurement.text(device["adapter"]["name"])
            and device["binding"] == {"vulkan": "VulkanMutableV1", "d3d12": "D3d12DirectV1"}[device["backend"]],
            "Invalid Viewer Detailed source")
    require(receipt["geometryWorkStatus"] == "Submitted" and receipt["queue"] == "graphics"
            and receipt["inspection"] == "Detailed" and receipt["frustumCulling"] is True
            and work["event"] == "geometry-work", "Expected a submitted Detailed observation")
    identities = ("scene", "revision", "sequence", "point", "colorRevision", "outputSubmissionPoint")
    for key in identities:
        require(measurement.uint(receipt[key]) > 0, "Missing submission identity")
    require(receipt["outputSubmissionPoint"] > receipt["point"], "Invalid output point")
    for key in (*identities, "queue", "inspection", "frustumCulling", "extent", "worldToView",
                "verticalFovRadians", "nearPlaneMeters", "clearColor", "directionalLight", "light"):
        same(work[key], receipt[key], key)
    same(work["extent"], [960, 720], "courtyard extent")
    vector(work["worldToView"], 16)
    vector(work["worldToClip"], 16)
    vector(work["clearColor"], 4)
    vector(work["light"]["towardLight"], 3)
    require(work["directionalLight"] is True and 0 < measurement.finite(work["verticalFovRadians"]) / 2 < math.pi / 2
            and measurement.finite(work["nearPlaneMeters"]) > 0, "Invalid courtyard view")
    for key in ("intensity", "ambient"):
        measurement.finite(work["light"][key])
    verify_projection(work)
    capacity = word(work["capacity"])
    limit = receipt["requestedCapacity"]
    require(word(work["materialMapCapacity"]) == len(FIXED) and capacity <= len(FIXED)
            and capacity == (len(FIXED) if limit is None else word(limit)), "Wrong capacity")
    rejected = "error" in work
    counts = ("testedInstances", "passedInstances", "requestedCount", "effectiveCount",
              "droppedCount", "overflow", "invalidInputs", "invalidWorkItems", "numericFallbacks")
    require(("evidence" in work) == ("failure" in work) == rejected, "Invalid failure branch")
    if rejected:
        issue = work["failure"]
        require(measurement.text(work["error"]) and measurement.text(issue["resource"])
                and measurement.text(issue["field"])
                and not any(k in work for k in (*ARRAYS, *counts, "observedSequence")),
                "Missing or ambiguous producer rejection")
        measurement.uint(issue["actual"])
        measurement.uint(issue["expected"])
        resource, field = issue["resource"], issue["field"]
        eligible = {"status", "unknownStatus", "unwrittenTail", "padding0", "padding1",
                    "materialGeneration", "geometrySlot", "materialSlot", "mapSlot", *ITEM_FIELDS}
        if "itemIndex" in issue:
            require(word(issue["itemIndex"]) < capacity and (
                (resource == "checks" and field in eligible) or
                (resource == "list" and field == "unwrittenTail")), "Invalid indexed failure")
        else:
            require((resource, field) in (("counts", "invalidInputs"), ("diagnostics", "invalidWorkItems")),
                    "Failure is not eligible for Detailed evidence")
    data = work["evidence"] if rejected else work
    same(data["observedSequence"], receipt["sequence"], "GPU sequence")
    for key in counts:
        word(data[key])
    tested, passed, requested = (data[k] for k in counts[:3])
    effective = min(requested, capacity)
    require(tested + data["invalidInputs"] <= len(INSTANCES) and data["numericFallbacks"] <= passed <= tested
            and passed <= requested <= len(FIXED) and bool(passed) == bool(requested)
            and data["effectiveCount"] == effective and data["droppedCount"] == requested - effective
            and data["overflow"] == int(requested > capacity) and data["invalidWorkItems"] <= effective,
            "Invalid count structure")
    for key in ARRAYS:
        rows = data[key]
        require(type(rows) is list and len(rows) == (len(FIXED) if key == "fixed" else capacity),
                "Incomplete Detailed array")
        for row in rows:
            for field in CHECK_FIELDS if key == "checks" else ITEM_FIELDS:
                word(row[field])
            if key == "checks":
                for field in POSITIONS:
                    vector(row[field], 4, position=True)
    return data, dict(id="detailed", target="geometry.detailed/1", artifact="work",
                      shot=document["shot"], backend=device["backend"], queue="graphics",
                      **{k: str(receipt[k]) for k in identities}, materialMapCapacity=len(FIXED),
                      capacity=capacity, requestedCount=requested, effectiveCount=effective,
                      droppedCount=requested - effective, producerRejected=rejected)


def verify_detailed(root, manifest):
    require(VIEWER, "Cannot verify viewer-detailed/1 without the Viewer courtyard rules")
    from courtyard_reference import FIXED, verify_courtyard_data

    payload = inventory(root, manifest, DETAILED_FILES)["work"]
    document = decode(payload)
    data, entry = check_delivery(document)
    same(manifest["run"], dict(scope="import", id=digest(payload)), "Detailed source")
    same(manifest["cutoffDomain"], "scene-sequence", "Detailed cutoff domain")
    same(manifest["cutoff"], entry["sequence"], "Detailed cutoff")
    same(manifest["evidence"], [entry], "Detailed evidence")
    result = dict(packageId=manifest["packageId"], profile=manifest["profile"], run=manifest["run"],
                  cutoffDomain=manifest["cutoffDomain"], cutoff=manifest["cutoff"],
                  device=document["device"]["adapter"]["name"], **entry)
    # A complete, correctly attributed delivery can still demonstrate a producer or content error.
    result["success"] = False
    if entry["producerRejected"]:
        result["failure"] = document["work"]["failure"]
        result["error"] = document["work"]["error"]
    try:
        require(not any(data[k] for k in ("invalidInputs", "invalidWorkItems", "numericFallbacks")),
                "Unexpected courtyard diagnostics")
        require(all(type(v) is not dict for check in data["checks"] for key in POSITIONS
                    for v in check[key]), "Non-finite consumer position")
        verify_details(data, len(FIXED), entry["capacity"], {})
        verify_courtyard_data(data, entry["shot"])
    except ValueError as error:
        result["contentError"] = str(error)
    else:
        result["success"] = not entry["producerRejected"]
    return result


def execution_bytes(directory, manifest):
    extended = manifest["profile"] == "execution-snapshot/2"
    schema = verify_snapshot.SCENE_SCHEMA if extended else verify_snapshot.SCHEMA
    roles = (("execution", "execution.json", schema, MAX_METADATA_BYTES),)
    return inventory(directory, manifest, roles)["execution"]


def read_execution(directory, manifest):
    return verify_snapshot.verify(decode(execution_bytes(directory, manifest)), manifest, same)


REPORT_BYTES = 16 * 1024
REPORT_FIELD_BYTES = 1024
REPORT_FIELDS = ("author", "ruleVersion", "finding", "limits", "nextExperiment")


def read_selection(path):
    ref = decode(read(path, REPORT_BYTES))
    if ref["schema"] == "origo.viewer-live/1":
        require(ref["status"] == "ok" and ref["restricted"] is False and
                ref["application"] == "viewer" and ref["run"] == ref["selection"]["primary"]["run"],
                "Expected a successful shared selection reply")
        ref = ref["selection"]
    return ref


def check_selection(ref, doc):
    verify_snapshot.decimal(ref["revision"], positive=True)
    output = doc["output"] and doc["output"]["id"]
    require(doc["publication"] and (ref["focus"] == "primary" or ref["focus"] == "output" and output),
            "Missing publication or selected graph")
    section = doc.get("scene", {}).get("section")
    if section:
        section = {k: section["binding"][k] for k in ("instance", "geometry", "section")}
    same(ref, dict(schema="origo.selection/1", revision=ref["revision"], primary=doc["primary"]["id"],
                   publication=doc["publication"], output=output, focus=ref["focus"], section=section),
         "selection and frozen evidence")


class SelectedSnapshot(NamedTuple):
    directory: Path
    selection: dict
    source: dict
    result: dict
    entry: bytes
    data: bytes


def selected_snapshot(directory, ref):
    # Validate precisely the bytes we will copy. No path comes from the report.
    entry = manifest_bytes(directory)
    manifest = parse_manifest(entry)
    require(manifest["profile"] in ("execution-snapshot/1", "execution-snapshot/2"),
            "Expected an execution snapshot")
    data = execution_bytes(directory, manifest)
    result = verify_snapshot.verify(decode(data), manifest, same)
    check_selection(ref, result["execution"])
    source = dict(packageId=manifest["packageId"], profile=manifest["profile"], evidenceId="snapshot",
                  manifestSha256=digest(entry), cutoffDomain=manifest["cutoffDomain"], cutoff=manifest["cutoff"])
    return SelectedSnapshot(directory, ref, source, result, entry, data)


def report_document(snapshot, report):
    for key in REPORT_FIELDS:
        text = report[key]
        require(isinstance(text, str) and text.strip(" ") and len(text.encode("utf-8")) <= REPORT_FIELD_BYTES
                and not re.search(r"[\x00-\x1f\x7f]", text), "Invalid report field " + key)
    return dict(schema="origo.investigation/1", source=snapshot.source, selection=snapshot.selection,
                **{key: report[key] for key in REPORT_FIELDS})


def write_investigation(snapshot, parent, fields):
    report = report_document(snapshot, fields)
    encoded = (json.dumps(report, ensure_ascii=False) + "\n").encode("utf-8")
    require(len(encoded) <= REPORT_BYTES, "Oversized report")
    ref = snapshot.selection
    name = f"origo-report-{ref['primary']['run']}-{ref['revision']}"
    root = parent / name
    require(snapshot.directory.resolve() not in root.resolve().parents, "Report inside source package")
    root.mkdir()
    evidence = root / "evidence"
    evidence.mkdir()
    for path, content in ((evidence / "execution.json", snapshot.data), (evidence / "manifest.json", snapshot.entry),
                          (root / "report.json", encoded)):
        with path.open("xb") as stream:
            stream.write(content)
    return dict(reportDirectory=name, investigation=report)


def investigation(args):
    if args.open_report:
        info = args.directory.lstat()
        require(stat.S_ISDIR(info.st_mode) and not_reparse_point(info), "Invalid report directory")
        report = decode(read(args.directory / "report.json", REPORT_BYTES))
        ref = report["selection"]
        if args.selection:
            same(ref, read_selection(args.selection), "requested selection")
        snapshot = selected_snapshot(args.directory / "evidence", ref)
        same(report, report_document(snapshot, report), "investigation report")
        return dict(snapshot.result, investigation=report)
    else:
        snapshot = selected_snapshot(args.directory, read_selection(args.selection))
        fields = {key: getattr(args, key) for key in REPORT_FIELDS}
        return dict(snapshot.result, **write_investigation(snapshot, args.write_report, fields))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path)
    parser.add_argument("--strict-validation", action="store_true",
                        help="require native validation evidence (offscreen-clear/1 only)")
    parser.add_argument("--override-history", nargs="+", type=Path,
                        help="subsequent static-section snapshots, one override per publication")
    actions = parser.add_mutually_exclusive_group()
    actions.add_argument("--write-report", type=Path, metavar="PARENT",
                         help="return a report and a verified snapshot copy under PARENT")
    actions.add_argument("--open-report", action="store_true", help="verify a portable investigation")
    parser.add_argument("--selection", type=Path, help="saved selection or JSON shared reply")
    parser.add_argument("--author")
    parser.add_argument("--rule-version", dest="ruleVersion")
    parser.add_argument("--finding")
    parser.add_argument("--limits")
    parser.add_argument("--next-experiment", dest="nextExperiment")
    args = parser.parse_args()
    fields = [getattr(args, key) is not None for key in REPORT_FIELDS]
    if args.write_report and not (args.selection and all(fields)):
        parser.error("writing requires a selection, author, rule version, finding, limits and next experiment")
    if not args.write_report and (any(fields) or args.selection and not args.open_report):
        parser.error("unexpected investigation arguments")
    if (args.write_report or args.open_report) and (args.strict_validation or args.override_history):
        parser.error("incompatible investigation options")
    start = time.perf_counter_ns()
    stage = "manifest"
    try:
        if args.write_report or args.open_report:
            stage = "investigation"
            result = investigation(args)
            result["verifyUs"] = (time.perf_counter_ns() - start) // 1000
            print(json.dumps(result))
            return 0
        manifest = load_manifest(args.directory)
        if args.override_history:
            require(manifest["profile"] == "execution-snapshot/2", "Expected a scene checkpoint")
        if manifest["profile"] == "offscreen-clear/1":
            stage = "clear"
            result = verify_clear(args.directory, manifest, args.strict_validation)
            passed = result["pixelsPassed"]
        elif manifest["profile"] == "measurement-window/1":
            if args.strict_validation:
                parser.error("--strict-validation applies to offscreen-clear/1, not measurement-window/1")
            stage = "measurement"
            result = verify_measurement(args.directory, manifest)
            passed = result["success"]
        elif manifest["profile"] in ("execution-snapshot/1", "execution-snapshot/2"):
            if args.strict_validation:
                parser.error("--strict-validation applies to offscreen-clear/1 only")
            stage = "snapshot"
            result = read_execution(args.directory, manifest)
            if args.override_history:
                reports = [result]
                for path in args.override_history:
                    entry = load_manifest(path)
                    require(entry["profile"] == "execution-snapshot/2", "Expected a scene snapshot")
                    reports.append(read_execution(path, entry))
                result["overrideHistory"] = verify_snapshot.override_history(reports)
            # Missing deliveries at a valid cutoff are facts, not corrupted evidence.
            passed = True
        elif manifest["profile"] == "viewer-detailed/1":
            if args.strict_validation:
                parser.error("--strict-validation applies to offscreen-clear/1 only")
            stage = "detailed"
            result = verify_detailed(args.directory, manifest)
            passed = result["success"]
        else:
            raise ValueError("Unsupported capture profile")
    except (OSError, ValueError, LookupError, TypeError, AttributeError, RecursionError) as error:
        print(f"Rejected package ({stage}): {error}", file=sys.stderr)
        return 1
    result["verifyUs"] = (time.perf_counter_ns() - start) // 1000
    print(json.dumps(result))
    return 0 if passed else 3


if __name__ == "__main__":
    sys.exit(main())
