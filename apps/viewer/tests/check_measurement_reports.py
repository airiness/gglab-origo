"""Check the shared report writer with controlled submissions and no GPU or window."""

import json
from pathlib import Path
import subprocess
import sys
import tempfile

from run_display_comparison import compare
from run_measurement import reject, require, verify, window_conditions
from viewer_test_support import verify_conditions


def check_offline(root):
    # Original one-member export from the v2 writer. No Sandbox build or graphics imports.
    legacy = Path(__file__).with_name("sandbox-window-v2.json").resolve()
    reader = Path(__file__).with_name("run_measurement.py").resolve()

    def review(path):
        return subprocess.run([sys.executable, "-I", "-S", reader, "--report", path],
                              cwd=root, capture_output=True, text=True, timeout=15)

    complete = review(legacy)
    require(complete.returncode == 0 and "stop=complete, success=True" in complete.stdout,
            f"legacy independent graph rejected: {complete.stderr}")
    # The original Viewer reported the actual mode, but had no VSync request field.
    fifo = Path(__file__).with_name("viewer-window-fifo-v3.json").resolve()
    window = review(fifo)
    require(window.returncode == 0 and "stop=complete, success=True" in window.stdout
            and all(field in window.stdout for field in ("framePacing=uncapped", "targetHz=none",
                                                         "vsyncRequested=unknown", "presentMode=fifo")),
            f"lost archived Viewer conditions: {window.stdout} {window.stderr}")
    report = json.loads(fifo.read_bytes())
    reject(report, lambda d: d["header"]["workload"].pop("presentMode"))
    reject(report, lambda d: d["header"]["workload"].update(targetHz=60))
    reject(report, lambda d: d["header"]["workload"].update(presentMode="immediate"))
    workload = report["header"]["workload"]
    for request, mode in (("on", "fifo"), ("off", "immediate")):
        workload.update(vsyncRequested=request, presentMode=mode)
        verify(report)
        require(f"vsyncRequested={request}" in window_conditions(workload), "lost VSync request")
        for wrong in (None, True, 0, "auto", "ON", "on" if request == "off" else "off"):
            reject(report, lambda d: d["header"]["workload"].update(vsyncRequested=wrong))
        for wrong in ("mailbox", "unknown", "fifo" if mode == "immediate" else "immediate"):
            reject(report, lambda d: d["header"]["workload"].update(presentMode=wrong))
    for key in ("framePacing", "targetHz", "presentMode", "generation"):
        workload.pop(key)
    workload.pop("vsyncRequested")
    verify(report)
    reject(report, lambda d: d["header"]["workload"].update(vsyncRequested="on"))
    require(all(f"{key}=unknown" in window_conditions(workload) for key in
                ("framePacing", "targetHz", "vsyncRequested", "presentMode")), "invented window defaults")

    partial = review(root / "changed.json")
    require(partial.returncode == 1 and "stop=configuration-changed, success=False" in partial.stdout
            and not partial.stderr, "partial report was not verified")

    def corrupted(change, reason):
        doc = json.loads(legacy.read_bytes())
        change(doc)
        path = root / "corrupt.json"
        path.write_text(json.dumps(doc), encoding="utf-8")
        result = review(path)
        require(result.returncode == 1 and not result.stdout and reason in result.stderr,
                f"expected {reason}: {result.stdout} {result.stderr}")

    corrupted(lambda d: d["header"].update(host="viewer"), "unknown measurement source")
    corrupted(lambda d: d["header"]["definitions"][0].update(version=2), "wrong host definition: operation")
    corrupted(lambda d: d["header"].update(anchor="scene-submission"), "wrong sandbox plan")
    corrupted(lambda d: d["summary"]["sceneNs"].update(p95Operation="0"), "wrong ranked member")
    corrupted(lambda d: d["summary"].update(missingRequired=1), "incorrect coverage or success")
    corrupted(lambda d: d["header"].update(schema="origo.measurement/3"), "kind")


def check_live_conditions():
    # Offline compatibility must not let a new export or a display pair lose its launch conditions.
    def must_fail(action):
        try:
            action()
        except ValueError:
            return
        raise AssertionError("accepted mismatched live window conditions")

    device = {"event": "device", "backend": "d3d12", "adapter": {"luid": "test"}}
    first = {"generation": 1, "extent": [640, 360], "framePacing": "fixed-rate", "targetHz": 60,
             "vsyncRequested": "on", "presentMode": "fifo"}
    second = dict(first, generation=2, extent=[800, 450])
    off = dict(first, vsyncRequested="off", presentMode="immediate")
    start = {"event": "measurement-start"}
    records = [device, dict(device, **first, event="window-conditions"), start,
               dict(device, **second, event="window-conditions")]
    verify_conditions(records, None, first)
    verify_conditions([*records, start], "60", second, vsync="on")
    must_fail(lambda: verify_conditions(records, None, second))
    missing = dict(first)
    missing.pop("vsyncRequested")
    for bad in (missing, off, dict(first, extent=second["extent"])):
        must_fail(lambda: verify_conditions(records, None, bad))
    for change in (off, {"adapter": {}}, {"vsyncRequested": "off"}, {"presentMode": "immediate"}):
        altered = records[:-1] + [{**records[-1], **change, "generation": 2}]
        must_fail(lambda: verify_conditions(altered, None))
    must_fail(lambda: verify_conditions(records, "60", first, vsync="off"))
    stale = [device, dict(device, **missing, event="window-conditions")]
    must_fail(lambda: verify_conditions(stale, None))
    must_fail(lambda: verify_conditions([*records, {"event": "window-presentation-error"}], None))
    for other in (off, missing, second):
        pair = [{"header": h, "mode": "H", "metrics": {"uiNs": {"p50": 1}}} for h in (first, other)]
        must_fail(lambda: compare([pair], "H", "H"))


def check(root):
    def read(name, anchor, stop, success=False):
        doc = json.loads((root / (name + ".json")).read_text(encoding="utf-8"))
        header, summary = doc["header"], doc["summary"]
        require(header["schema"] == "origo.measurement/3" and header["host"] == "fixture" and header["anchor"] == anchor
                and summary["stop"] == stop and summary["success"] == success, "incorrect report")
        doc["members"].reverse()
        verify(doc)
        return doc

    payload = read("payload", "scene-submission", "complete")
    failed, row = payload["members"]
    require([c.get("value") for c in row["counters"]] ==
            [str(2**64 - 1), "-7", 1.25, True, None, None, str(-(2**63))]
            and [c["unavailable"] for c in row["counters"][4:6]] == ["overflow", "missing"]
            and payload["summary"]["cpuNs"]["max"] == 49 and row["scopes"][0]["self"] == "24",
            "lost typed counter, missing reason or exclusive time")
    require(row["hostTiming"] == {"poll": {"calls": "2", "ns": "10"},
                                  "profileDelivery": {"calls": "2", "ns": "5"},
                                  "presentRetry": {"calls": "1", "ns": "4"},
                                  "frameCheck": {"calls": "2", "ns": "3"}, "frameNotReady": "1",
                                  "eventWait": {"calls": "1", "ns": "12"}}
            and row["reuseWaitPoint"] == "17" and row["sceneGraph"]["stage"] == "end-of-pipe"
            and row["sceneGraph"]["barriers"] == {"base": "4", "resolved": "5", "recorded": "5"}
            and failed["diagnostics"]["invalidNesting"] and failed["diagnostics"]["droppedCounters"] == "2"
            and failed["sceneGraph"]["failure"] == "read-backend" and failed["sceneGraph"]["issue"] == 0
            and failed["sceneGraph"]["generation"] == failed["sceneGraph"]["collected"] == "2",
            "lost host costs or delivery evidence")
    reject(payload, lambda d: d["header"].update(definitions=[]))
    reject(payload, lambda d: d["header"]["definitions"][1].update(aggregation="raw"))
    reject(payload, lambda d: d["header"]["definitions"][2].update(type="uint64"))
    reject(payload, lambda d: d["header"]["definitions"].append(d["header"]["definitions"][0]))
    reject(payload, lambda d: d["members"][0]["sceneGraph"].update(failure="none"))
    reject(payload, lambda d: d["members"][0]["sceneGraph"].update(generation="1"))
    reject(payload, lambda d: d["members"][0]["sceneGraph"].update(ns=0))
    reject(payload, lambda d: d["members"][0]["sceneGraph"].pop("stage"))
    reject(payload, lambda d: d["members"][0]["sceneGraph"].update(validBits=0))
    reject(payload, lambda d: d["members"][0]["sceneGraph"].update(issue=1))
    reject(payload, lambda d: d["members"][0]["sceneGraph"].update(domain="2"))
    reject(payload, lambda d: d["members"][0]["sceneGraph"].update(collected="1"))
    reject(payload, lambda d: d["header"].update(schema="origo.measurement/2"))
    reject(payload, lambda d: d["members"][1]["sceneGraph"].update(stage="all-commands"))
    reject(payload, lambda d: d["members"][1]["sceneGraph"].pop("stage"))
    reject(payload, lambda d: d["members"][1]["diagnostics"].update(droppedScopes="1"))
    reject(payload, lambda d: d["members"][1]["sampling"].update(counters=False))
    reject(payload, lambda d: d["members"][1]["hostTiming"]["profileDelivery"].update(ns="11"))
    reject(payload, lambda d: d["members"][1]["hostTiming"].update(frameNotReady="3"))
    reject(payload, lambda d: d["members"][1]["scopes"][1].update(end="0"))
    reject(payload, lambda d: d["members"][1]["scopes"][2].update(begin="110", end="125"))
    reject(payload, lambda d: d["members"][1]["scopes"][0].update(parent=1))
    reject(payload, lambda d: d["members"][1]["scopes"][0].update(definition=1))
    for index, change in ((0, {"value": str(2**64)}), (1, {"value": str(-(2**63) - 1)}),
                          (2, {"value": True}), (3, {"value": 1}), (4, {"value": "0"}),
                          (5, {"unavailable": "unknown"}), (6, {"scope": 3}),
                          (1, {"definition": -1}), (1, {"definition": 0}), (1, {"definition": 5})):
        reject(payload, lambda d: d["members"][1]["counters"][index].update(change))

    coverage = read("coverage", "scene-submission", "complete")
    stats = coverage["summary"]
    require(stats["members"] == 300 and stats["sceneNs"]["count"] == 298
            and stats["effectiveItems"]["count"] == 295 and stats["sceneAndWork"] == 294
            and stats["sceneNsPerEffectiveItem"]["count"] == 293
            and stats["zeroWorkExcluded"] == 1 and stats["missingRequired"] == 2
            and stats["outputNs"] == {"count": 0}, "incorrect independent denominators")
    require(all(row["acquireSkip"] == "not-ready" and row["presentation"] == "no-output"
                for row in coverage["members"]), "lost acquisition boundary")
    require(stats["sceneNs"]["p50Operation"] == coverage["members"][-151]["operation"],
            "tie order changed")
    reject(coverage, lambda d: d["summary"]["sceneNs"].update(p50Operation=d["members"][0]["operation"]))
    reject(coverage, lambda d: d["summary"].update(sceneAndWork=295))
    reject(coverage, lambda d: d["members"][0].update(presentation="offscreen"))
    reject(coverage, lambda d: d["header"].update(anchor="output-submission"))
    reject(coverage, lambda d: d["members"][0].update(operation=d["members"][1]["operation"]))
    reject(coverage, lambda d: d["summary"].update(success=True))
    reject(coverage, lambda d: d["summary"].update(excluded=False))
    reject(coverage, lambda d: d["members"][-2]["sceneGraph"].update(issue=4))

    output = read("output", "output-submission", "deadline")
    require(output["header"]["failedAttempts"] == 1 and output["summary"]["pendingAtCutoff"] == 1
            and output["summary"]["missingRequired"] == 0 and output["summary"]["sceneNs"]["count"] == 1
            and output["summary"]["outputNs"]["count"] == 2
            and [r["presentation"] for r in output["members"]] == ["pending", "suboptimal"],
            "late presentation rewrote a member")
    reject(output, lambda d: d["members"][0].update(producerPoint="1"))
    reject(output, lambda d: d["members"][0].update(presentation="presented"))
    reject(output, lambda d: d["members"][1].update(presentation="failed"))
    reject(output, lambda d: d["header"].update(requireSceneTime=True))
    reject(output, lambda d: d["members"][0].update(attempt="cancelled"))
    reject(output, lambda d: d["header"].update(mode="all"))

    def reuse_points(d):
        next_row, prior = d["members"]
        for role in ("sceneGraph", "outputGraph"):
            next_row[role]["point"] = prior[role]["point"]
        next_row["producerPoint"] = prior["producerPoint"]

    reject(output, reuse_points)
    graph = read("independent", "independent-graph", "complete", True)
    require(graph["summary"]["sceneNs"]["max"] == 10, "incorrect wraparound interval")
    reject(graph, lambda d: d["members"][0]["sceneGraph"].update(targetOccurrence=0))
    # Same body duration, moved past the end of the graph or before its start.
    for pair in (["0", "6"], ["250", "0"]):
        reject(graph, lambda d: d["members"][0]["sceneGraph"].update(ticks=["251", *pair, "5"]))
    reject(graph, lambda d: d["members"][0].update(scene="1"))
    # Give the second body the same duration but reverse its order relative to the first.
    two = json.loads(json.dumps(graph))
    timed = two["members"][0]["sceneGraph"]
    timed.pop("targetOccurrence")
    timed.update(passCount=2, ticks=["251", "252", "254", "255", "1", "5"])
    timed["passes"][0].update(ns=2, occurrence=0)
    timed["passes"].append(dict(timed["passes"][0], id=9, occurrence=1, begin=3, end=4))
    verify(two)
    for ticks in (["251", "255", "1", "252", "254", "5"], ["251", "252", "254", "253", "255", "5"]):
        reject(two, lambda d: d["members"][0]["sceneGraph"].update(ticks=ticks))
    changed = read("changed", "operation", "configuration-changed")
    require(changed["summary"]["excluded"] == 1 and changed["summary"]["members"] == 2
            and changed["members"][1]["attempt"] == "rejected", "lost rejected attempt")
    reject(changed, lambda d: d["members"][0].update(configuration="2"))
    early = read("early", "scene-submission", "deadline")
    late = read("late", "scene-submission", "complete")
    old = sorted(early["members"], key=lambda r: int(r["operation"]))
    rows = sorted(late["members"], key=lambda r: int(r["operation"]))
    a, b, c, cancelled, invalid = rows
    require(int(early["header"]["cutoff"]) < int(late["header"]["cutoff"])
            and [r["operation"] for r in old] == [r["operation"] for r in rows]
            and early["summary"]["pendingAtCutoff"] == 2 and late["summary"]["pendingAtCutoff"] == 0
            and [r["sceneGraph"]["state"] for r in old[:2]] == ["pending-at-cutoff", "available"]
            and [r["work"]["state"] for r in old[:2]] == ["available", "pending-at-cutoff"]
            and all(r["work"]["requested"] == 25 and r["sceneGraph"]["state"] == "available"
                    for r in rows[:2]), "a later delivery rewrote the earlier snapshot")
    require(a["revision"] == b["revision"] == c["revision"]
            and a["verticalFovRadians"] != b["verticalFovRadians"]
            and a["presentation"] == "presented" and b["acquireSkip"] == "not-ready"
            and c["work"]["state"] == "budget-full" and c["presentation"] == "out-of-date"
            and cancelled["outputGraph"]["attempt"] == "rejected"
            and invalid["work"]["state"] == "failed-validation" and invalid["work"]["evidence"]
            and invalid["work"]["invalidWorkItems"] == 1 and late["summary"]["excluded"] == 2,
            "failed or skipped observations became successful")
    reject(late, lambda d: d["members"][-1].update(producerPoint=b["sceneGraph"]["point"]))
    reject(late, lambda d: d["members"][0]["work"].update(state="available"))
    reject(early, lambda d: d["summary"].update(pendingAtCutoff=0))
    reject(early, lambda d: d["members"][-1]["sceneGraph"].pop("page"))
    reject(early, lambda d: d["members"][2]["sceneGraph"].update(page="1"))

    stopped = read("stopped", "scene-submission", "stopped")
    reject(stopped, lambda d: d["summary"]["cpuNs"].update(p95Operation="1"))


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as directory:
        subprocess.run([sys.argv[1], directory], check=True)
        check(Path(directory))
        check_offline(Path(directory).resolve())
        check_live_conditions()
