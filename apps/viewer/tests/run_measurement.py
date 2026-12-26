"""Recompute measurement coverage, ranks and execution identities from frozen members."""

import argparse
from collections import Counter
import copy
import json
import math
from pathlib import Path
import subprocess
import tempfile


# Keep --report usable with just this file, a report and the Python standard library.
def require(condition, message):
    if not condition:
        raise ValueError(message)


def number(value):
    require(isinstance(value, str) and value.isascii() and value.isdecimal()
            and str(int(value)) == value and int(value) < 2**64, "expected exact unsigned decimal")
    return int(value)


def uint(value):
    require(type(value) is int and 0 <= value < 2**64, "expected unsigned integer")
    return value


def finite(value):
    require(type(value) in (int, float) and math.isfinite(value), "expected finite number")
    return value


def text(value):
    return isinstance(value, str) and bool(value.strip())


NO_SCOPE = 2**32 - 1
NS_PER_SECOND = 1_000_000_000
SCHEMAS = ("origo.measurement/1", "origo.measurement/2", "origo.measurement/3")
ATTEMPTS = {"started", "recorded", "rejected", "cancelled", "submitted", "unknown"}
TIMING_MODES = {"off", "graph", "selected", "all"}
# TimingIssue is the numeric admission code on the wire. Read/decode failures are separate.
ADMISSION = ("none", "unsupported", "missing-pass", "limit", "busy", "allocation", "backend", "stopped")
CPU_TYPES = {"scope": ({"ticks"}, {"distribution"}), "count": ({"uint64"}, {"sum"}),
             "gauge": ({"uint64", "int64", "double"}, {"distribution", "last", "peak"}),
             "flag": ({"bool"}, {"raw"})}
GPU_FAILURES = {"read-backend", "read-invalid-usage", "read-device-lost", "read-execution-unknown",
                "read-out-of-descriptors", "decode-invalid-clock", "decode-mismatched-recording",
                "decode-invalid-range", "decode-ambiguous-wrap", "decode-name-too-long"}
MISSING = {"not-built", "unsupported", "rejected", "budget-full", "pending-at-cutoff",
           "read-failed", "invalid-identity", "failed-validation", "timed-out", "cancelled"}
CLOCK_FIELDS = {"stage", "validBits", "ticksPerSecond", "nanosecondsPerTick", "upperBoundNs"}


def native_definitions(version):
    """Independent catalog of Viewer definitions. Lookup by key, never by registration order."""
    scopes = {"viewer": "operation scene output edit wait poll ui", "render": "freeze build compile",
              "rendergraph": "record submit"}
    catalog = {key: (owner, 1, "scope", "tick") for owner, names in scopes.items() for key in names.split()}
    commands = "passes draws dispatches barriers dispatchGroups bufferCopyBytes"
    gauges = {"requestedEntries", "freeEntries", "largestFreeRange", "failedSection", "failureKind"}
    counters = {
        "work": ("instanceSlots dirtyInstances mapInstanceSlots mapSections rasterSlots enabledInstances "
                 "rasterSections findVisits mergeVisits statsVisits sectionVisits overrideChecks allocations "
                 "allocatedEntries resizes releases retiredEntries reclaimedEntries releaseReferenceVisits "
                 "editAttempts failedEdits requestedEntries freeEntries largestFreeRange failedSection failureKind"),
        "publication": "uploadBytes instanceUploads geometryTableUploads materialUploads mapUploads",
        "raster": ("draws triangles geometryUploads geometryUploadBytes geometrySectionBytes "
                   "geometryPaddingBytes geometryDirectoryBytes geometryClearBytes geometryClearDispatches"),
        "graph": commands + " baseBarriers resolvedBarriers",
        "output": commands,
    }
    revised = {"work.mapSections", "work.rasterSections", "graph.barriers", "output.barriers"}
    if version == 3:
        revised.update(("work.mergeVisits", "work.reclaimedEntries", "work.releaseReferenceVisits"))
    for group, names in counters.items():
        owner = "rendergraph" if group in ("graph", "output") else "render"
        for name in names.split():
            key = group + "." + name
            catalog[key] = (owner, 2 if key in revised else 1, "gauge" if name in gauges else "count",
                            "B" if name.endswith("Bytes") else "items")
    return catalog


def frame_period_ns(hz):
    return (NS_PER_SECOND + hz - 1) // hz if hz else 0


WINDOW_CONDITIONS = {"framePacing", "targetHz", "vsyncRequested", "presentMode", "generation"}


def window_conditions(workload):
    # Early exports predate pacing. Later FIFO exports recorded the mode but not the request.
    if not WINDOW_CONDITIONS.intersection(workload):
        return "framePacing=unknown, targetHz=unknown, vsyncRequested=unknown, presentMode=unknown"
    mode, hz, present = workload["framePacing"], workload["targetHz"], workload["presentMode"]
    require(((mode == "fixed-rate" and 0 < uint(hz) <= NS_PER_SECOND) or (mode == "uncapped" and hz is None))
            and uint(workload["generation"]) > 0, "invalid window conditions")
    if "vsyncRequested" in workload:
        request = workload["vsyncRequested"]
        require((request, present) in (("on", "fifo"), ("off", "immediate")), "inconsistent VSync request and mode")
    else:
        require(present == "fifo", "missing VSync request for non-FIFO presentation")
        request = "unknown"
    return (f"framePacing={mode}, targetHz={hz if hz is not None else 'none'}, "
            f"vsyncRequested={request}, presentMode={present}")


def verify_source(header, rows, version):
    workload, device = header["workload"], header["device"]
    host = "viewer" if version == 1 else header["host"]
    event = workload["event"]
    require(header["mode"] in ("cpu", "graph", "selected", "all"), "unknown measurement mode")
    require(header["uint64"] == "decimal-string in members and identities"
            and ("host" in header) == (version > 1) and ("requireGpu" in header) == (version == 1),
            "inconsistent schema or integer encoding")
    require((host, event) in {("viewer", "courtyard-benchmark"), ("viewer", "viewer-window"),
                              ("fixture", "controlled")}
            and (version != 1 or event == "courtyard-benchmark"), "unknown measurement source")
    if host == "fixture":
        require(device == {"backend": "controlled"} and workload == {"event": "controlled"},
                "wrong controlled source")
        return host
    backend, adapter = device["backend"], device["adapter"]
    vulkan = backend == "vulkan"
    require(backend in ("vulkan", "d3d12") and text(adapter["name"]) and text(device["configuration"])
            and device["binding"] == ("VulkanMutableV1" if vulkan else "D3d12DirectV1"),
            "incomplete device description")
    require(device["event"] == "device" and text(device["profile"])
            and (text(adapter.get("uuid")) or text(adapter.get("luid"))), "missing adapter identity")
    driver = "driverVersionRaw" if vulkan else "driverVersion"
    require(text(adapter["details"][driver]), "missing driver version")
    if event == "courtyard-benchmark":
        require("firstMember" not in workload and not WINDOW_CONDITIONS.intersection(workload)
                and all("hostStartNs" not in r for r in rows),
                "window members in a courtyard batch")
        return host
    require("frames" not in workload and "composites" not in workload and header["deadlineMs"]
            and len(workload["extent"]) == 2 and all(uint(n) for n in workload["extent"])
            and number(workload["firstMember"]) == (number(rows[0]["operation"]) if rows else 0)
            and bool(number(workload["firstWarmup"])) == bool(header["warmed"])
            and (not rows or number(workload["firstWarmup"]) < number(workload["firstMember"])),
            "incorrect window boundary")
    window_conditions(workload)
    if "framePacing" in workload:
        period = frame_period_ns(workload["targetHz"])
        for i, row in enumerate(rows):
            require("hostStartNs" in row, "missing window operation origin")
            interval = row["hostIntervalNs"]
            if interval is None:
                # Warm-up is recorded in the same uninterrupted measurement.
                require(not i and not header["warmed"], "missing interval after a recorded operation")
            else:
                require(number(interval) >= period, "early window operation")
    scene = workload["scene"]
    require(scene in VIEWER_MAP_LIMITS
            and header["anchor"] != "independent-graph"
            and (workload["capacity"] is None or uint(workload["capacity"]) <= VIEWER_MAP_LIMITS[scene])
            and workload["inspection"] in ("None", "Statistics", "Detailed")
            and (workload["inspection"] != "None" or workload["capacity"] is None)
            and (not header["requireWork"] or (workload["inspection"] != "None"
                                              and number(workload["workBudgetBytes"]))),
            "wrong viewer window plan")
    previous = number(workload["startSequence"])
    continuous = header["anchor"] == "scene-submission"
    if continuous:
        previous += uint(header["warmed"])
        require(previous < 2**64, "viewer warm-up exceeds the publication sequence range")
    scene = None
    for row in rows:
        if not number(row["sceneGraph"]["point"]):
            continue
        current, sequence = number(row["scene"]), number(row["sequence"])
        require(current and scene in (None, current) and sequence > previous
                and (not continuous or sequence == previous + 1),
                "invalid viewer window publication sequence")
        scene, previous = current, sequence
    return host


def verify_dictionary(entries, host, version):
    require(isinstance(entries, list) and (entries or host == "fixture"), "missing dictionary")
    catalog = None if host == "fixture" else native_definitions(version)
    seen = set()
    types = []
    for entry in entries:
        require(all(text(entry[k]) for k in ("producer", "key", "unit", "source", "meaning",
                                             "domain", "availability")), "incomplete definition")
        producer, key, revision = entry["producer"], entry["key"], uint(entry["version"])
        identity = producer, key, revision
        require(0 < revision < 2**32 and identity not in seen, "duplicate or unversioned definition")
        seen.add(identity)
        if version == 3:
            allowed, aggregation = CPU_TYPES[entry["kind"]]
            require(entry["type"] in allowed and entry["aggregation"] in aggregation,
                    "incompatible definition")
            types.append(entry["type"])
        else:
            # Earlier schemas only wrote unsigned counters and CPU tick scopes.
            require(not {"type", "kind", "aggregation"}.intersection(entry), "mixed dictionary schemas")
            types.append("ticks" if entry["unit"] == "tick" else "uint64")
        if catalog is not None:
            owner, expected, kind, unit = catalog.pop(key)
            require((producer, revision, entry["unit"]) == (owner, expected, unit)
                    and entry["domain"] == "operation"
                    and types[-1] == ("ticks" if kind == "scope" else "uint64")
                    and (version != 3 or (entry["kind"] == kind
                                          and (kind != "gauge" or entry["aggregation"] == "last"))),
                    f"wrong host definition: {key}")
    require(not catalog, "incomplete host dictionary")
    return types


def verify_counter(item, value_type):
    if "unavailable" in item:
        require("value" not in item and item["unavailable"] in ("overflow", "missing"),
                "invalid unavailable counter")
        return
    value = item["value"]
    if value_type == "uint64":
        number(value)
    elif value_type == "int64":
        require(isinstance(value, str) and str(int(value)) == value and -(2**63) <= int(value) < 2**63,
                "expected exact signed decimal")
    elif value_type == "double":
        finite(value)
    else:
        require(value_type == "bool" and type(value) is bool, "expected boolean")


def verify_cpu(row, types, version):
    scopes, counters = row["scopes"], row["counters"]
    frequency = number(row["ticksPerSecond"])
    require(isinstance(scopes, list) and isinstance(counters, list) and (not scopes or frequency),
            "missing CPU clock")
    children = [0] * len(scopes)
    ends = {}
    active = []
    invalid = 0
    for index, scope in enumerate(scopes):
        require(types[uint(scope["definition"])] == "ticks", "expected scope definition")
        parent = uint(scope["parent"])
        while active and active[-1] != parent:
            active.pop()
        require(parent == NO_SCOPE or active, "invalid CPU parent or recording order")
        active.append(index)
        begin, end = number(scope["begin"]), number(scope["end"])
        valid = version == 1 or scope["validTime"]
        complete = version == 1 or scope["complete"]
        require(type(valid) is bool and type(complete) is bool, "invalid CPU flags")
        if parent != NO_SCOPE and not (valid and complete):
            require(not scopes[parent]["complete"], "incomplete subtree reported complete")
        if not valid:
            invalid += 1
            require(not row["valid"] and scope["self"] is None, "invented invalid CPU duration")
            continue
        require(begin <= end and begin >= ends.get(parent, 0), "overlapping or inverted CPU scopes")
        ends[parent] = end
        if parent != NO_SCOPE:
            outer = scopes[parent]
            if version == 1 or outer["validTime"]:
                require(number(outer["begin"]) <= begin and end <= number(outer["end"]),
                        "CPU scope outside parent")
            children[parent] += end - begin
    for index, scope in enumerate(scopes):
        if version != 1 and not (scope["complete"] and scope["validTime"]):
            require(scope["self"] is None and not row["valid"], "invented exclusive time")
        else:
            require(number(scope["end"]) - number(scope["begin"]) - children[index] == number(scope["self"]),
                    "wrong exclusive time")
    for item in counters:
        value_type = types[uint(item["definition"])]
        scope = uint(item["scope"])
        require(value_type != "ticks" and (scope == NO_SCOPE or scope < len(scopes)),
                "invalid counter definition or scope")
        require(version == 3 or "unavailable" not in item, "wrong counter encoding")
        verify_counter(item, value_type)
    if version == 3:
        sampling, diag = row["sampling"], row["diagnostics"]
        require(type(sampling["scopes"]) is type(sampling["counters"]) is bool
                and (sampling["scopes"] or not scopes) and (sampling["counters"] or not counters)
                and type(diag["invalidNesting"]) is bool, "disabled CPU channel has data")
        losses = [number(diag[k]) for k in ("droppedScopes", "droppedCounters", "invalidDefinitions",
                                            "invalidTimes")]
        reads = number(diag["clockReads"])
        require((not row["valid"] or not (any(losses) or diag["invalidNesting"]))
                and (not sampling["scopes"] or frequency)
                and ((not scopes and not counters) if diag["invalidNesting"]
                     else reads == 2 * len(scopes) and invalid == losses[-1]), "wrong CPU diagnostics")


def verify_host_timing(row, previous, version):
    if "hostStartNs" not in row:
        require("hostTiming" not in row and "hostIntervalNs" not in row, "missing host origin")
        return
    start = number(row["hostStartNs"])
    interval = row["hostIntervalNs"]
    if interval is not None:
        interval = number(interval)
        require(interval <= start, "invalid host interval")
    if previous and "hostStartNs" in previous:
        elapsed = start - number(previous["hostStartNs"])
        adjacent = number(row["step"]) == number(previous["step"]) + 1
        require(elapsed >= 0 and interval is not None and interval <= elapsed
                and (not adjacent or interval == elapsed), "wrong host start interval")
    if version == 3:
        timing = row["hostTiming"]
        spans = {k: (number(timing[k]["calls"]), number(timing[k]["ns"]))
                 for k in ("poll", "profileDelivery", "frameCheck", "presentRetry", "eventWait")}
        require(all(calls or not ns for calls, ns in spans.values())
                and number(timing["frameNotReady"]) <= spans["frameCheck"][0]
                and all(a <= b for a, b in zip(spans["profileDelivery"], spans["poll"]))
                and (interval is None or sum(v[1] for k, v in spans.items() if k != "profileDelivery") <= interval),
                "inconsistent host timing")


class QueryPages:
    def __init__(self):
        self.domains = {}
        self.pages = {}

    def reserve(self, graph, step, version):
        queue = number(graph["device"]), uint(graph["queue"])
        domain, page, generation = (number(graph[k]) for k in ("domain", "page", "generation"))
        require(domain and page and domain == self.domains.setdefault(queue, domain),
                "missing page or inconsistent queue domain")
        previous, collected = self.pages.get((queue, page), (0, 0))
        require(generation > previous and (not previous or version < 3 or 0 < collected <= step),
                "stale generation or query page still in use")
        self.pages[queue, page] = generation, number(graph["collected"])


def gpu_clock(graph, backend, version):
    bits = uint(graph["validBits"])
    frequency = number(graph["ticksPerSecond"])
    tick_ns = finite(graph["nanosecondsPerTick"])
    bound = number(graph["upperBoundNs"])
    expected = {"vulkan": "all-commands", "d3d12": "end-of-pipe"}.get(backend)
    if version == 3:
        stage = graph["stage"]
        if graph["failure"] == "decode-invalid-clock":
            require(stage in ("unknown", "all-commands", "end-of-pipe"), "unknown clock encoding")
            return None
        require(stage in ("all-commands", "end-of-pipe") and (not expected or stage == expected),
                "wrong timestamp stage")
    else:
        # Only historical controlled reports lack both a recorded stage and a real backend.
        stage = expected or ("all-commands" if tick_ns else "end-of-pipe")
    period = tick_ns if stage == "all-commands" else 1e9 / frequency
    require(0 < bits <= 64 and period > 0, "invalid timestamp clock")
    if graph["state"] == "available":
        require(float(bound) + period < (1 << bits) * period, "ambiguous clock")
    return bits, period, bound


def verify_gpu_delivery(graph, mode, step):
    state = graph["state"]
    failure = graph["failure"]
    require(failure in GPU_FAILURES if state == "read-failed" else failure == "none",
            "wrong GPU delivery failure")
    delivered = state in ("available", "read-failed", "invalid-identity")
    collected, ns = number(graph["collected"]), number(graph["collectedNs"])
    require((collected >= step and ns) if delivered else not (collected or ns),
            "wrong collection boundary")
    if "barriers" in graph:
        require(number(graph["point"]), "unsubmitted barriers")
        for key in ("base", "resolved", "recorded"):
            number(graph["barriers"][key])
    reserved = mode != "off"
    require(all((key in graph) == reserved for key in ("page", "domain", "generation", "passCount"))
            and all((key in graph) == (state in ("available", "read-failed")) for key in CLOCK_FIELDS),
            "wrong timestamp reservation or clock evidence")
    if reserved:
        count = uint(graph["passCount"])
        require((mode != "graph" or not count) and (mode != "selected" or count),
                "wrong pass reservation")


def graph_time(graph, header, step, pages, version):
    mode = header["mode"] if version == 1 else graph["actual"]
    state = graph["state"]
    if version == 3:
        verify_gpu_delivery(graph, mode, step)
    else:
        require(not {"stage", "failure", "passCount"}.intersection(graph), "mixed timing schemas")
    if state == "available" or (version == 3 and mode != "off"):
        pages.reserve(graph, step, version)
    if state in MISSING or (mode in ("off", "cpu") and state == "not-selected"):
        if version == 3 and state == "read-failed":
            gpu_clock(graph, header["device"]["backend"], version)
        require(not any(k in graph for k in ("ticks", "ns", "passes")), "missing graph reported a duration")
        return None
    require(state == "available" and mode in ("graph", "selected", "all")
            and number(graph["collected"]) >= step and number(graph["collectedNs"]) > 0,
            "missing GPU delivery")
    bits, period, bound = gpu_clock(graph, header["device"]["backend"], version)
    require(isinstance(graph["ticks"], list) and isinstance(graph["passes"], list), "invalid timing arrays")
    ticks = list(map(number, graph["ticks"]))
    count = len(graph["passes"])
    require((mode != "graph" or not count) and len(ticks) == 2 + 2 * count
            and (version != 3 or count == graph["passCount"]), "wrong pass selection")
    offsets = [(tick - ticks[0]) % (1 << bits) for tick in ticks]
    require(all(a <= b for a, b in zip(offsets, offsets[1:])), "misordered GPU intervals")
    ns = offsets[-1] * period
    require(math.isclose(ns, finite(graph["ns"])) and ns <= bound + period, "invalid graph time")
    if mode == "selected":
        require(count > 0, "empty selected pass list")
    if mode == "selected" and "targetOccurrence" in graph:
        require(count == 1, "ambiguous selected occurrence")
    seen = {}
    for i, item in enumerate(graph["passes"]):
        first = 2 * i + 1
        name = item["name"]
        require(text(name) and (uint(item["begin"]), uint(item["end"])) == (first, first + 1),
                "wrong pass interval")
        uint(item["id"])
        uint(item["occurrence"])
        require(uint(item["kind"]) in (0, 1, 2), "unknown graphics, compute or copy pass")
        if mode == "selected":
            require(name == graph["target"] and item["occurrence"] < uint(item["occurrenceCount"])
                    and item["occurrence"] == graph.get("targetOccurrence", seen.get(name, 0))
                    and (not i or item["id"] > graph["passes"][i - 1]["id"]), "wrong selected pass")
        else:
            require((item["id"], item["occurrence"]) == (i, seen.get(name, 0)), "wrong pass identity")
        seen[name] = seen.get(name, 0) + 1
        elapsed = (offsets[first + 1] - offsets[first]) * period
        require(math.isclose(elapsed, finite(item["ns"])) and item["ns"] <= ns, "wrong body time")
    if version != 1 and "targetOccurrence" not in graph:
        require(all(uint(item["occurrenceCount"]) == seen[item["name"]] for item in graph["passes"]),
                "wrong pass occurrence count")
    return ns


# Fixed courtyard: one section draw per material map entry.
COURTYARD_INSTANCES = 9
COURTYARD_SECTIONS = 25
COURTYARD_TRIANGLES = 4250
VIEWER_MAP_LIMITS = {"courtyard": COURTYARD_SECTIONS, "raster-fixture": 4}


def verify_batch(workload, rows):
    size = len(rows)
    full = sum(row["work"]["state"] == "budget-full" for row in rows)
    require(workload["schemaVersion"] == 1 and workload["warmup"] >= 2 and workload["frames"] > 0
            and workload["inspection"] in ("None", "Statistics", "Detailed")
            and (workload["capacity"] is None if workload["inspection"] == "None"
                 else uint(workload["capacity"]) <= COURTYARD_SECTIONS)
            and workload["extent"] in ([1920, 1080], [2560, 1440])
            and workload["shot"] in ("overview", "reverse", "reverse-edited"), "unknown courtyard input")
    require(workload["lastSequence"] == (number(rows[-1]["sequence"]) if size else 0)
            and workload["lastOutputPoint"] == (number(rows[-1]["outputGraph"]["point"]) if size else 0)
            and workload["draws"] == COURTYARD_SECTIONS * size
            and workload["triangles"] == COURTYARD_TRIANGLES * size
            and workload["tableBytes"] == 0 and workload["budgetFull"] == full
            and workload["observations"] + full == (0 if workload["inspection"] == "None" else size)
            and 0 <= workload["submittedNs"] <= workload["completedNs"] <= workload["collectedNs"],
            "incorrect batch totals or host clock boundaries")


def verify_courtyard(header, rows, require_scene, require_output):
    mode = header["mode"]
    workload = header["workload"]
    require(mode in ("cpu", "graph", "all") and header["anchor"] == "scene-submission"
            and header["warmed"] <= workload["warmup"]
            and (header["schema"] == "origo.measurement/1" or uint(workload["workPollInterval"]) == 1)
            and require_scene == require_output == (mode != "cpu")
            and header["requireWork"] == (workload["inspection"] != "None"), "wrong measurement contract")
    verify_batch(workload, rows)
    require(header["target"] == workload["frames"] and len(rows) == workload["composites"]
            and (not rows or header["warmed"] == workload["warmup"])
            and number(header["snapshotBytes"]) <= number(header["budgetBytes"]) // 2,
            "incorrect courtyard window")
    detailed = workload["inspection"] == "Detailed"
    require(workload["compactShaders"] is header["requireWork"] and workload["detailedShaders"] is detailed
            and workload["workBudgetGroups"] == 2 and workload["outputSlots"] == 2,
            "work shader selection or outstanding depth changed")
    # Nine instances with 25 map entries. The three compact metadata records
    # use 16 bytes each. Each detailed list item adds a 96-byte consumer check.
    dispatches, copy_bytes = (3, 48) if header["requireWork"] else (0, 0)
    if detailed:
        dispatches += 4 if workload["capacity"] else 2
        copy_bytes += COURTYARD_SECTIONS * 16 + workload["capacity"] * (16 + 96)
    require(workload["workBudgetBytes"] >= 2 * copy_bytes, "insufficient readback budget")
    definitions = header["definitions"]
    released = 0
    waits = 0
    business = []
    for i, row in enumerate(rows):
        sequence = workload["firstSequence"] + i
        step = number(row["step"])
        require(number(row["scene"]) == number(rows[0]["scene"]) > 0
                and number(row["revision"]) == number(rows[0]["revision"]) > 0
                and number(row["configuration"]) == 1 and step == number(row["sequence"]) == sequence
                and sequence == header["warmed"] + i + 1, "membership shifted or belongs to another run")
        scene, output = row["sceneGraph"], row["outputGraph"]
        point = number(scene["point"])
        require(point == number(row["producerPoint"]) == workload["firstScenePoint"] + 2 * i
                and number(output["point"]) == point + 1 and row["presentation"] == "offscreen"
                and number(row["color"]) == number(row["producerColor"]) > 0
                and all(row[key] == workload[key] for key in
                        ("worldToView", "extent", "verticalFovRadians", "nearPlaneMeters")), "wrong output producer")
        names = [definitions[s["definition"]]["key"] for s in row["scopes"]]
        require(names.count("submit") == names.count("record") == 2, "wrong CPU coverage")
        if "reuseWaitPoint" in row:
            wait = number(row["reuseWaitPoint"])
            prior = i - workload["outputSlots"]
            require(names.count("wait") == bool(wait)
                    and (not wait or (prior >= 0 and wait == number(rows[prior]["outputGraph"]["point"]))),
                    "wrong slot reuse wait")
            waits += bool(wait)
        counters = {definitions[item["definition"]]["key"]: number(item["value"]) for item in row["counters"]}
        require(len(counters) == len(row["counters"])
                and counters["publication.uploadBytes"] == number(row["tableBytes"]) == 0
                and list(map(number, row["tableCounts"])) == [0] * 4
                and counters["raster.draws"] == number(row["draws"]) == counters["graph.draws"] == COURTYARD_SECTIONS
                and counters["raster.triangles"] == number(row["triangles"]) == COURTYARD_TRIANGLES
                and counters["output.draws"] == 1 and counters["graph.dispatches"] == dispatches
                and counters["graph.bufferCopyBytes"] == (0 if row["work"]["state"] == "budget-full" else copy_bytes),
                "unexpected publication, draw, dispatch or copy counts")
        work = row["work"]
        has_work = work["state"] == "available"
        if has_work:
            require(header["requireWork"] and work["tested"] == work["passed"] == COURTYARD_INSTANCES
                    and work["requested"] == COURTYARD_SECTIONS
                    and work["effective"] == min(COURTYARD_SECTIONS, workload["capacity"])
                    and not work["invalidWorkItems"] and not work["invalidInputs"]
                    and not work["numericFallbacks"], "wrong work")
        elif header["requireWork"]:
            require(work["state"] in MISSING and (work["evidence"] or "effective" not in work),
                    "missing work reported a count")
        else:
            require(work["state"] == "not-selected" and "effective" not in work, "invented work")
        # A color revision is local to a reused texture. Validate the import within
        # each run, then compare only logical work across independently scheduled runs.
        # Each publication releases nine references. Completed uses retire on Poll,
        # so one of the two frame slots may still be outstanding at the next boundary.
        visits = counters.pop("work.releaseReferenceVisits")
        batches, remainder = divmod(visits, COURTYARD_INSTANCES)
        require(not remainder and 1 <= batches <= 1 + workload["outputSlots"],
                "invalid courtyard reference release count")
        released += batches
        require(max(1, 2 * i) <= released <= 2 * i + 1, "missing or repeated release")
        # No captures in this workload. A new transient has no previous accesses.
        # Check actual calls against this recording's resolved synchronization,
        # and compare the plan before incorporating pool history across runs.
        require(counters.pop("graph.barriers") == counters.pop("graph.resolvedBarriers")
                and counters["graph.baseBarriers"] > 0, "recorded barriers disagree with the plan")
        business.append((row["sequence"], row["scene"], row["revision"], counters))
    if header["schema"] == "origo.measurement/3":
        require(waits == uint(workload["reuseWaits"]), "wrong reuse wait total")
    return business


def verify_submission(graph, ids, points, header, version, role):
    point = number(graph["point"])
    device, queue = number(graph["device"]), uint(graph["queue"])
    state = graph["state"]
    if version != 1:
        require(graph["attempt"] in ATTEMPTS
                and (graph["attempt"] == "submitted") == bool(point), "wrong submission status")
        requested, actual = graph["requested"], graph["actual"]
        mode = "off" if header["mode"] == "cpu" else header["mode"]
        issue = ADMISSION[uint(graph["issue"])]
        require(requested in TIMING_MODES and actual in TIMING_MODES, "unknown timing mode")
        if requested == "selected":
            require(text(graph["target"]), "missing timing target")
            if "targetOccurrence" in graph:
                uint(graph["targetOccurrence"])
        else:
            require("target" not in graph and "targetOccurrence" not in graph, "invented timing target")
        if point:
            if header["host"] != "fixture" or version == 3:
                optional = mode == "selected" or header["host"] == "fixture"
                require(requested == mode or (optional and requested == "off"),
                        "request disagrees with the measurement plan")
            if actual != "off":
                require(requested == actual or (header["host"] == "fixture" and actual == "graph"
                                                 and requested in ("selected", "all")
                                                 and issue in ("missing-pass", "limit")), "invalid timing fallback")
                require(state in ("available", "read-failed", "invalid-identity", "pending-at-cutoff",
                                  "cancelled", "timed-out"), "invalid timed graph state")
            else:
                require(state not in ("available", "pending-at-cutoff", "read-failed")
                        and (requested == "off") == (state == "not-selected"), "wrong inactive timing state")
            if version == 3:
                require((issue == "none") == (actual == requested)
                        and (issue != "missing-pass" or requested == "selected"), "wrong timing admission")
                if actual == "off":
                    expected = {"none": "not-selected", "unsupported": "unsupported", "busy": "budget-full"}
                    require(state == expected.get(issue, "rejected"), "wrong timing refusal")
        else:
            require(actual == "off" and issue == "none", "unsubmitted timing reservation")
    if point:
        require(device and queue and point > points.get((device, queue), 0), "stale or reused queue point")
        points[device, queue] = point
        for kind in ("graph", "submission"):
            value = number(graph[kind])
            # Native hosts share one ID allocator. Controlled submissions may use role-local IDs.
            key = (role, kind, value) if role else value
            require(value and key not in ids, "duplicate execution")
            ids.add(key)
    else:
        require(not device and not queue and state not in ("available", "pending-at-cutoff"),
                "unsubmitted graph timed")
        number(graph["graph"])
        number(graph["submission"])
    return point


def verify_identity(row, header, ids, points, version, host):
    operation = number(row["operation"])
    require(operation and operation not in ids and row["run"] == header["run"]
            and row["dictionary"] == header["dictionary"], "wrong operation identity")
    ids.add(operation)
    scene, output = row["sceneGraph"], row["outputGraph"]
    primary = verify_submission(scene, ids, points, header, version, "primary" if host == "fixture" else None)
    presented = verify_submission(output, ids, points, header, version, "output" if host == "fixture" else None)
    anchors = {"operation": True, "scene-submission": primary and number(row["sequence"]),
               "output-submission": presented, "independent-graph": primary and not number(row["scene"])}
    require(anchors.get(header["anchor"]), "wrong member anchor")
    require(row["presentation"] in ("no-output", "offscreen", "pending", "presented",
                                    "suboptimal", "out-of-date", "failed")
            and (row["presentation"] != "no-output") == bool(presented), "wrong presentation")
    if version != 1:
        require(row["attempt"] in ATTEMPTS
                and (row["attempt"] == "submitted") == bool(primary or presented), "invalid attempt")
        require(row["acquireSkip"] in ("none", "not-ready", "timeout", "out-of-date")
                and (not presented or row["acquireSkip"] == "none"), "invalid acquisition")
    producer, color = number(row["producerPoint"]), number(row["producerColor"])
    if presented and primary and not (row["presentation"] == "failed" and not producer):
        require(producer == primary and color == number(row["color"])
                and scene["device"] == output["device"] and scene["queue"] == output["queue"]
                and primary < presented, "wrong output producer")
    else:
        require(not producer and not color, "invented producer")
    return operation


def verify_viewer_counts(work, workload):
    passed, requested = work["passed"], work["requested"]
    scene = workload["scene"] if workload["event"] == "viewer-window" else "courtyard"
    require(requested <= VIEWER_MAP_LIMITS[scene], "viewer work request exceeds the material map")
    # The default list covers the entire material map, so it cannot truncate.
    capacity = workload["capacity"]
    effective = requested if capacity is None else min(requested, capacity)
    require(work["numericFallbacks"] <= passed <= requested and bool(passed) == bool(requested)
            and not work["invalidInputs"] and work["effective"] == effective
            and work["dropped"] == requested - effective and work["overflow"] == int(requested > effective),
            "inconsistent viewer work counts")


def verify_native_member(row, header, version):
    definitions = header["definitions"]
    workload = header["workload"]
    scene, output, work = row["sceneGraph"], row["outputGraph"], row["work"]
    if row["valid"]:
        require(row["scopes"] and definitions[row["scopes"][0]["definition"]]["key"] == "operation"
                and all(s["parent"] != NO_SCOPE for s in row["scopes"][1:]), "missing operation scope")
    counters = {definitions[c["definition"]]["key"]: c.get("value") for c in row["counters"]}
    require(len(counters) == len(row["counters"]), "duplicate host counter")
    for graph, required in ((scene, "requireSceneTime"), (output, "requireOutputTime")):
        if not number(graph["point"]):
            continue
        require(graph["device"] == "1" and graph["queue"] == 1, "wrong device generation or queue")
        if version > 1 and header[required]:
            require(graph["requested"] != "off", "required graph timing disabled")
        if version == 3:
            require("barriers" in graph, "missing command counts")
    if version == 3:
        require(row["sampling"] == {"scopes": True, "counters": True}, "wrong host sampling")
    if number(scene["point"]):
        require(number(row["scene"]) and number(row["sequence"]) and number(row["color"]),
                "missing viewer publication")
        if row["valid"]:
            require(counters["raster.draws"] == row["draws"] and counters["raster.triangles"] == row["triangles"]
                    and counters["publication.uploadBytes"] == row["tableBytes"], "wrong viewer totals")
        if version == 3:
            require(work["detailed"] == (workload["inspection"] == "Detailed")
                    and work["frustumCulling"] == (workload["inspection"] != "None")
                    and (work["state"] == "not-selected") == (workload["inspection"] == "None"),
                    "work selection disagrees with the measurement")
            if work["capacity"] is not None or (workload["event"] == "viewer-window"
                                                and workload["inspection"] != "None"):
                require(work["capacity"] == workload["capacity"], "wrong work capacity")
            if work["state"] == "available":
                verify_viewer_counts(work, workload)
    else:
        require(not row["valid"] and not number(output["point"]) and row["acquireSkip"] == "none"
                and all(row[key] == "0" for key in ("scene", "sequence", "revision", "color"))
                and work["state"] == "not-selected"
                and (version < 3 or (work["capacity"] is None and not work["detailed"]
                                     and not work["frustumCulling"])),
                "viewer operation without a scene submission has publication evidence")
    for graph, channel in ((scene, "graph"), (output, "output")):
        if not number(graph["point"]) or not row["valid"]:
            continue
        if version == 3:
            require(graph["barriers"]["recorded"] == counters[channel + ".barriers"],
                    "wrong recorded barrier count")
            if channel == "graph":
                require(graph["barriers"]["base"] == counters["graph.baseBarriers"]
                        and graph["barriers"]["resolved"] == counters["graph.resolvedBarriers"],
                        "wrong barrier plan")
        if graph["state"] == "available" and graph.get("actual", header["mode"]) == "all":
            require(len(graph["passes"]) == number(counters[channel + ".passes"]), "missing pass")
    if workload["event"] != "courtyard-benchmark":
        require("hostStartNs" in row and row["presentation"] != "offscreen"
                and (version < 3 or row["reuseWaitPoint"] == "0")
                and (not number(scene["point"]) or row["extent"] == workload["extent"]),
                "wrong window member")


def verify_work_record(work, step, version):
    available = work["state"] == "available"
    evidence = work["evidence"]
    require(type(evidence) is bool and (not evidence or work["state"] == "failed-validation")
            and (available or work["state"] in MISSING or work["state"] == "not-selected"),
            "unknown work state or invalid evidence")
    if version == 3:
        require(type(work["detailed"]) is type(work["frustumCulling"]) is bool
                and (work["capacity"] is None or uint(work["capacity"]) < 2**32), "wrong work request")
    collected, ns = number(work["collected"]), number(work["collectedNs"])
    if available or evidence or work["state"] in ("invalid-identity", "read-failed", "failed-validation"):
        require(collected >= step and ns, "incorrect work delivery")
    else:
        require(not collected and not ns, "invented work delivery")
    fields = ("tested", "passed", "requested", "effective", "dropped", "invalidWorkItems",
              "invalidInputs", "numericFallbacks", "overflow")
    if available or evidence:
        require(all(uint(work[key]) < 2**32 for key in fields), "invalid work counts")
    else:
        require(not any(key in work for key in fields), "invented work")
    if available:
        require(work["passed"] <= work["tested"] and work["effective"] + work["dropped"] == work["requested"]
                and (work.get("capacity") is None or work["effective"] <= work["capacity"])
                and work["overflow"] == bool(work["dropped"]) and not work["invalidWorkItems"],
                "incorrect work delivery")
    return available


def verify_ranks(summary, samples, legacy):
    for name, values in samples.items():
        values.sort()  # (value, operation), independent of JSON member order
        actual = summary[name]
        require(uint(actual["count"]) == len(values), "wrong denominator")
        for field, rank in (("p50", 50), ("p95", 95), ("max", 100)):
            key = field + "Operation"
            if not values:
                require(field not in actual and key not in actual, "empty distribution has a value")
                continue
            value, op = values[(len(values) * rank + 99) // 100 - 1]
            require(math.isclose(finite(actual[field]), value), name)
            if not legacy:
                require(number(actual[key]) == op, "wrong ranked member")


def verify(document):
    try:
        return verify_report(document)
    except (KeyError, IndexError, TypeError, AttributeError, ArithmeticError) as error:
        raise ValueError(f"invalid measurement field: {error}") from error


def verify_plan(header, summary, rows, version):
    stop, count = summary["stop"], uint(header["target"])
    require(0 < count and len(rows) == uint(summary["members"]) <= count and summary["method"] == "nearest-rank"
            and uint(header["attempts"]) == uint(header["warmed"]) + len(rows) + uint(header["failedAttempts"])
            and (header["deadlineMs"] is None or uint(header["deadlineMs"]) > 0)
            and (stop != "deadline" or header["deadlineMs"])
            and stop in ("complete", "deadline", "stopped", "attempt-limit", "configuration-changed")
            and (stop != "complete" or len(rows) == count), "wrong membership")
    require(number(header["run"]) and number(header["dictionary"]) and number(header["cutoff"]) >= len(rows)
            and 0 < number(header["snapshotBytes"]) <= number(header["budgetBytes"])
            and header["cpuClock"] == "steady" and header["collectionClock"] == "steady-ns",
            "incorrect source, budget or clock domain")
    if version == 1:
        require_scene = require_output = header["requireGpu"]
    else:
        require_scene, require_output = header["requireSceneTime"], header["requireOutputTime"]
        require((not number(header["failedTicks"]) or header["failedAttempts"]) and header["anchor"] in
                ("operation", "scene-submission", "output-submission", "independent-graph")
                and header["warmed"] <= uint(header["warmup"])
                and (not rows or header["warmed"] == header["warmup"])
                and uint(header["maxAttempts"]) >= header["warmup"] + count
                and header["attempts"] <= header["maxAttempts"]
                and (stop != "attempt-limit" or header["attempts"] == header["maxAttempts"]),
                "invalid measurement plan")
        if header["workload"]["event"] == "courtyard-benchmark":
            require(header["warmup"] == header["workload"]["warmup"], "wrong courtyard warmup")
    require(type(require_scene) is type(require_output) is type(header["requireWork"]) is bool
            and (header["mode"] != "cpu" or not (require_scene or require_output)), "invalid requirements")
    return require_scene, require_output


def verify_member_fields(row, previous, version):
    require(type(row["valid"]) is bool and number(row["configuration"])
            and (not previous or row["configuration"] == previous["configuration"])
            and number(row["step"]) > (number(previous["step"]) if previous else 0),
            "invalid member configuration or step")
    for key in ("scene", "sequence", "revision", "color", "draws", "triangles", "tableBytes"):
        number(row[key])
    require(isinstance(row["tableCounts"], list) and len(row["tableCounts"]) == 4
            and all(number(x) >= 0 for x in row["tableCounts"]), "wrong table counts")
    require(isinstance(row["extent"], list) and len(row["extent"]) == 2
            and all(uint(x) < 2**32 for x in row["extent"])
            and isinstance(row["worldToView"], list) and len(row["worldToView"]) == 16,
            "wrong extent or view matrix")
    for value in (*row["worldToView"], row["verticalFovRadians"], row["nearPlaneMeters"]):
        finite(value)
    if version == 3:
        number(row["reuseWaitPoint"])
    else:
        require(not {"sampling", "diagnostics", "reuseWaitPoint", "hostTiming"}.intersection(row),
                "mixed member schemas")
    verify_host_timing(row, previous, version)


def verify_report(document):
    header, summary = document["header"], document["summary"]
    require(header["schema"] in SCHEMAS, "unsupported measurement schema")
    version = SCHEMAS.index(header["schema"]) + 1
    legacy = version == 1
    require(isinstance(document["members"], list), "invalid member array")
    rows = sorted(document["members"], key=lambda row: number(row["operation"]))
    host = verify_source(header, rows, version)
    types = verify_dictionary(header["definitions"], host, version)
    require_scene, require_output = verify_plan(header, summary, rows, version)
    ids, pages, points = set(), QueryPages(), {}
    samples = {name: [] for name in ("cpuNs", "sceneNs", "outputNs", "effectiveItems", "sceneNsPerEffectiveItem")}
    joint = pending = missing = excluded = 0
    for index, row in enumerate(rows):
        op = verify_identity(row, header, ids, points, version, host)
        verify_member_fields(row, rows[index - 1] if index else None, version)
        verify_cpu(row, types, version)
        scene, output, work = row["sceneGraph"], row["outputGraph"], row["work"]
        step = number(row["step"])
        ns, out = (graph_time(g, header, step, pages, version) for g in (scene, output))
        has_work = verify_work_record(work, step, version)
        if host != "fixture":
            verify_native_member(row, header, version)
        pending += (row["presentation"] == "pending" or
                    any(g["state"] == "pending-at-cutoff" for g in (scene, output, work)))
        missing += ((require_scene and ns is None) or (require_output and out is None)
                    or (header["requireWork"] and not has_work))
        if (not row["valid"] or row["presentation"] == "failed"
                or work["state"] in ("failed-validation", "invalid-identity")):
            excluded += 1
            continue
        if row["scopes"] and number(row["ticksPerSecond"]):
            root = row["scopes"][0]
            elapsed = number(root["end"]) - number(root["begin"])
            if (root["parent"] == NO_SCOPE and elapsed >= 0
                    and (legacy or (root["complete"] and root["validTime"]))):
                samples["cpuNs"].append((elapsed * 1e9 / number(row["ticksPerSecond"]), op))
        if out is not None:
            samples["outputNs"].append((out, op))
        if ns is not None:
            samples["sceneNs"].append((ns, op))
        if has_work:
            samples["effectiveItems"].append((work["effective"], op))
            if ns is not None:
                joint += 1
                if work["effective"]:
                    samples["sceneNsPerEffectiveItem"].append((ns / work["effective"], op))
    stop = summary["stop"]
    require(stop != "complete" or not pending, "unsettled window reported completion")
    verify_ranks(summary, samples, legacy)
    complete = len(rows) == header["target"] and not missing
    success = complete and not excluded and stop == "complete"
    states = {}
    if rows:
        for label, key in (("scene", "sceneGraph"), ("output", "outputGraph"), ("work", "work")):
            states[label] = Counter(r[key]["state"] for r in rows)
    require(all(type(summary[k]) is bool for k in ("complete", "businessValid", "success"))
            and uint(summary["sceneAndWork"]) == joint and uint(summary["pendingAtCutoff"]) == pending
            and summary["states"] == states
            and all(uint(n) for bucket in summary["states"].values() for n in bucket.values())
            and uint(summary["zeroWorkExcluded"]) == joint - len(samples["sceneNsPerEffectiveItem"])
            and uint(summary["excluded"]) == excluded and summary["businessValid"] == (not excluded)
            and summary["complete"] == complete and summary["success"] == success
            and uint(summary["missingRequired"]) == missing, "incorrect coverage or success")
    if header["workload"]["event"] == "courtyard-benchmark":
        return verify_courtyard(header, rows, require_scene, require_output)
    return []


def reject(document, change):
    altered = copy.deepcopy(document)
    change(altered)
    try:
        verify(altered)
    except ValueError:
        return
    raise AssertionError("accepted an altered measurement")


def window_negatives(doc):
    """Mutate a complete two-graph measurement after the live window has closed."""
    def reuse_points(d):
        first, second = sorted(d["members"], key=lambda row: number(row["operation"]))[:2]
        for role in ("sceneGraph", "outputGraph"):
            second[role]["point"] = first[role]["point"]
        second["producerPoint"] = first["producerPoint"]

    def rename_counter(d):
        index = d["members"][0]["counters"][0]["definition"]
        d["header"]["definitions"][index]["key"] = "work.unknown"

    def first_member(d):
        return min(d["members"], key=lambda row: number(row["operation"]))

    def early_first_member(d):
        first = first_member(d)
        first["hostIntervalNs"] = str(frame_period_ns(d["header"]["workload"]["targetHz"]) - 1)
        # Keep the spans consistent so only the pacing bound can reject the interval.
        for span in ("poll", "profileDelivery", "frameCheck", "presentRetry", "eventWait"):
            first["hostTiming"][span]["ns"] = "0"

    legacy = copy.deepcopy(doc)
    for key in WINDOW_CONDITIONS:
        legacy["header"]["workload"].pop(key)
    verify(legacy)
    require("targetHz=unknown" in window_conditions(legacy["header"]["workload"]), "assumed default rate")
    for fields in ({"framePacing": "uncapped", "targetHz": 60}, {"framePacing": "fixed-rate", "targetHz": None},
                   {"framePacing": "fixed-rate", "targetHz": 0}, {"presentMode": "invalid"}, {"generation": 0}):
        reject(doc, lambda d: d["header"]["workload"].update(fields))
    reject(doc, lambda d: d["header"]["workload"].pop("targetHz"))
    if doc["header"]["warmed"]:
        reject(doc, lambda d: first_member(d).update(hostIntervalNs=None))
    if doc["header"]["workload"]["targetHz"]:
        reject(doc, early_first_member)
    reject(doc, lambda d: d["header"]["workload"].update(framePacing="fixed-rate", targetHz=1))
    reject(doc, reuse_points)
    reject(doc, rename_counter)
    reject(doc, lambda d: d["header"].update(definitions=[]))
    reject(doc, lambda d: d["header"].update(mode="all" if d["header"]["mode"] == "graph" else "graph"))
    reject(doc, lambda d: d["header"]["workload"].update(event="courtyard-benchmark"))
    reject(doc, lambda d: d["header"]["device"]["adapter"].pop("details"))
    reject(doc, lambda d: d["members"][0]["counters"][0].update(definition=len(d["header"]["definitions"])))
    reject(doc, lambda d: d["members"][0]["scopes"][1].update(end="0"))
    reject(doc, lambda d: d["members"][0]["sceneGraph"].update(requested="off"))
    if doc["header"]["schema"] == "origo.measurement/3":
        reject(doc, lambda d: d["header"].update(schema="origo.measurement/2"))
        reject(doc, lambda d: d["members"][0].pop("hostTiming"))
        reject(doc, lambda d: d["members"][0]["outputGraph"].pop("barriers"))


def negatives(doc):
    # Adjacent 64-bit keys collapse to the same number in a double-only reader.
    exact = copy.deepcopy(doc)
    exact["header"]["run"] = "9007199254740993"
    for row in exact["members"]:
        row["run"] = exact["header"]["run"]
    verify(json.loads(json.dumps(exact)))
    if doc["header"]["schema"] == "origo.measurement/3":
        reject(doc, lambda d: d["members"][0].update(reuseWaitPoint=d["members"][0]["producerPoint"]))
        reject(doc, lambda d: d["members"][0]["sceneGraph"]["barriers"].update(base="0"))
        reject(doc, lambda d: d["members"][0]["work"].update(frustumCulling=not d["header"]["requireWork"]))

    def wrong_barrier(d):
        definitions = d["header"]["definitions"]
        item = next(c for c in d["members"][0]["counters"]
                    if definitions[c["definition"]]["key"] == "graph.barriers")
        item["value"] = str(number(item["value"]) + 1)

    first = exact["members"][0]
    reject(exact, wrong_barrier)
    reject(exact, lambda d: d["members"][0].update(run="9007199254740992"))
    reject(exact, lambda d: d["members"][0].update(operation=d["members"][1]["operation"]))
    reject(exact, lambda d: d["members"][0].update(producerPoint=first["outputGraph"]["point"]))
    reject(exact, lambda d: d["members"][0].update(revision=str(number(first["revision"]) + 1)))
    reject(exact, lambda d: d["members"][0]["scopes"][0].update(self="9007199254740993"))
    reject(exact, lambda d: d["members"][0]["sceneGraph"]["passes"][0].update(end=4))
    reject(exact, lambda d: d["members"][0]["sceneGraph"].update(state="unsupported"))
    reject(exact, lambda d: d["members"][0]["sceneGraph"].update(domain="0"))
    reject(exact, lambda d: d["summary"].update(sceneAndWork=d["summary"]["sceneAndWork"] + 1))
    reject(exact, lambda d: d["summary"].update(stop="deadline"))
    reject(exact, lambda d: d["header"]["workload"].update(lastOutputPoint=0))
    reject(exact, lambda d: d["header"]["workload"].update(event="viewer-window"))
    reject(exact, lambda d: d["header"]["workload"].update(vsyncRequested="on"))
    reject(exact, lambda d: d["header"]["definitions"][0].update(producer="other"))
    reject(exact, lambda d: d["header"]["definitions"][0].update(version=99))
    reject(exact, lambda d: d["header"].pop("device"))


def check_limits(base, env, root, args):
    from viewer_test_support import validation_evidence

    for name, options in (("deadline", ["--profile-deadline-ms", "1"]),
                          ("budget", ["--profile-budget", "1"]), ("write", [])):
        path = root / ("absent" if name == "write" else ".") / (name + ".json")
        frames = "300" if name == "deadline" else "2"
        command = base + ["--measure-offscreen", "all", "2", frames, "1080", str(path)] + options
        result = subprocess.run(command, capture_output=True, env=env, timeout=90)
        text = "\n".join((result.stdout + b"\n" + result.stderr).decode("utf-8", "replace").splitlines())
        (root / (name + ".log")).write_text(text, encoding="utf-8")
        validation_evidence(text, args.backend, args.strict_validation)
        require(result.returncode == 1 and "Origo Viewer:" in text, f"expected controlled {name} failure")
        if name == "deadline":
            doc = json.loads(path.read_text(encoding="utf-8"))
            verify(doc)
            require(doc["summary"]["stop"] == "deadline" and not doc["summary"]["success"],
                    "expired measurement reported success")
        else:
            require(not path.exists() and "measurement-export" not in text, "published a failed export")
            require(("storage budget" in text) if name == "budget" else ("courtyard-benchmark" in text),
                    "failed at the wrong boundary")


def check_window(base, env, root, args, adapter):
    from run_window_check import Driver
    from viewer_test_support import validation_evidence, verify_conditions, verify_device, verify_work

    path = root / "window.log"
    command = base + ["--profile-window", "all", "--window-diagnostics",
                      "--work-budget", "3248", "--work-poll-interval", "2"]
    if args.window_fps is not None:
        command.extend(("--window-fps", args.window_fps))
    if args.vsync is not None:
        command.extend(("--vsync", args.vsync))
    with path.open("wb") as log, path.open("rb") as reader:
        process = subprocess.Popen(command, stdout=log, stderr=subprocess.STDOUT, env=env)
        try:
            driver = Driver(process, reader, False)
            driver.wait("window", driver.window.find)

            def presented(start):
                # Fixed shots have no overlay draws.
                return driver.wait("presented courtyard", lambda: driver.event(
                    "window-output", start, lambda row: row["status"] in ("presented", "suboptimal")))

            first = presented(0)
            driver.wait("deferred work", lambda: driver.event(
                "window-publication", match=lambda row: row["geometryWorkStatus"] == "BudgetFull"))
            driver.window.minimize()
            driver.wait("minimized", lambda: driver.event("minimized"))
            idle = driver.wait("settled while minimized", lambda: driver.event("profile-idle"))
            require(not idle["pending"] and not idle["workPending"], "idle with outstanding work")
            start = len(driver.records)
            driver.window.restore()
            driver.wait("restored", lambda: driver.event("restored", start))
            require(presented(start)["generation"] > first["generation"], "swapchain not rebuilt")
            driver.wait_frames(len(driver.records), "restore")
            driver.finish()
        finally:
            if process.poll() is None:
                process.kill()
                process.wait()
    validation_evidence(path.read_text(encoding="utf-8", errors="replace"), args.backend, args.strict_validation)
    records = driver.records
    begin, end = (records.index(driver.event(kind)) for kind in ("minimized", "restored"))
    require(not any(r["event"] in ("window-publication", "window-output") for r in records[begin:end]),
            "submitted while minimized")
    verify_device(driver.event("device"), args.backend, adapter)
    verify_conditions(records, args.window_fps, vsync=args.vsync)
    verify_work(records, args.work)
    publications = {r["sequence"]: r for r in records if r["event"] == "window-publication"}
    outputs = {r["sceneSubmissionSequence"]: r for r in records if r["event"] == "window-output"}
    rows = [r for r in records if r["event"] == "window-profile"]
    settlement, = [r for r in records if r["event"] == "profile-settlement"]
    require(rows and not settlement["pending"] and settlement["retained"] == len(rows)
            and len({r["operation"] for r in rows}) == len(rows)
            and len({r["run"] for r in rows}) == 1, "incorrect shutdown history")
    if rows[0]["operation"] == 1:
        require(rows[0]["hostIntervalNs"] is None, "invented first host interval")
    for row in rows:
        require((row["eventWaits"] > 0 or row["eventWaits"] == row["eventWaitNs"] == 0)
                and row["frameNotReady"] <= row["frameChecks"], "invalid event or slot accounting")
    hz = 0 if args.window_fps == "uncapped" else int(args.window_fps or 60)
    period = frame_period_ns(hz)
    for previous, row in zip(rows, rows[1:]):
        elapsed = row["hostStartNs"] - previous["hostStartNs"]
        measured = sum(row[k] for k in ("pollNs", "presentRetryNs", "frameCheckNs", "eventWaitNs"))
        require(elapsed == row["hostIntervalNs"] and 0 <= measured <= elapsed,
                "host interval or pre-operation accounting mismatch")
        # Restore resets the pacer. Compare only operations on the same swapchain generation.
        prior = outputs.get(previous["sequence"])
        current = outputs.get(row["sequence"])
        if prior and current and prior["generation"] == current["generation"]:
            require(elapsed >= period, "frame started before the configured limit")
    require(any(row["pollCalls"] for row in rows), "missing host collection")
    observed = [row for row in rows if row["sequence"]]
    require(observed and [r["sequence"] for r in observed] == sorted(publications)[-len(observed):],
            "profile lost the latest publications")
    for row in observed:
        publication = publications[row["sequence"]]
        output = outputs.get(row["sequence"])
        require(not row["pending"] and row["scenePoint"] == publication["point"]
                and row["workAvailable"] == (publication["geometryWorkStatus"] == "Submitted")
                and row["workBudgetFull"] == (publication["geometryWorkStatus"] == "BudgetFull")
                and row["outputPoint"] == (output["outputSubmissionPoint"] if output else 0)
                and row["producerPoint"] == (row["scenePoint"] if output else 0)
                and row["colorRevision"] == (publication["colorRevision"] if output else 0),
                "window profile lost the producer or work association")
    require(any(r["sceneTimed"] and r["outputTimed"] for r in observed), "no timed output pair")
    last_pair = next(row for row in reversed(observed) if row["outputPoint"])
    require(last_pair["sceneGraphRetained"] and last_pair["outputGraphRetained"]
            and last_pair["sceneGraphBytes"] > 0 and last_pair["outputGraphBytes"] > 0
            and sum(row["sceneGraphRetained"] + row["outputGraphRetained"] for row in rows) <= 8,
            "graph retention lost the latest pair or exceeded its slot budget")
    print("Window minimized, restored and closed with", len(rows), "settled records")


def run(args, root):
    from viewer_test_support import PREFIX, validation_environment, validation_evidence, work_request

    env = validation_environment(args.backend, args.strict_validation)
    base = [str(args.viewer), "--backend", args.backend, "--courtyard-shot", "overview"]
    if args.work != "none":
        base += ["--geometry-work", args.work]
    selected = args.adapter
    if selected:
        base += ["--adapter", selected]
    baseline = None
    business = None
    runs = set()
    for mode in ("off", "cpu", "graph", "all"):
        path = root / (mode + ".json")
        opt = ["--benchmark-offscreen"] if mode == "off" else ["--measure-offscreen", mode]
        command = base + opt + ["2", str(args.frames), "1080"] + ([] if mode == "off" else [str(path)])
        proc = subprocess.run(command, capture_output=True, env=env, timeout=90)
        text = "\n".join((proc.stdout + b"\n" + proc.stderr).decode("utf-8", "replace").splitlines())
        (root / (mode + ".log")).write_text(text, encoding="utf-8")
        if proc.returncode == 77 and not args.strict_validation and not args.adapter:
            return 77
        require(proc.returncode == 0, text[-1500:])
        validation_evidence(text, args.backend, args.strict_validation)
        events = [json.loads(line[len(PREFIX):]) for line in text.splitlines() if line.startswith(PREFIX)]
        expected = ["device", "courtyard-benchmark"]
        if mode != "off":
            expected.append("measurement-export")
        require([e["event"] for e in events] == [*expected, "complete"] and events[-1]["status"] == "passed",
                "unexpected events or incomplete shutdown")
        device, info = events[:2]
        adapter = device["adapter"]
        require(device["backend"] == args.backend and (not args.adapter or args.adapter in
                (adapter.get("luid"), adapter.get("uuid"))), "wrong adapter")
        if not selected:
            selected = adapter.get("luid") or adapter["uuid"]
            base += ["--adapter", selected]
        inspection, capacity = work_request(args.work, COURTYARD_SECTIONS) if args.work != "none" else ("None", None)
        require(info["warmup"] == 2 and info["frames"] == info["composites"] == args.frames
                and info["shot"] == "overview" and info["extent"] == [1920, 1080]
                and (info["inspection"], info["capacity"]) == (inspection, capacity), "wrong workload")
        facts = {k: v for k, v in info.items() if k not in ("completedNs", "collectedNs", "submittedNs", "reuseWaits")}
        if mode == "off":
            baseline = device, facts
            require(not path.exists(), "off exported")
        else:
            require((device, facts) == baseline, "workload diverged")
            require(events[2]["success"] and events[2]["members"] == args.frames
                    and events[2]["exportNs"] >= 0, "missing export accounting")
            doc = json.loads(path.read_text(encoding="utf-8"))
            run_id = number(doc["header"]["run"])
            require(run_id not in runs and doc["summary"]["success"], "reused run or incomplete report")
            runs.add(run_id)
            require(doc["header"]["schema"] == "origo.measurement/3" and doc["header"]["host"] == "viewer"
                    and doc["header"]["device"] == device and doc["header"]["workload"] == info
                    and doc["header"]["mode"] == mode, "report belongs to another workload")
            doc["members"].reverse()
            found = verify(doc)
            if business is None:
                business = found
            require(found == business, "GPU instrumentation changed commands or counters")
            if mode == "all":
                negatives(doc)
        print(adapter["name"], mode, args.frames, "passed")
    if args.limits:
        check_limits(base, env, root, args)
    if args.window:
        check_window(base, env, root, args, selected)
    return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    choose = parser.add_mutually_exclusive_group(required=True)
    choose.add_argument("--viewer", type=Path)
    choose.add_argument("--report", type=Path)
    parser.add_argument("--backend", choices=("vulkan", "d3d12"))
    parser.add_argument("--adapter")
    parser.add_argument("--strict-validation", action="store_true")
    parser.add_argument("--limits", action="store_true", help="exercise deadline, memory and file failures")
    parser.add_argument("--window", action="store_true", help="exercise a live Win32 window with deferred work")
    parser.add_argument("--output", type=Path)
    parser.add_argument("--window-fps", help="Viewer frame limit in Hz or uncapped for --window")
    parser.add_argument("--vsync", choices=("on", "off"), help="Viewer presentation for --window only")
    parser.add_argument("--frames", type=int, default=8)
    parser.add_argument("--work", default="detailed:auto", help="none or a Viewer --geometry-work value")
    args = parser.parse_args()
    if args.vsync is not None and (args.report or not args.window):
        parser.error("--vsync requires --viewer and --window")
    if args.report:
        try:
            require(args.report.suffix == ".json", "expected a published .json report")
            report = json.loads(args.report.read_text(encoding="utf-8"))
            verify(report)
        except (OSError, ValueError) as error:
            parser.exit(1, f"Cannot verify {args.report}: {error}\n")
        workload = report["header"]["workload"]
        if workload["event"] == "viewer-window":
            print(window_conditions(workload))
        summary = report["summary"]
        print(f"Verified {summary['members']} members; stop={summary['stop']}, success={summary['success']}")
        return 0 if summary["success"] else 1
    require(args.backend and args.frames >= 2, "expected backend and at least two measured frames")
    require(args.window or args.window_fps is None, "--window-fps requires --window")
    require(not args.window or args.work == "detailed:auto", "window check requires detailed:auto")
    if args.output:
        args.output.mkdir(parents=True, exist_ok=False)
        return run(args, args.output)
    with tempfile.TemporaryDirectory() as root:
        return run(args, Path(root))


if __name__ == "__main__":
    raise SystemExit(main())
