"""Correlate native Viewer attempts with the fixed offscreen inputs and frozen reports."""

import json
from types import SimpleNamespace

from run_courtyard_capture import verify_offscreen
from run_measurement import COURTYARD_SECTIONS, require, verify
from viewer_test_support import PREFIX


def arguments(plan):
    params = plan["parameters"]
    cmd = ["--execution-receipts", "--courtyard-shot", params["shot"]]
    if params["fixture"] == "viewer-measurement/1":
        return cmd + ["--geometry-work", "auto", "--measure-offscreen", "all",
                      str(params["warmup"]), str(params["members"]), "1080", "measurement.json"]
    work = str(params["capacity"])
    if plan["observations"]["inspection"] == "detailed":
        cmd += ["--export-detailed", "deliveries"]
        work = "detailed:" + work
    return cmd + ["--geometry-work", work, "--capture-offscreen", "color.ppm"]


def number(value):
    require(type(value) is int and 0 < value < 2**64, "Invalid Viewer identity or point")
    return str(value)


def check_graph(graph, run, operation):
    status = graph["status"]
    fields = ("run", "operation", "graph", "submission", "point")
    require(all(type(graph[k]) is int and 0 <= graph[k] < 2**64 for k in fields),
            "Invalid Viewer graph identity or point")
    if status == "none":
        require(not any(graph[k] for k in fields), "Absent graph carries an identity or point")
        return
    require(graph["run"] == run and graph["operation"] == operation and graph["graph"],
            "Missing or crossed Viewer graph")
    require(bool(graph["point"]) == (status == "submitted"), "Wrong Viewer graph point")
    if status in ("submitted", "not-enqueued"):
        require(graph["submission"], "Missing Viewer submission attempt")
    elif status in ("recorded", "cancelled"):
        require(not graph["submission"], "Unsubmitted recording has a submission attempt")
    else:
        # Failed recordings have no submit attempt. A failure during Submit retains its ID.
        require(status == "failed", "Unknown Viewer graph status")


def collect(text, report):
    records = []
    attempts = report["attempts"] = []
    runtime = device = None
    for line in text.splitlines():
        if not line.startswith(PREFIX):
            continue
        entry = json.loads(line[len(PREFIX):])
        records.append(entry)
        event = entry["event"]
        if event == "execution-run":
            require(report["run"] is None and len(records) == 1, "Ambiguous Viewer Run")
            report["run"] = dict(scope="native", id=number(entry["run"]))
        elif event == "device":
            require(device is None, "Duplicate device record")
            device = entry
        elif event == "execution-runtime":
            require(runtime is None and device, "Unexpected runtime record")
            runtime = entry["details"]
            adapter = device["adapter"]
            luid = adapter.get("luid")
            if luid is not None:
                require(luid.startswith("luid:"), "Bad Viewer LUID")
                luid = luid[5:]
            actual = dict(adapter, backendKind=device["backend"], backend=adapter["details"],
                          instanceBackend=runtime, luid=luid)
            report["actual"] = dict(device=actual, configuration=device["configuration"],
                                    binding=device["binding"], profile=device["profile"])
        elif event == "execution-attempt":
            run, operation = number(entry["run"]), number(entry["operation"])
            require(report["run"] and run == report["run"]["id"], "Crossed Viewer Run")
            row = dict(operation=operation, step=entry["step"], warmup=entry["warmup"],
                       decision=entry["decision"], settled=entry["settled"])
            attempts.append(row)
            for role in ("primary", "output"):
                graph = entry[role]
                check_graph(graph, entry["run"], entry["operation"])
                row[role] = graph["status"]
                if graph["status"] == "submitted":
                    identity = {key: number(graph[key]) for key in
                                ("run", "operation", "graph", "submission", "point")}
                    report["submissions"].append(dict(role=role, id=identity, color=number(entry["color"])))
                elif graph["graph"]:
                    row[role + "Graph"] = number(graph["graph"])
                    if graph["submission"]:
                        row[role + "SubmitAttempt"] = number(graph["submission"])
            if "recordingFailure" in entry:
                require(entry["recordingFailure"] == "out-of-descriptors" and entry["decision"] == "retry"
                        and entry["primary"]["status"] == "failed" and not entry["primary"]["submission"],
                        "Unproven retryable recording failure")
                row["recordingFailure"] = entry["recordingFailure"]
            if entry["sequence"]:
                row["publication"] = {key: number(entry[key]) for key in
                                      ("scene", "sequence", "revision", "point", "color")}
    return records


def progress(records, report, plan):
    params = plan["parameters"]
    warmup = params.get("warmup", 0)
    count = params["members"] if warmup else len(params["publications"])
    attempts = [e for e in records if e["event"] == "execution-attempt"]
    require(len(attempts) == len(report["attempts"]), "Lost Viewer attempt")
    published = []
    ids = set()
    previous = 0
    for attempt, row in zip(attempts, report["attempts"]):
        warming = len(published) < warmup
        index = len(published) + 1 - (0 if warming else warmup)
        require(len(published) < warmup + count and attempt["warmup"] is warming
                and type(attempt["step"]) is int and attempt["step"] == index,
                "Moved event, warmup or cutoff")
        row["event"] = ("warmup" if warming else "member") if warmup else params["publications"][index-1]
        graph, output = attempt["primary"], attempt["output"]
        for key in (attempt["operation"], graph["graph"], output["graph"],
                    graph["submission"], output["submission"]):
            if key:
                require(number(key) not in ids, "Reused operation, graph or submission")
                ids.add(str(key))
        if attempt["decision"] != "published":
            retryable = (graph["status"] in ("none", "recorded", "not-enqueued", "cancelled")
                         or "recordingFailure" in row)
            require(not warmup and attempt["decision"] in ("retry", "cancellation-pending")
                    and attempt["settled"] is True and retryable and output["status"] == "none"
                    and all(type(attempt[k]) is int and attempt[k] == 0
                            for k in ("scene", "sequence", "color", "revision", "point")),
                    "Retry counted as a publication or measurement replacement")
            continue
        require(graph["status"] == output["status"] == "submitted"
                and previous < graph["point"] == attempt["point"] < output["point"]
                and attempt["sequence"] == len(published) + 1 and attempt["settled"] is False,
                "Wrong successful publication or missing output")
        if published:
            require(attempt["scene"] == published[0]["scene"] and
                    attempt["revision"] == published[0]["revision"], "Unexpected new scene or edit")
        previous = output["point"]
        published.append(attempt)
    require(len(published) == warmup + count and len(report["submissions"]) == 2 * len(published),
            "Incomplete Viewer publications")
    report["progress"] = dict(attempts=len(attempts), retries=len(attempts)-len(published),
                              warmup=warmup, publications=len(published), outputs=len(published),
                              firstSequence=str(published[warmup]["sequence"]),
                              lastSequence=str(published[-1]["sequence"]))
    return published


def measurement(out, records, report, plan, published):
    params = plan["parameters"]
    path = out / "measurement.json"
    doc = json.loads(path.read_bytes())
    header, members = doc["header"], doc["members"]
    workload, = [e for e in records if e["event"] == "courtyard-benchmark"]
    export, = [e for e in records if e["event"] == "measurement-export"]
    device, = [e for e in records if e["event"] == "device"]
    count, warmup = params["members"], params["warmup"]
    require(header["run"] == report["run"]["id"] and header["device"] == device
            and header["requireSceneTime"] and header["requireOutputTime"] and header["requireWork"]
            and header["workload"] == workload and header["mode"] == plan["observations"]["mode"]
            and header["anchor"] == "scene-submission" and header["failedAttempts"] == 0
            and header["warmed"] == header["warmup"] == warmup
            and header["attempts"] == header["maxAttempts"] == warmup + count
            and header["target"] == len(members) == export["members"] == count
            and export["success"] and doc["summary"]["success"]
            and doc["summary"]["stop"] == "complete", "Different or incomplete frozen window")
    require(workload["shot"] == params["shot"] and workload["extent"] == params["extent"]
            and workload["workPollInterval"] == params["pollInterval"]
            and workload["inspection"] == "Statistics" and workload["capacity"] == COURTYARD_SECTIONS
            and workload["observations"] == workload["composites"] == workload["frames"] == count,
            "Wrong measured workload")
    for member, attempt in zip(members, published[warmup:]):
        require(all(member[k] == str(attempt[k]) for k in
                    ("run", "operation", "scene", "sequence", "revision", "color"))
                and member["step"] == str(attempt["sequence"])
                and member["producerPoint"] == str(attempt["point"])
                and member["producerColor"] == str(attempt["color"])
                and member["work"]["capacity"] is None, "Member does not match its publication")
        for role, key in (("primary", "sceneGraph"), ("output", "outputGraph")):
            require(all(member[key][k] == str(attempt[role][k]) for k in ("graph", "submission", "point"))
                    and member[key]["actual"] == "all", "Changed measurement graph or timing mode")
    verify(doc)
    report["progress"].update(members=len(members), historyCutoff=header["cutoff"])
    return [("measurement", path, header["cutoff"])]


def courtyard(out, records, report, plan, published):
    params = plan["parameters"]
    detail = plan["observations"]["inspection"] == "detailed"
    args = SimpleNamespace(geometry_work=("detailed:" if detail else "") + str(params["capacity"]),
                           work_budget=None, work_poll_interval=None)
    image = out / "color.ppm"
    _, evidence = verify_offscreen(records, image, params["shot"], args)
    require(len(evidence["work"]) == len(published), "Wrong courtyard Work count")
    exports = []
    for frame, attempt in zip(evidence["frames"], published):
        require(frame["scene"] == attempt["scene"] and frame["sceneRevision"] == attempt["revision"]
                and frame["sceneSubmissionSequence"] == attempt["sequence"]
                and frame["sceneSubmissionPoint"] == attempt["point"]
                and frame["outputSubmissionPoint"] == attempt["output"]["point"]
                and frame["colorRevision"] == attempt["color"], "Crossed courtyard receipt")
        if detail:
            sequence = attempt["sequence"]
            path = out / "deliveries" / f"{sequence}.json"
            delivery = json.loads(path.read_bytes())
            work, = [w for w in evidence["work"] if w["sequence"] == sequence]
            require(delivery["device"] == evidence["device"] and delivery["shot"] == params["shot"]
                    and delivery["work"] == work, "Detailed export differs from the delivered Work")
            exports.append(("detailed", path, str(sequence)))
    if detail:
        require(set((out / "deliveries").iterdir()) == {p for _, p, _ in exports},
                "Unexpected Detailed delivery")
    return exports
