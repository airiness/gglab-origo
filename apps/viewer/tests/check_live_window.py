"""Check independent live investigation against real Viewer publications and a locked window."""

import argparse
import json
from pathlib import Path
import subprocess
import sys
import time

from check_investigation import business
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
        require(row["phase"] in ("queued", "waiting", "recording", "submitted")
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


def measure(driver, query, work):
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
    if work:
        for command in (("observe", "3", TIMEOUT_MS, WORK_BYTES), ("job", "2"), ("cancel", "2", "2")):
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


def check(driver, queries, active, measurement, work):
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
        operations = ["status", "latest", "show"] + (["observe", "job", "cancel"] if work else [])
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
        driver.collect()
        require(same["evidence"] == cached and not driver.event("window-publication", start)
                and not driver.event("window-output", start), "query advanced minimized Viewer")
        driver.window.restore()
        driver.wait("restored", lambda: driver.event("restored", start))
        driver.wait_frames(len(driver.records), "restored frames")
        if measurement:
            measure(driver, query, work)
        require(not driver.event("work-once"), "unrequested work")
        if work:
            completed = request_work(registration["endpoint"], query)
        driver.click("Stop sharing", separate_edges=True)
        driver.wait_frames(len(driver.records), "after revocation")
        require(query("latest", code=1)["status"] == "unavailable", "client retained access")
        if work:
            require(query("job", "5", code=1)["status"] == "unavailable", "job retained access")
        driver.wait_frames(len(driver.records), "continued rendering after revocation")
    driver.finish()
    verify_submission_evidence(driver.records)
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
    log = folder / "native.log"
    queries = []
    with log.open("wb") as sink, log.open("rb") as stream:
        child = subprocess.Popen(command, cwd=folder, stdout=sink, stderr=subprocess.STDOUT,
                                 env=validation_environment(args.backend, True))
        try:
            driver = Driver(child, stream, False)
            result = check(driver, queries, active, args.measurement, args.work)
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
    options = parser.parse_args()
    require(run(options, False) == run(options, True), "live lookup changed Viewer business")
    print(options.backend, "500 matching publications, expiry, minimize and revoke passed",
          "with 300 measurement members" if options.measurement else "without measurement",
          "and live Detailed" if options.work else "read-only")
