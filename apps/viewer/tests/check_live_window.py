"""Check independent live investigation against real Viewer publications and a locked window."""

import argparse
import json
from pathlib import Path
import shutil
import subprocess
import sys
import time

from check_investigation import business, verify_export
from check_live import cli
from run_window_check import Driver, verify_submission_evidence
from viewer_test_support import require, validation_environment, validation_evidence, verify_device

CLIENT = Path(__file__).resolve().parents[3] / "tools/capture/live.py"


# The fixed scene's complete Detailed group requires 3248 bytes.
WORK_BYTES = "3248"
TIMEOUT_MS = "10000"


def await_job(query, key, phase):
    until = time.monotonic() + 5
    while True:
        row = query("job", key)["job"]
        if row["phase"] == phase:
            return row
        require(row["phase"] in ("queued", "waiting", "recording", "submitted", "writing")
                and time.monotonic() < until, (phase, row))


def stopped_work(query):
    args = ("1", TIMEOUT_MS, WORK_BYTES)
    first = query("observe", *args)["job"]
    waiting = await_job(query, "1", "waiting")
    require(first["id"] == waiting["id"] and query("observe", *args)["job"] == waiting,
            "retry replaced a pending request")
    require(query("observe", "1", "5000", WORK_BYTES, code=7)["status"] == "conflict",
            "changed timeout replaced a pending request")
    require(query("cancel", "1", str(int(first["id"]) + 1), code=6)["status"] == "mismatch",
            "stale cancellation succeeded")
    query("cancel", "1", first["id"])
    cancelled = await_job(query, "1", "cancelled")
    require(query("cancel", "1", first["id"])["job"] == cancelled, "cancel was not idempotent")
    query("observe", "2", "400", WORK_BYTES)
    await_job(query, "2", "waiting")
    expired = await_job(query, "2", "expired")
    require("operation" not in expired and "operation" not in cancelled, "bound without drawing")


def request_work(endpoint, query):
    sys.path.insert(0, str(CLIENT.parent))
    import live
    import _winapi as win

    query("observe", "4", TIMEOUT_MS, "1")
    rejected = await_job(query, "4", "rejected")
    require(rejected["decision"] == "over-limit" and rejected["requiredBytes"] == WORK_BYTES
            and "submission" not in rejected, rejected)

    # Lose the response after the server has accepted the request. Reconnect by key first.
    args = ("5", TIMEOUT_MS, WORK_BYTES)
    handle = live.connect(endpoint)
    try:
        message = " ".join((endpoint, "observe", *args)).encode("ascii")
        _, sent = live.complete(win.WriteFile(handle, message, overlapped=True))
        _, received = live.complete(win.ReadFile(handle, 1, overlapped=True))
        require(sent == len(message) and received == 1, "did not interrupt a live response")
    finally:
        win.CloseHandle(handle)
    completed = await_job(query, "5", "complete")
    require(query("observe", *args)["job"] == completed, "retry issued another observation")
    return completed


def verify_work(records, completed):
    refused, delivered = [row for row in records if row["event"] == "work-once"]
    work, = [row for row in records if row["event"] == "geometry-work"
             and row["inspection"] == "Detailed"]
    scene, = [row for row in records if row["event"] == "submission-evidence"
              and row["sequence"] == work["sequence"]]
    require(refused["released"] and refused["decision"] == "over-limit"
            and refused["submission"] is None and delivered["complete"] and delivered["released"]
            and delivered["run"] == scene["run"] and delivered["list"] == work["list"]
            and delivered["point"] == work["point"] == int(completed["point"])
            and delivered["operation"] == scene["operation"] == int(completed["operation"])
            and delivered["submission"] == scene["primary"]["submission"] == int(completed["submission"])
            and completed["requested"] == work["requestedCount"]
            and completed["effective"] == work["effectiveCount"] == 25,
            "job does not match the single Detailed delivery")


def freeze(query, key, operation, submission):
    args = (key, TIMEOUT_MS, str(operation), str(submission))
    first = query("freeze", *args)["job"]
    frozen = await_job(query, key, "complete")
    require(frozen["id"] == frozen["freezeId"] == first["id"]
            and frozen["operation"] == str(operation) and frozen["submission"] == str(submission)
            and query("freeze", *args)["job"] == frozen, "freeze followed a different execution")
    return frozen


def export(query, key, frozen):
    args = (key, TIMEOUT_MS, frozen["id"])
    first = query("export", *args)["job"]
    saved = await_job(query, key, "complete")
    require(saved["id"] == first["id"] and query("export", *args)["job"] == saved
            and all(saved[field] == frozen[field] for field in
                    ("operation", "submission", "point", "sequence", "cutoff", "freezeId")),
            "export recaptured or lost a frozen version")
    return saved


def verify_packages(folder, records, exports, tools):
    require({p.parent.name for p in folder.glob("origo-live-*/manifest.json")}
            == {job["directory"] for job in exports}, "unexpected package count")
    if not exports:
        return
    inspector, reader = (tool.resolve() for tool in tools)
    moved = folder.parent / "moved"
    moved.mkdir()
    for job in exports:
        path = moved / job["directory"]
        shutil.move(folder / path.name, path)
        verify_export(records, path, {key: int(job[key]) for key in ("sequence", "cutoff")})
        for label, cmd in (("native", [inspector, "inspect"]), ("python", [sys.executable,
                           "-I", "-B", "-S", reader])):
            result = subprocess.run([*cmd, path], cwd=moved, capture_output=True, timeout=15)
            (moved / f"{path.name}-{label}.log").write_bytes(result.stdout + result.stderr)
            require(result.returncode == 0, (label, result.stdout, result.stderr))
        report = json.loads(result.stdout)
        doc = report["execution"]
        require(doc == json.loads((path / "execution.json").read_bytes())
                and all(doc["primary"]["id"][key] == job[key]
                        for key in ("operation", "submission", "point")), "reader changed identity")
        if doc["work"]["items"] is not None:
            require(report["sceneReview"]["consumption"] == "verified",
                    "Detailed consumption not independently verified")


def measure(driver, query, work, frozen):
    def control(name, start):
        driver.wait(name, lambda: driver.event("control", start, lambda r: r["name"] == name))
        driver.wait_frames(len(driver.records), name)

    control("Measure", driver.click("Profiler"))
    control("Start measurement", driver.click("Measure"))
    driver.click("Graph")
    driver.click("Require work")
    driver.click("Output time")
    start = driver.click("Start measurement")
    driver.wait("measurement start", lambda: driver.event("measurement-start", start))
    require(query("status")["operations"] == ["status"], "unrestricted measurement")
    locked = query("latest", code=3)
    require(locked["status"] == "restricted" and "evidence" not in locked,
            "measurement exposed evidence")
    shared = query("shared", code=3)
    require(shared["status"] == "restricted" and "selection" not in shared,
            "measurement exposed shared selection")
    if work:
        for command in (("observe", "3", TIMEOUT_MS, WORK_BYTES), ("job", "2"), ("cancel", "2", "2")):
            reply = query(*command, code=3)
            require(reply["status"] == "restricted" and "job" not in reply, reply)
    if frozen:
        for command in (("freeze", "20", TIMEOUT_MS, frozen["operation"], frozen["submission"]),
                        ("export", "21", TIMEOUT_MS, frozen["id"])):
            reply = query(*command, code=3)
            require(reply["status"] == "restricted" and "job" not in reply, reply)
    driver.collect()
    require(not driver.event("measurement-review", start), "query missed measurement")
    review = driver.wait("review", lambda: driver.event("measurement-review", start), timeout=40)
    require(review["success"] and review["joint"] == review["members"] == 300
            and review["attempts"] == 302 and not driver.event("work-once"), review)
    driver.click("Profiler")
    driver.wait_frames(len(driver.records), "next live publication")
    require(query("latest")["status"] == "ok", "did not resume read access")
    if work:
        require(query("job", "3", code=5)["status"] == "not-found", "locked request replayed")
    if frozen:
        for key in ("20", "21"):
            require(query("job", key, code=5)["status"] == "not-found", "locked archive replayed")


def check(driver, queries, active, measurement, work, folder, tools):
    exports = []
    frozen = None
    driver.wait("Viewer window", driver.window.find)
    driver.wait("first publications", lambda: driver.event(
        "window-publication", match=lambda r: r["sequence"] >= 15))
    registration = driver.event("live-capture")
    require(bool(registration) == active, "unexpected sharing state")
    pid = str(driver.process.pid)
    sessions = [s for s in cli(CLIENT, "list")["sessions"] if s["endpoint"].split(".")[3] == pid]
    require(len(sessions) == int(active), sessions)

    def query(name, *args, code=0):
        reply = cli(CLIENT, name, registration["endpoint"], *args, code=code)
        queries.append(reply)
        return reply

    if active:
        require(sessions[0]["endpoint"] == registration["endpoint"], "bad registration")
        operations = ["status", "latest", "show", "shared"] + (["observe"] if work else [])
        if tools:
            operations.extend(["freeze", "export"])
            require(sessions[0]["snapshotSlots"] == 2 and sessions[0]["exportAttempts"] == 16,
                    "unexpected retention budget")
        if work or tools:
            operations.extend(["job", "cancel"])
        require(sessions[0]["operations"] == operations, "bad live capabilities")
        first = query("latest")["evidence"]
        identity = (str(first["operation"]), str(first["primary"]["submission"]))
        earlier = query("show", *identity)["evidence"]
        require(earlier["sequence"] == first["sequence"] and earlier["run"] == first["run"],
                "read followed the newest submission")
    # Compare an identical, uninterrupted prefix before minimizing or opening the Profiler.
    driver.wait("paired prefix", lambda: driver.event(
        "window-output", match=lambda r: r["sceneSubmissionSequence"] >= 500), timeout=40)
    prefix = business(driver.records)
    if active:
        require(query("show", *identity, code=4)["status"] == "expired", "evicted ID followed slot")
        start = len(driver.records)
        driver.window.minimize()
        minimized = driver.wait("minimized", lambda: driver.event("minimized", start))
        start = driver.records.index(minimized, start)
        time.sleep(0.2)
        cached = query("latest")["evidence"]
        same = query("show", str(cached["operation"]), str(cached["primary"]["submission"]))
        if work:
            stopped_work(query)
        if tools:
            query("freeze", "6", TIMEOUT_MS, *identity)
            await_job(query, "6", "expired")
            op, sub = str(cached["operation"]), str(cached["primary"]["submission"])
            query("freeze", "7", TIMEOUT_MS, op, str(int(sub) + 1))
            require(await_job(query, "7", "rejected")["decision"] == "wrong-target",
                    "accepted a different submission")
            frozen = freeze(query, "8", op, sub)
            require(query("export", "8", TIMEOUT_MS, frozen["id"], code=7)["status"] == "conflict",
                    "key reused across operations")
            if not work:
                require(query("observe", "5", TIMEOUT_MS, WORK_BYTES, code=3)["status"] == "denied",
                        "export enabled observation")
            # Preoccupy the next destination. The failed export must preserve it and the snapshot.
            collision = folder / f"origo-live-{cached['run']}-{int(frozen['id']) + 1}"
            collision.mkdir()
            query("export", "9", TIMEOUT_MS, frozen["id"])
            failed = await_job(query, "9", "failed")
            require("directory" not in failed and not list(collision.iterdir())
                    and query("export", "9", TIMEOUT_MS, frozen["id"])["job"] == failed,
                    "overwrote a destination or retried a failed write")
        elif work:
            for command in (("freeze", "6", TIMEOUT_MS, *identity), ("export", "7", TIMEOUT_MS, "1")):
                require(query(*command, code=3)["status"] == "denied", "Work enabled export")
        driver.collect()
        require(same["evidence"] == cached and not driver.event("window-publication", start)
                and not driver.event("window-output", start), "query advanced minimized Viewer")
        driver.window.restore()
        driver.wait("restored", lambda: driver.event("restored", start))
        driver.wait_frames(len(driver.records), "restored frames")
        if measurement:
            measure(driver, query, work, frozen)
        if frozen:
            driver.wait("history turnover", lambda: driver.event("window-output", match=lambda r:
                        r["sceneSubmissionSequence"] > cached["sequence"] + 64))
            require(query("show", frozen["operation"], frozen["submission"], code=4)["status"]
                    == "expired", "freeze pinned live history")
            exports.append(export(query, "10", frozen))
        require(not driver.event("work-once"), "unrequested work")
        if work:
            completed = request_work(registration["endpoint"], query)
            if tools:
                detailed = freeze(query, "11", completed["operation"], completed["submission"])
                exports.append(export(query, "12", detailed))
                # Exercise capacity with a live row even on a slow client. The frozen
                # Detailed execution can already have left the rolling history.
                latest = query("latest")["evidence"]
                query("freeze", "13", TIMEOUT_MS, str(latest["operation"]),
                      str(latest["primary"]["submission"]))
                require(await_job(query, "13", "rejected")["decision"] == "busy",
                        "third snapshot exceeded retention budget")
        driver.click("Stop sharing", separate_edges=True)
        driver.wait_frames(len(driver.records), "after revocation")
        require(query("latest", code=1)["status"] == "unavailable", "client retained access")
        if work:
            require(query("job", "5", code=1)["status"] == "unavailable", "job retained access")
        driver.wait_frames(len(driver.records), "continued rendering after revocation")
    driver.finish()
    verify_submission_evidence(driver.records)
    verify_packages(folder, driver.records, exports, tools)
    if active:
        rows = {r["sequence"]: r for r in driver.records if r["event"] == "submission-evidence"}
        require(rows[cached["sequence"]] == cached, "cache differs from final native receipt")
        if work:
            verify_work(driver.records, completed)
        else:
            require(not driver.event("work-once"), "read triggered work")
    return prefix


def run(args, active):
    folder = args.output.resolve() / ("shared" if active else "private")
    folder.mkdir(parents=True)
    command = [args.viewer.resolve(), "--backend", args.backend, "--adapter", args.adapter,
               "--window-diagnostics", "--capture-submissions", "--geometry-work", "auto",
               "--animation-time", "0", "--window-fps", "60", "--vsync", "on"]
    if args.work:
        command.append("--capture-work-ready")
    if active:
        command.append("--capture-live")
        if args.work:
            command.append("--capture-live-work")
        if args.snapshot_tools:
            command.append("--capture-live-export")
    log = folder / "native.log"
    queries = []
    with log.open("wb") as sink, log.open("rb") as stream:
        child = subprocess.Popen(command, cwd=folder, stdout=sink, stderr=subprocess.STDOUT,
                                 env=validation_environment(args.backend, True))
        try:
            driver = Driver(child, stream, False)
            result = check(driver, queries, active, args.measurement, args.work, folder,
                           args.snapshot_tools)
        finally:
            if child.poll() is None:
                child.kill()
                child.wait()
            (folder / "queries.json").write_text(json.dumps(queries, indent=2), encoding="utf8")
    verify_device(driver.event("device"), args.backend, args.adapter)
    validation_evidence(log.read_text(encoding="utf8", errors="replace"), args.backend, True)
    return result


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("viewer", type=Path)
    parser.add_argument("--backend", choices=("vulkan", "d3d12"), required=True)
    parser.add_argument("--adapter", required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--measurement", action="store_true")
    parser.add_argument("--work", action="store_true")
    parser.add_argument("--snapshot-tools", nargs=2, type=Path, metavar=("INSPECTOR", "READER"))
    options = parser.parse_args()
    require(run(options, False) == run(options, True), "live lookup changed Viewer business")
    print(options.backend, "500 matching publications, expiry, minimize and revoke passed",
          "with 300 measurement members" if options.measurement else "without measurement",
          "and live Detailed" if options.work else "without live Detailed",
          "with relocated live packages" if options.snapshot_tools else "without live exports")
