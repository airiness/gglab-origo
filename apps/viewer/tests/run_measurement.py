"""Run Viewer measurement controls or check an archived report with the offline reader."""

import argparse
import copy
import json
from pathlib import Path
import subprocess
import sys
import tempfile

# The archived-report check also invokes this launcher with isolated Python.
sys.path.insert(0, str(Path(__file__).resolve().parent))
from viewer_tools import require_tools

require_tools("capture/measurement.py")
from measurement import (
    COURTYARD_SECTIONS, COURTYARD_TRIANGLES, WINDOW_CONDITIONS, frame_period_ns,
    number, require, review, uint, verify, window_conditions,
)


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
        return review(parser, args.report)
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
