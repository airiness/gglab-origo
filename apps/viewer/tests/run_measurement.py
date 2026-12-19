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


MISSING = {"not-built", "unsupported", "rejected", "budget-full", "pending-at-cutoff",
           "read-failed", "invalid-identity", "failed-validation", "timed-out", "cancelled"}


def graph_time(graph, mode, step, generations):
    if mode == "cpu":
        require(graph["state"] == "not-selected", "unexpected GPU timing")
    if graph["state"] in MISSING or (mode in ("off", "cpu") and graph["state"] == "not-selected"):
        require("ticks" not in graph and "ns" not in graph, "missing graph reported a duration")
        return None
    require(mode in ("graph", "selected", "all"), "unexpected GPU time")
    require(graph["state"] == "available" and number(graph["collected"]) >= step
            and number(graph["collectedNs"]) > 0, "missing GPU delivery")
    page = number(graph["device"]), graph["queue"], number(graph["domain"]), number(graph["page"])
    generation = number(graph["generation"])
    require(generation > generations.get(page, 0), "stale query generation")
    generations[page] = generation
    ticks = list(map(number, graph["ticks"]))
    bits = graph["validBits"]
    require(0 < bits <= 64, "invalid timestamp width")
    period = graph["nanosecondsPerTick"] or 1e9 / number(graph["ticksPerSecond"])
    require(0 < period and number(graph["upperBoundNs"]) < (1 << bits) * period, "ambiguous clock")

    def elapsed(a, b):
        return ((ticks[b] - ticks[a]) % (1 << bits)) * period

    ns = elapsed(0, -1)
    require(math.isclose(ns, graph["ns"]) and ns <= number(graph["upperBoundNs"]) + period,
            "invalid graph time")
    count = len(graph["passes"])
    require((mode != "graph" or not count) and len(ticks) == 2 + 2 * count, "wrong pass selection")
    if mode == "selected" and "targetOccurrence" in graph:
        require(count == 1, "ambiguous selected occurrence")
    seen = {}
    for i, item in enumerate(graph["passes"]):
        first = 2 * i + 1
        name = item["name"]
        require((item["begin"], item["end"]) == (first, first + 1), "wrong pass interval")
        if mode == "selected":
            require(name == graph["target"] and 0 <= item["occurrence"] < item["occurrenceCount"]
                    and item["occurrence"] == graph.get("targetOccurrence", seen.get(name, 0))
                    and (not i or item["id"] > graph["passes"][i - 1]["id"]), "wrong selected pass")
        else:
            require((item["id"], item["occurrence"]) == (i, seen.get(name, 0)), "wrong pass identity")
        seen[name] = seen.get(name, 0) + 1
        require(math.isclose(elapsed(first, first + 1), item["ns"]) and item["ns"] <= ns, "wrong body time")
    return ns


def verify_batch(workload, rows):
    size = len(rows)
    full = sum(row["work"]["state"] == "budget-full" for row in rows)
    require(workload["schemaVersion"] == 1 and workload["warmup"] >= 2 and workload["frames"] > 0
            and workload["inspection"] in ("None", "Statistics", "Detailed")
            and workload["extent"] in ([1920, 1080], [2560, 1440])
            and workload["shot"] in ("overview", "reverse", "reverse-edited"), "unknown courtyard input")
    require(workload["lastSequence"] == (number(rows[-1]["sequence"]) if size else 0)
            and workload["lastOutputPoint"] == (number(rows[-1]["outputGraph"]["point"]) if size else 0)
            and workload["draws"] == 25 * size and workload["triangles"] == 4250 * size
            and workload["tableBytes"] == 0 and workload["budgetFull"] == full
            and workload["observations"] + full == (0 if workload["inspection"] == "None" else size)
            and 0 <= workload["submittedNs"] <= workload["completedNs"] <= workload["collectedNs"],
            "incorrect batch totals or host clock boundaries")


def verify_courtyard(header, rows, require_scene, require_output):
    mode = header["mode"]
    workload = header["workload"]
    require(mode in ("cpu", "graph", "all") and header["anchor"] == "scene-submission"
            and header["warmed"] <= workload["warmup"]
            and require_scene == require_output == (mode != "cpu")
            and header["requireWork"] == (workload["inspection"] != "None"), "wrong measurement contract")
    verify_batch(workload, rows)
    require(header["target"] == workload["frames"] and len(rows) == workload["composites"]
            and (not rows or header["warmed"] == workload["warmup"])
            and number(header["snapshotBytes"]) <= number(header["budgetBytes"]) // 2,
            "incorrect courtyard window")
    detailed = workload["inspection"] == "Detailed"
    require(workload["compactShaders"] == header["requireWork"] and workload["detailedShaders"] == detailed
            and workload["workBudgetGroups"] == 2 and workload["outputSlots"] == 2,
            "work shader selection or outstanding depth changed")
    # Nine instances with 25 map entries. The three compact metadata records
    # use 16 bytes each. Each detailed list item adds a 96-byte consumer check.
    dispatches, copy_bytes = (3, 48) if header["requireWork"] else (0, 0)
    if detailed:
        dispatches += 4 if workload["capacity"] else 2
        copy_bytes += 25 * 16 + workload["capacity"] * (16 + 96)
    require(workload["workBudgetBytes"] >= 2 * copy_bytes, "insufficient readback budget")
    definitions = header["definitions"]
    released = 0
    business = []
    for i, row in enumerate(rows):
        sequence = workload["firstSequence"] + i
        step = number(row["step"])
        require(row["run"] == header["run"] and row["dictionary"] == header["dictionary"]
                and number(row["scene"]) == number(rows[0]["scene"]) > 0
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
        require(all(g["device"] == "1" and g["queue"] == 1 for g in (scene, output)), "wrong queue")
        if "actual" in scene:
            expected = "off" if mode == "cpu" else mode
            for graph in (scene, output):
                require(graph["requested"] == expected and
                        (graph["state"] != "available" or graph["actual"] == expected),
                        "wrong courtyard timing selection")

        scopes = row["scopes"]
        child = [0] * len(scopes)
        names = []
        for j, scope in enumerate(scopes):
            names.append(definitions[scope["definition"]]["key"])
            parent = scope["parent"]
            first, last = number(scope["begin"]), number(scope["end"])
            require(last >= first, "inverted CPU interval")
            if j:
                require(0 <= parent < j and number(scopes[parent]["begin"]) <= first
                        and last <= number(scopes[parent]["end"]), "invalid CPU nesting")
                child[parent] += last - first
        require(names[0] == "operation" and names.count("submit") == names.count("record") == 2, "wrong CPU coverage")
        for j, scope in enumerate(scopes):
            require(number(scope["end"]) - number(scope["begin"]) - child[j] == number(scope["self"]),
                    "wrong exclusive time")
        counters = {definitions[item["definition"]]["key"]: number(item["value"]) for item in row["counters"]}
        require(len(counters) == len(row["counters"])
                and counters["publication.uploadBytes"] == number(row["tableBytes"]) == 0
                and list(map(number, row["tableCounts"])) == [0] * 4
                and counters["raster.draws"] == number(row["draws"]) == counters["graph.draws"] == 25
                and counters["raster.triangles"] == number(row["triangles"]) == 4250
                and counters["output.draws"] == 1 and counters["graph.dispatches"] == dispatches
                and counters["graph.bufferCopyBytes"] == (0 if row["work"]["state"] == "budget-full" else copy_bytes),
                "unexpected publication, draw, dispatch or copy counts")
        for graph, key in ((scene, "graph.passes"), (output, "output.passes")):
            if mode == "all" and graph["state"] == "available":
                require(len(graph["passes"]) == counters[key], "incomplete courtyard pass coverage")
        work = row["work"]
        has_work = work["state"] == "available"
        if has_work:
            require(header["requireWork"] and work["tested"] == work["passed"] == 9
                    and work["requested"] == 25 and work["effective"] == min(25, workload["capacity"])
                    and work["effective"] + work["dropped"] == 25 and work["overflow"] == bool(work["dropped"])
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
        require(visits in (9, 18, 27), "invalid courtyard reference release count")
        released += visits // 9
        require(max(1, 2 * i) <= released <= 2 * i + 1, "missing or repeated release")
        # No captures in this workload. A new transient has no previous accesses.
        # Check actual calls against this recording's resolved synchronization,
        # and compare the plan before incorporating pool history across runs.
        require(counters.pop("graph.barriers") == counters.pop("graph.resolvedBarriers")
                and counters["graph.baseBarriers"] > 0, "recorded barriers disagree with the plan")
        business.append((row["sequence"], row["scene"], row["revision"], counters))
    return business


def verify_submission(graph, ids, legacy, role):
    point = number(graph["point"])
    if not legacy:
        require(graph["attempt"] in ("started", "recorded", "rejected", "cancelled", "submitted", "unknown")
                and (graph["attempt"] == "submitted") == bool(point), "wrong submission status")
        require(graph["requested"] in ("off", "graph", "selected", "all")
                and graph["actual"] in ("off", "graph", "selected", "all"), "unknown timing mode")
    if point:
        require(number(graph["device"]) and graph["queue"] > 0, "wrong queue")
        for kind in ("graph", "submission"):
            value = number(graph[kind])
            # The courtyard uses a single ID allocator. Other hosts can have role-local IDs.
            key = (role, kind, value) if role else value
            require(value and key not in ids, "duplicate execution")
            ids.add(key)
    else:
        require(graph["state"] not in ("available", "pending-at-cutoff"), "unsubmitted graph timed")
    return point


def verify_identity(row, header, ids, legacy, courtyard):
    operation = number(row["operation"])
    require(operation and operation not in ids and row["run"] == header["run"]
            and row["dictionary"] == header["dictionary"], "wrong operation identity")
    ids.add(operation)
    scene, output = row["sceneGraph"], row["outputGraph"]
    primary = verify_submission(scene, ids, legacy, None if courtyard else "primary")
    presented = verify_submission(output, ids, legacy, None if courtyard else "output")
    anchors = {"operation": True, "scene-submission": primary and number(row["sequence"]),
               "output-submission": presented, "independent-graph": primary and not number(row["scene"])}
    require(anchors.get(header["anchor"]), "wrong member anchor")
    require(row["presentation"] in ("no-output", "offscreen", "pending", "presented",
                                    "suboptimal", "out-of-date", "failed")
            and (row["presentation"] != "no-output") == bool(presented), "wrong presentation")
    if not legacy:
        require(row["attempt"] in ("started", "recorded", "rejected", "cancelled", "submitted", "unknown")
                and (row["attempt"] == "submitted") == bool(primary or presented), "invalid attempt")
        require(row["acquireSkip"] in ("none", "not-ready", "timeout", "out-of-date")
                and (not presented or row["acquireSkip"] == "none"), "invalid acquisition")
    producer, color = number(row["producerPoint"]), number(row["producerColor"])
    if presented and primary:
        require(producer == primary and color == number(row["color"])
                and scene["device"] == output["device"] and scene["queue"] == output["queue"]
                and primary < presented, "wrong output producer")
    else:
        require(not producer and not color, "invented producer")
    return operation


def verify_ranks(summary, samples, legacy):
    for name, values in samples.items():
        values.sort()  # (value, operation), independent of JSON member order
        actual = summary[name]
        require(actual["count"] == len(values), "wrong denominator")
        for field, rank in (("p50", 50), ("p95", 95), ("max", 100)):
            key = field + "Operation"
            if not values:
                require(field not in actual and key not in actual, "empty distribution has a value")
                continue
            value, op = values[(len(values) * rank + 99) // 100 - 1]
            require(math.isclose(actual[field], value), name)
            if not legacy:
                require(number(actual[key]) == op, "wrong ranked member")


def verify(document):
    header, summary = document["header"], document["summary"]
    legacy = header["schema"] == "origo.measurement/1"
    require(legacy or header["schema"] == "origo.measurement/2", "unsupported measurement schema")
    rows = sorted(document["members"], key=lambda row: number(row["operation"]))
    stop, count = summary["stop"], header["target"]
    require(0 < count and len(rows) == summary["members"] <= count and summary["method"] == "nearest-rank"
            and header["failedAttempts"] >= 0
            and header["attempts"] == header["warmed"] + len(rows) + header["failedAttempts"]
            and stop in ("complete", "deadline", "stopped", "attempt-limit", "configuration-changed")
            and (stop != "complete" or len(rows) == count), "wrong membership")
    require(number(header["run"]) and number(header["dictionary"]) and number(header["cutoff"]) >= len(rows)
            and 0 < number(header["snapshotBytes"]) <= number(header["budgetBytes"])
            and header["cpuClock"] == "steady" and header["collectionClock"] == "steady-ns",
            "incorrect source, budget or clock domain")
    courtyard = legacy or header["workload"].get("event") == "courtyard-benchmark"
    if legacy:
        require_scene = require_output = header["requireGpu"]
    else:
        require_scene, require_output = header["requireSceneTime"], header["requireOutputTime"]
        require(header["host"] and header["anchor"] in
                ("operation", "scene-submission", "output-submission", "independent-graph")
                and 0 <= header["warmed"] <= header["warmup"]
                and (not rows or header["warmed"] == header["warmup"])
                and header["maxAttempts"] >= header["warmup"] + count
                and header["attempts"] <= header["maxAttempts"]
                and (stop != "attempt-limit" or header["attempts"] == header["maxAttempts"]),
                "invalid measurement plan")
        if courtyard:
            require(header["host"] == "viewer" and header["warmup"] == header["workload"]["warmup"],
                    "wrong courtyard source")
    business = []
    if courtyard:
        require(stop != "deadline" or header["deadlineMs"], "no deadline configured")
        business = verify_courtyard(header, rows, require_scene, require_output)

    ids, generations = set(), {}
    samples = {name: [] for name in ("cpuNs", "sceneNs", "outputNs", "effectiveItems", "sceneNsPerEffectiveItem")}
    joint = pending = missing = excluded = 0
    for row in rows:
        op = verify_identity(row, header, ids, legacy, courtyard)
        require(number(row["configuration"]) == number(rows[0]["configuration"]) > 0,
                "configuration changed within measurement")
        scene, output, work = row["sceneGraph"], row["outputGraph"], row["work"]
        step = number(row["step"])
        ns, out = (graph_time(g, header["mode"] if legacy else g["actual"], step, generations)
                   for g in (scene, output))
        has_work = work["state"] == "available"
        require(has_work or work["state"] in MISSING or work["state"] == "not-selected", "unknown work state")
        if has_work:
            require(number(work["collected"]) >= step and number(work["collectedNs"])
                    and 0 <= work["effective"] <= work["requested"]
                    and work["effective"] + work["dropped"] == work["requested"], "incorrect work delivery")
        else:
            require(work["evidence"] or "effective" not in work, "invented work")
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
            if (root["parent"] == 2**32 - 1 and elapsed >= 0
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
    require(stop != "complete" or not pending, "unsettled window reported completion")
    verify_ranks(summary, samples, legacy)
    complete = len(rows) == count and not missing
    success = complete and not excluded and stop == "complete"
    states = {}
    if rows:
        for label, key in (("scene", "sceneGraph"), ("output", "outputGraph"), ("work", "work")):
            states[label] = Counter(r[key]["state"] for r in rows)
    require(summary["sceneAndWork"] == joint and summary["pendingAtCutoff"] == pending
            and summary["states"] == states and summary["zeroWorkExcluded"] == joint - len(samples["sceneNsPerEffectiveItem"])
            and summary["excluded"] == excluded and summary["businessValid"] == (not excluded)
            and summary["complete"] == complete and summary["success"] == success
            and summary["missingRequired"] == missing, "incorrect coverage or success")
    return business


def negatives(doc):
    # Adjacent 64-bit keys collapse to the same number in a double-only reader.
    exact = copy.deepcopy(doc)
    exact["header"]["run"] = "9007199254740993"
    for row in exact["members"]:
        row["run"] = exact["header"]["run"]
    verify(json.loads(json.dumps(exact)))
    for key in ("point", "scope", "summary", "interval", "identity", "missing", "cutoff", "run",
                "barrier", "batch", "revision"):
        changed = copy.deepcopy(exact)
        first = changed["members"][0]
        if key == "point":
            first["producerPoint"] = first["outputGraph"]["point"]
        elif key == "scope":
            first["scopes"][0]["self"] = "9007199254740993"
        elif key == "summary":
            changed["summary"]["sceneAndWork"] += 1
        elif key == "interval":
            first["sceneGraph"]["passes"][0]["end"] += 2
        elif key == "missing":
            first["sceneGraph"] = {**first["sceneGraph"], "state": "unsupported"}
        elif key == "cutoff":
            changed["summary"]["stop"] = "deadline"
        elif key == "run":
            first["run"] = "9007199254740992"
        elif key == "batch":
            changed["header"]["workload"]["lastOutputPoint"] += 1
        elif key == "revision":
            first["revision"] = str(number(first["revision"]) + 1)
        elif key == "barrier":
            definitions = changed["header"]["definitions"]
            item = next(c for c in first["counters"] if definitions[c["definition"]]["key"] == "graph.barriers")
            item["value"] = str(number(item["value"]) + 1)
        else:
            first["operation"] = changed["members"][1]["operation"]
        try:
            verify(changed)
        except ValueError:
            continue
        raise ValueError(f"accepted altered {key}")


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


def check_window(base, env, root, args):
    from run_window_check import Driver
    from viewer_test_support import validation_evidence, verify_work

    path = root / "window.log"
    command = base + ["--profile-window", "all", "--window-diagnostics",
                      "--work-budget", "3248", "--work-poll-interval", "2"]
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
    for previous, row in zip(rows, rows[1:]):
        elapsed = row["hostStartNs"] - previous["hostStartNs"]
        measured = sum(row[k] for k in ("pollNs", "presentRetryNs", "frameCheckNs", "eventWaitNs"))
        require(elapsed == row["hostIntervalNs"] and 0 <= measured <= elapsed
                and row["eventWaits"] >= 1 and row["frameNotReady"] <= row["frameChecks"],
                "host interval or pre-operation accounting mismatch")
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
    if args.adapter:
        base += ["--adapter", args.adapter]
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
        if not args.adapter and mode == "off":
            base += ["--adapter", adapter.get("luid") or adapter["uuid"]]
        inspection, capacity = work_request(args.work, 25) if args.work != "none" else ("None", None)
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
            require(doc["header"]["schema"] == "origo.measurement/2" and doc["header"]["host"] == "viewer"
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
        check_window(base, env, root, args)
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
    parser.add_argument("--frames", type=int, default=8)
    parser.add_argument("--work", default="detailed:auto", help="none or a Viewer --geometry-work value")
    args = parser.parse_args()
    if args.report:
        require(args.report.suffix == ".json", "expected a published .json report")
        report = json.loads(args.report.read_text(encoding="utf-8"))
        verify(report)
        summary = report["summary"]
        print(f"Verified {summary['members']} members; stop={summary['stop']}, success={summary['success']}")
        return 0 if summary["success"] else 1
    require(args.backend and args.frames >= 2, "expected backend and at least two measured frames")
    require(not args.window or args.work == "detailed:auto", "window check requires detailed:auto")
    if args.output:
        args.output.mkdir(parents=True, exist_ok=False)
        return run(args, args.output)
    with tempfile.TemporaryDirectory() as root:
        return run(args, Path(root))


if __name__ == "__main__":
    raise SystemExit(main())
