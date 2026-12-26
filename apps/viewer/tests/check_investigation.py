"""Check Viewer investigation navigation, frozen exports and a matched read-only control."""

import argparse
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

from run_window_check import Driver, verify_interactive_work, verify_submission_evidence
from viewer_test_support import (
    artifact_hashes, require, validation_environment, validation_evidence,
    verify_conditions, verify_device, verify_work,
)


def investigate(driver, profile, resource):
    def panel(start=0, **values):
        state = driver.wait(f"investigation {values}", lambda: driver.event(
            "investigation", start, lambda r: all(r[k] == v for k, v in values.items())), timeout=3)
        return state

    def at(sequence):
        driver.wait(f"scene {sequence}", lambda: driver.event(
            "window-publication", match=lambda r: r["sequence"] == sequence), timeout=24)

    def lookup(value, sequence, button="By sequence"):
        driver.click("Scene lookup")
        driver.window.type_number(value)
        driver.wait_frames(len(driver.records), "numeric input")
        return panel(driver.click(button), sequence=sequence, available=True)

    driver.wait("Viewer window", driver.window.find)
    # Wait for the overlay to settle before delivering the first pointer edges.
    driver.wait_frames(0, "initial overlay")
    initial = panel(driver.click("Investigate", separate_edges=True), available=True)
    if profile:
        driver.wait("Profiler selection", lambda: driver.event(
            "control", match=lambda r: r["name"] == "From profiler"))
        start = driver.click("From profiler")
        from_profile = driver.wait("changed Profiler selection", lambda: driver.event(
            "investigation", start, lambda r: r["available"] and
            initial["sequence"] < r["sequence"] < r["current"]))
    # Avoid depending on wall-clock timing or on any particular operation ID.
    at(436)
    original = lookup(436, 436)
    panel(driver.click("Bookmark"), bookmark=436)
    panel(driver.click("Hold"), held=436)
    frozen = panel(driver.click("Freeze"), frozen=436)
    at(480)
    later = lookup(480, 480)
    require(later["operation"] != original["operation"], "selection did not move")
    export = driver.click("Export frozen")
    driver.wait("frozen 436", lambda: driver.event("investigation-export", export,
                lambda r: r["sequence"] == 436 and r["cutoff"] == frozen["cutoff"]))
    reopened = panel(driver.click("Open bookmark"), sequence=436, available=True)
    for key in ("run", "operation", "submission", "point"):
        require(original[key] == reopened[key], f"bookmark changed {key}")
    # The 64-entry history has evicted 436 but still contains 480. Move off
    # the target before each navigation so an ignored click cannot pass.
    at(505)
    lookup(later["submission"], 480, "By ID")
    panel(driver.click("Open held"), sequence=436, available=True)
    panel(driver.click("Release"), held=0, available=False)
    start = driver.click("Latest")
    driver.wait("live scene", lambda: driver.event(
        "investigation", start, lambda r: r["available"] and r["sequence"] == r["current"]))
    panel(driver.click("Open bookmark"), sequence=436, available=False)

    start = driver.click("Next graphs")
    graphs = driver.wait("future graph pair", lambda: driver.event(
        "investigation", start, lambda r: r["graphs"] > 505))["graphs"]
    panel(driver.click("Open graphs"), sequence=graphs, graph=True, output=False)
    panel(driver.click("Output graph"), sequence=graphs, graph=True, output=True)
    panel(driver.click("Scene graph"), sequence=graphs, graph=True, output=False)
    if resource:
        driver.click({"counts": "Counts before Finalize", "bucket": "Bucket after Finalize",
                      "append-counts": "Counts around Append"}[resource])
    driver.click("Hide on Detailed request")
    request = driver.click("Next Detailed")
    job = driver.wait("one-shot settlement", lambda: driver.event("work-once", request))
    require(job["complete"] and job["released"], "one-shot request did not settle")
    driver.click("Investigate")
    detail = panel(driver.click("Open Work"), available=True, submission=job["submission"])
    require(detail["submission"] == job["submission"] and detail["operation"] == job["operation"]
            and detail["sequence"] > graphs, "Work button did not select the bound execution")
    panel(driver.click("Freeze"), frozen=detail["sequence"])
    start = driver.click("Export frozen")
    driver.wait("frozen Detailed", lambda: driver.event("investigation-export", start,
                lambda r: r["sequence"] == detail["sequence"]))
    driver.finish()
    if profile:
        # The Viewer exports the Profiler history at shutdown.
        require(driver.event("window-profile", match=lambda r:
                r["sequence"] == from_profile["sequence"] and r["operation"] == from_profile["operation"]
                and r["sceneSubmission"] == from_profile["submission"]), "wrong Profiler receipt")
    return detail["sequence"]


def verify_investigation(records, sequence, resource):
    rows = {r["sequence"]: r for r in records if r["event"] == "submission-evidence"}
    ui = [r for r in records if r["event"] == "investigation"]
    require(all(r["operation"] == rows[r["sequence"]]["operation"] and
                r["run"] == rows[r["sequence"]]["run"] and
                r["submission"] == rows[r["sequence"]]["primary"]["submission"] and
                r["point"] == rows[r["sequence"]]["primary"]["point"]
                for r in ui if r["sequence"]), "investigation borrowed a different submission")
    require(any(r["sequence"] == 436 and r["current"] > 500 and r["held"] == 436 and
                r["available"] for r in ui) and
            any(r["sequence"] == 436 and r["bookmark"] == 436 and not r["available"] for r in ui),
            "Hold and expired bookmark were indistinguishable")
    pair = [r["sequence"] for r in records if r["event"] == "window-publication" and r["graph"]]
    outputs = [r["sceneSubmissionSequence"] for r in records if r["event"] == "window-output" and r["graph"]]
    require(len(pair) == 1 and pair == outputs and 505 < pair[0] < sequence and
            {r["sequence"] for r in ui if r["graph"]} == set(pair), "wrong graph attachment")
    jobs = [r for r in records if r["event"] == "work-once"]
    work, = [r for r in records if r["event"] == "geometry-work" and r["sequence"] == sequence]
    require(len(jobs) == 1 and jobs[0]["list"] == work["list"] and
            jobs[0]["point"] == work["point"] and jobs[0]["run"] == rows[sequence]["run"]
            and jobs[0]["operation"] == rows[sequence]["operation"]
            and jobs[0]["submission"] == rows[sequence]["primary"]["submission"],
            "wrong or duplicate one-shot delivery")
    if resource == "append-counts":
        copy = jobs[0]["resource"]
        before, after = copy["before"], copy["after"]
        fields = ("testedInstances", "passedInstances", "requestedCount", "invalidInputs")
        require(copy["target"] == resource and copy["pass"] >= 0 and copy["resource"] >= 0
                and copy["offsetBytes"] == 0 and copy["sizeBytes"] == 16
                and before["version"] > 0 and after["version"] == before["version"] + 1
                and before["words"] == [0, 0, 0, 0] and work["effectiveCount"] > 0
                and after["words"] == [work[key] for key in fields], "wrong in-place Append readbacks")
    elif resource:
        copy = jobs[0]["resource"]
        counts = resource == "counts"
        fields = (("testedInstances", "passedInstances", "requestedCount", "invalidInputs") if counts
                  else ("requestedCount", "effectiveCount", "droppedCount", "overflow"))
        require(copy["target"] == resource and copy["position"] == ("before" if counts else "after")
                and copy["offsetBytes"] == 0 and copy["sizeBytes"] == 16 and work["effectiveCount"] > 0
                and copy["words"] == [work[key] for key in fields], "wrong Finalize readback")
    else:
        require("resource" not in jobs[0], "unrequested resource capture")
    hidden, = [i for i, r in enumerate(records) if r["event"] == "investigation" and r["hide"]]
    settled = records.index(jobs[0])
    require(records[hidden]["current"] == sequence - 1 and hidden < records.index(work) < settled
            and not any(r["event"] == "investigation" for r in records[hidden + 1:settled]),
            "investigation did not stay closed through Work delivery")


def verify_export(records, directory, event):
    doc = json.loads((directory / "execution.json").read_bytes())
    row, = [r for r in records if r["event"] == "submission-evidence" and r["sequence"] == event["sequence"]]
    require(doc["cutoff"] == str(event["cutoff"]) and doc["publication"]["sequence"] == str(row["sequence"])
            and doc["color"] == str(row["colorRevision"]) and doc["presentation"] == row["presentation"] and
            doc["output"]["producer"] == doc["primary"]["id"], "wrong frozen selection")
    for role in ("primary", "output"):
        identity = {**row[role], "run": row["run"], "operation": row["operation"]}
        require(all(doc[role]["id"][key] == str(identity[key]) for key in
                    ("run", "operation", "submission", "point", "graph")), "crossed export identity")
    result, = [r for r in records if r["event"] == "geometry-work" and r["sequence"] == row["sequence"]]
    if result["inspection"] == "Detailed":
        scene = doc["scene"]
        job, = [r for r in records if r["event"] == "work-once"
                and r["submission"] == row["primary"]["submission"]]
        capture = job.get("resource")
        require(doc["schema"] == "origo.execution/2" and scene["primary"] == doc["primary"]["id"]
                and scene["inputs"] == scene["commands"] == "available"
                and scene["section"] and scene["work"] and scene["draw"]
                and scene["work"]["append"]["capacity"] == result["capacity"]
                and scene["results"]["counts"] == [result[k] for k in
                     ("testedInstances", "passedInstances", "requestedCount", "invalidInputs")],
                "missing frozen shader or producer inputs")
        if capture:
            require(scene["target"] == capture["target"] and scene["resource"] == "available",
                    "frozen resource was not delivered")
            for boundary in ("before", "after"):
                sample = scene["results"][boundary]
                source = capture.get(boundary) if scene["target"] == "append-counts" else (
                    capture if boundary == capture["position"] else None)
                require(sample == ({"pass": str(capture["pass"]), "resource": str(capture["resource"]),
                                       "version": str(source["version"]), "words": source["words"]}
                                   if source else None), "wrong frozen header")
    keys = ("instanceSlot", "sectionIndex", "instanceGeneration", "geometryGeneration")
    expected = None if result["inspection"] == "Statistics" else [
        [item[k] for k in keys] for item in result["list"][:result["effectiveCount"]]]
    require(doc["work"]["items"] == expected and
            doc["work"]["counts"]["effective"] == result["effectiveCount"], "wrong frozen Work")


def business(records):
    # Compare a fixed prefix before the explicit future requests. Queue and Run
    # identities are local to a process, so compare the ordered scene/output steps.
    def fields(r, *keys):
        return [r[k] for k in keys]
    pubs = [fields(r, "sequence", "revision", "selectedInstance", "worldToView", "extent",
                   "verticalFovRadians", "animationPhaseSeconds", "animationPlaying", "probeStatus",
                   "uploads", "rasterDraws", "triangles", "geometryWorkStatus")
            for r in records if r["event"] == "window-publication" and r["sequence"] <= 500]
    outputs = [fields(r, "sceneSubmissionSequence", "status") for r in records
               if r["event"] == "window-output" and r["sceneSubmissionSequence"] <= 500]
    probes = [fields(r, "sequence", "key", "section") for r in records
              if r["event"] == "window-probe" and r["sequence"] <= 500]
    require([r[0] for r in pubs] == [r[0] for r in outputs] == list(range(1, 501)) and probes,
            "incomplete paired input")
    return pubs, outputs, probes


def run(args, active):
    output = args.output / ("query" if active else "control")
    output.mkdir(parents=True)
    viewer = args.viewer.resolve()
    cmd = [str(viewer), "--backend", args.backend, "--adapter", args.adapter,
           "--window-diagnostics", "--capture-submissions", "--geometry-work", "auto",
           "--capture-work-ready", "--animation-time", "0", "--window-fps", "60", "--vsync", "on"]
    if args.profile:
        cmd.extend(("--profile-window", "graph"))
    path = output / "native.log"
    with tempfile.TemporaryDirectory(prefix="origo-investigation-") as cwd:
        with path.open("wb") as log, path.open("rb") as reader:
            child = subprocess.Popen(cmd, cwd=cwd, stdout=log, stderr=subprocess.STDOUT,
                                     env=validation_environment(args.backend, strict=True))
            driver = Driver(child, reader, False)
            try:
                sequence = None
                if active:
                    sequence = investigate(driver, args.profile, args.resource)
                    verify_investigation(driver.records, sequence, args.resource)
                else:
                    driver.wait("control window", driver.window.find)
                    driver.wait("control prefix", lambda: driver.event("window-output",
                                match=lambda r: r["sceneSubmissionSequence"] >= 505), timeout=24)
                    driver.finish()
                    require(not any(r["event"] in ("investigation", "work-once") or
                                    r["event"] in ("window-publication", "window-output") and r["graph"]
                                    for r in driver.records),
                            "control started a query")
                require(any(r["event"] == "window-profile" for r in driver.records) == args.profile,
                        "unexpected Profiler coverage")
                verify_device(driver.event("device"), args.backend, args.adapter)
                verify_conditions(driver.records, "60", vsync="on")
                verify_submission_evidence(driver.records)
                delivered = verify_work(driver.records, "auto", detailed_sequence=sequence)
                verify_interactive_work(driver.records, delivered)
            finally:
                if child.poll() is None:
                    if driver.window.find():
                        driver.window.close()
                    try:
                        child.wait(timeout=6)
                    except subprocess.TimeoutExpired:
                        child.kill()
                        child.wait()
        exports = [r for r in driver.records if r["event"] == "investigation-export"]
        require([r["sequence"] for r in exports] == ([436, sequence] if active else []), "wrong exports")
        for event in exports:
            dest = output / f"scene-{event['sequence']}"
            shutil.copytree(Path(cwd) / event["path"], dest)
            verify_export(driver.records, dest, event)
    validation = validation_evidence(path.read_text(encoding="utf-8", errors="replace"),
                                     args.backend, strict=True)
    manifest = dict(command=cmd, validation=validation, detailed=sequence, resource=args.resource,
                    sha256=artifact_hashes(viewer, overlay=True, detailed=True))
    (output / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    return business(driver.records)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--viewer", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--backend", choices=("vulkan", "d3d12"), required=True)
    parser.add_argument("--adapter", required=True)
    parser.add_argument("--profile", action="store_true")
    parser.add_argument("--resource", choices=("counts", "bucket", "append-counts"))
    parser.add_argument("--snapshot-tools", nargs=2, type=Path, metavar=("INSPECTOR", "READER"),
                        help="reopen moved packages with the native CLI and isolated Python reader")
    options = parser.parse_args()
    try:
        query = run(options, True)
        require(query == run(options, False), "investigation changed the first 500 business steps")
        if options.snapshot_tools:
            check = Path(__file__).resolve().parents[3] / "src/devtools/capture/tests/check_snapshot.py"
            subprocess.run([sys.executable, "-I", "-B", "-S", check, *options.snapshot_tools,
                            options.output / "query", "--window", str(int(options.profile))],
                           check=True, timeout=60)
        print("Verified 500 paired steps, 436/480, eviction, future Work, graphs and two exports")
    except (OSError, ValueError, KeyError, subprocess.SubprocessError) as error:
        print(f"Viewer investigation failed: {error}", file=sys.stderr)
        sys.exit(1)
