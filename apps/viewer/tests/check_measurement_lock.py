"""Exercise investigation policy during a real fixed Viewer measurement."""

import argparse
import json
from pathlib import Path
import subprocess

from run_window_check import Driver, verify_submission_evidence
from run_measurement import verify
from viewer_test_support import require, validation_environment, validation_evidence, verify_device


def check(driver, directory, kind):
    driver.wait("Viewer window", driver.window.find)
    driver.wait("settled window", lambda: driver.event(
        "window-publication", match=lambda r: r["sequence"] >= 12))

    def control(name, start):
        driver.wait(name, lambda: driver.event("control", start, lambda r: r["name"] == name))
        driver.wait_frames(len(driver.records), name)

    # Use the same pre-existing frozen result and plan in all three cases.
    control("Latest", driver.click("Investigate", separate_edges=True))
    driver.click("Latest")
    control("Export frozen", driver.click("Freeze"))
    frozen = next(r for r in reversed(driver.records) if r["event"] == "investigation")
    require(frozen["frozen"] and frozen["cutoff"], "missing frozen snapshot")
    driver.click("Investigate")
    control("Measure", driver.click("Profiler"))
    control("Start measurement", driver.click("Measure"))
    driver.click("Graph")
    driver.click("Require work")
    driver.click("Output time")
    start = driver.click("Start measurement")
    request = driver.wait("measurement start", lambda: driver.event("measurement-start", start))
    control("Stop measurement", start)
    driver.click("Profiler")
    if kind != "quiet":
        active = driver.click("Investigate", separate_edges=True)
        control("Latest", active)
        driver.click("Latest")
        if kind == "denied":
            # The driver reuses the last known button locations from before the lock.
            for name in ("Export frozen", "Next Detailed", "Next graphs", "Hold", "Freeze"):
                driver.click(name)
            locked = driver.records[active:]
            enabled = {r["name"] for r in locked if r["event"] == "control"}
            require(not enabled.intersection({"Export frozen", "Next Detailed", "Next graphs", "Hold", "Freeze"})
                    and not driver.event("investigation-export", active)
                    and not list(directory.glob("origo-execution-*")),
                    "unplanned capture or retention allowed while measuring")
        driver.click("Investigate")
    require(not driver.event("measurement-review", start), "requests missed the running window")
    review = driver.wait("review", lambda: driver.event("measurement-review", start), timeout=40)
    require(review["success"] and review["joint"] == review["members"] == 300
            and review["attempts"] == 302 and review["startSequence"] == request["sequence"]
            and not driver.event("work-once"), f"measurement changed: {review}")
    control("Measure", driver.click("Profiler"))
    control("Export JSON", driver.click("Measure"))
    export = driver.click("Export JSON")
    report = driver.wait("measurement export", lambda: driver.event("measurement-export", export))
    doc = json.loads(Path(report["path"]).read_bytes())
    verify(doc)
    members = doc["members"]
    first = request["sequence"] + 3
    require(doc["header"]["warmup"] == 2 and len(members) == 300
            and sorted(int(r["sequence"]) for r in members) == list(range(first, first + 300))
            and review["scene"] == review["output"] == review["work"] == 300
            and all(int(r["hostTiming"]["poll"]["calls"]) == 1 for r in members),
            "shifted membership, timing density or polling")
    work = [r for r in driver.records if r["event"] == "geometry-work"
            and first <= r["sequence"] < first + 300]
    require(len(work) == 300 and all(r["inspection"] == "Statistics"
            and r["effectiveCount"] == r["requestedCount"] == 25 for r in work),
            "investigation changed the measurement workload")
    if kind == "denied":
        require(not driver.event("investigation-export", start)
                and not list(directory.glob("origo-execution-*")), "automatic export on unlock")
        driver.click("Profiler")
        control("Export frozen", driver.click("Investigate", separate_edges=True))
        accepted = driver.click("Export frozen")
        result = driver.wait("explicit export after unlock", lambda: driver.event(
            "investigation-export", accepted))
        require(result["sequence"] == frozen["frozen"] and result["cutoff"] == frozen["cutoff"]
                and (directory / result["path"] / "manifest.json").is_file(),
                "the denied request replaced the frozen snapshot")
    return review


def run(args, kind):
    output = args.output.resolve() / kind
    output.mkdir(parents=True)
    cmd = [str(args.viewer.resolve()), "--backend", args.backend, "--adapter", args.adapter,
           "--window-diagnostics", "--animation-time", "0", "--window-fps", "60", "--vsync", "on",
           "--capture-submissions", "--geometry-work", "auto", "--capture-work-ready"]
    log = output / "native.log"
    with log.open("wb") as sink, log.open("rb") as stream:
        child = subprocess.Popen(cmd, cwd=output, stdout=sink, stderr=subprocess.STDOUT,
                                 env=validation_environment(args.backend, True))
        try:
            driver = Driver(child, stream, False)
            review = check(driver, output, kind)
            driver.finish()
        finally:
            if child.poll() is None:
                child.kill()
                child.wait()
    verify_device(driver.event("device"), args.backend, args.adapter)
    verify_submission_evidence(driver.records)
    validation_evidence(log.read_text(encoding="utf-8", errors="replace"), args.backend, True)
    print(kind, review["joint"], "joint members")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--viewer", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--backend", choices=("vulkan", "d3d12"), required=True)
    parser.add_argument("--adapter", required=True)
    args = parser.parse_args()
    for scenario in ("denied", "quiet", "summary"):
        run(args, scenario)
