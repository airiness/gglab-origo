"""Exercise the Sandbox profiler on the real menu and independently check its reports."""

import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import sys

from run_graph_overlay import check_layers, d3d12_evidence, environment
from apps.viewer.tests.run_measurement import NO_SCOPE, verify, window_negatives
from tools.win32_window import Win32Window
from tools.window_checks import WindowDriver


def require(ok, reason):
    if not ok:
        raise ValueError(reason)


class Driver(WindowDriver):
    def __init__(self, child, stream):
        super().__init__(child, stream, Win32Window(child.pid, "OrigoSandboxWindow"), "ORIGO_SANDBOX ",
                         frame_event="profile-ui", frames_per_action=5, poll_interval=0.01)

    def ui(self):
        return next(r for r in reversed(self.records) if r["event"] == "profile-ui")

    def check(self, output, backend):
        self.wait("window", self.window.find)
        self.wait("first presentation", lambda: any("presented output" in x for x in self.lines))
        self.window.resize(1000, 780)
        self.wait("resize", lambda: any("extent=1000x780" in x for x in self.lines))
        self.click("Profiler", (350, 48))
        require(not self.ui()["recording"] and not self.ui()["operation"], "recording started on open")
        start = self.click("Record")
        diagnostics = "Graph diagnostics"
        self.wait("timed graph", lambda: self.event("delivery", start))
        self.click("hold independent", (755, 128), separate_edges=True)
        held = self.ui()
        require(not held["live"] and held["retained"] and held["height"], "no independent graph held")
        self.click("focus", (60, 473))
        self.click("independent", (92, 514), separate_edges=True)
        self.click("timed pass", (110, 568), separate_edges=True)
        held = self.ui()
        require(held["pass"] == 0 and held["workload"].startswith(diagnostics),
                "wrong independent pass selected")
        for label, x in (("Clear", 33), ("Triangle", 96), (diagnostics, 224)):
            start = self.click(label, (x, 48))
            self.wait(label, lambda: self.event("operation", start,
                      lambda r: r["workload"].startswith(label)))
            require(self.ui()["operation"] == held["operation"] and self.ui()["pass"] == 0,
                    "case switch retargeted the held pass")
        self.click("Live", (23, 452))
        require(self.ui()["live"], "live history did not resume")
        self.click("Measure")
        self.click("All passes")
        self.click("Output time")
        start = self.click("Start measurement")
        self.click("Clear", (33, 48))
        partial = self.wait("switch cutoff", lambda: self.event("review", start))
        require(partial["case"] == diagnostics and 0 < partial["members"] < 300
                and partial["pending"] > 0 and not partial["success"], "missing in-flight cutoff")
        self.wait_frames(len(self.records), "partial report")
        self.export(output, backend, partial, "configuration-changed")
        self.click("New measurement")
        self.click("Triangle", (96, 48))
        start = self.click("Start measurement")
        self.window.click(350, 48)
        complete = self.wait("hidden collection", lambda: self.event("review", start), 40)
        require(complete["case"] == "Triangle" and complete["success"]
                and complete["members"] == 300 and complete["attempts"] == 302,
                "unexpected hidden measurement result")
        recent = self.records[:self.records.index(complete)][-300:]
        require(not any(r["event"] == "profile-ui" for r in recent)
                and sum(r["event"] == "operation" for r in recent) >= 90, "panel stayed open")
        self.click("reopen", (350, 48))
        require(not self.ui()["height"], "expected compact mode")
        self.click("Measure")
        doc = self.export(output, backend, complete, "complete")
        self.wait_frames(len(self.records), "export path")
        start = self.click("Graph ns P95")
        selected = self.wait("P95 selection", lambda: self.event("member", start))
        require(selected["operation"] == int(doc["summary"]["sceneNs"]["p95Operation"])
                and selected["workload"].startswith("Triangle"), "wrong frozen member")
        self.window.close()
        require(self.process.wait(timeout=10) == 0, "Sandbox close failed")
        self.collect()
        settled = self.event("settled")
        require(settled and not any(settled[k] for k in ("pending", "timings", "rejected")),
                "unsettled profiler on close")
        window_negatives(doc)
        operations = {r["operation"]: r for r in self.records if r["event"] == "operation"}
        seen = set()
        switches = set()
        for r in self.records:
            if r["event"] != "delivery":
                continue
            original = operations[r["operation"]]
            pair = (r["graph"], r["point"])
            allowed = ((original["independent"], original["point"]),
                       (original["output"], original["outputPoint"]))
            require(pair in allowed and pair not in seen and r["workload"] == original["workload"],
                    "late result attributed to the wrong graph")
            seen.add(pair)
            previous = r["workload"].split(" / ")[0]
            if previous != r["nextCase"]:
                switches.add((previous, r["nextCase"]))
        require({(diagnostics, "Clear"), ("Clear", "Triangle"), ("Triangle", diagnostics)}
                <= switches, "missing cross-case deliveries")
        require(len(seen) == len(operations) * 2 and all(
            r["valid"] and r["point"] + 1 == r["outputPoint"] and r["retained"]
            and r["draws"] == int(r["workload"].startswith("Triangle")) for r in operations.values()),
            "missing timing, invalid graph or incorrect independent commands")
        return {"run": settled["run"], "operations": len(operations), "deliveries": len(seen),
                "switches": sorted(switches), "held": held, "p95": selected,
                "complete": complete, "partial": partial, "settled": settled}

    def export(self, output, backend, review, stop):
        start = self.click("Export JSON")
        event = self.wait("export", lambda: self.event("export", start))
        path = Path(event["path"])
        require(path.parent == output and event["exportNs"] > 0, "unexpected export")
        report = json.loads(path.read_bytes())
        header, summary = report["header"], report["summary"]
        report["members"].reverse()
        verify(report)
        require(header["schema"] == "origo.measurement/3" and header["host"] == "sandbox"
                and header["device"]["backend"] == backend
                and header["anchor"] == "independent-graph" and int(header["run"]) == review["run"]
                and header["mode"] == "all" and header["requireOutputTime"]
                and header["workload"]["case"] == review["case"] and summary["stop"] == stop
                and event["success"] == summary["success"] == review["success"]
                and summary["members"] == review["members"]
                and summary["pendingAtCutoff"] == review["pending"], "review and report differ")
        previous = None
        for row in reversed(report["members"]):
            require(all(c["scope"] == NO_SCOPE for c in row["counters"]),
                    "Sandbox draw totals cannot be pinned as operation counters")
            require(row["workload"].startswith(review["case"]) and row["scene"] == row["sequence"] == "0"
                    and row["work"]["state"] == "not-selected" and int(row["color"]) > 0,
                    "invented scene or unrelated work")
            if previous:
                require(int(row["hostStartNs"]) - int(previous["hostStartNs"]) == int(row["hostIntervalNs"]),
                        "host interval was not measured between operations")
            if row["sceneGraph"]["state"] == "available":
                require(row["sceneGraph"]["passes"][0]["name"] == review["case"], "wrong case pass")
            previous = row
        return report


def run(args):
    output = args.output.resolve()
    output.mkdir(parents=True, exist_ok=False)
    exe = args.sandbox.resolve()
    command = [str(exe), "--graph-overlay", "--background", "--backend", args.backend,
               "--profile-diagnostics"]
    if args.adapter:
        command.extend(("--adapter", args.adapter))
    log = output / "native.log"
    with log.open("wb") as writer, log.open("rb") as reader:
        child = subprocess.Popen(command, cwd=output, stdout=writer, stderr=subprocess.STDOUT,
                                 env=environment(args.backend, True))
        driver = Driver(child, reader)
        try:
            manifest = driver.check(output, args.backend)
        finally:
            if child.poll() is None:
                if driver.window.find():
                    driver.window.close()
                try:
                    child.wait(timeout=8)
                except subprocess.TimeoutExpired:
                    child.kill()
                    child.wait()
    text = log.read_text(encoding="utf-8", errors="replace")
    if args.backend == "vulkan":
        check_layers(text, "sync")
        manifest["validation"] = "sync"
    else:
        evidence = d3d12_evidence(text, allowed_warnings=())
        require(evidence["status"] == "passed", "D3D12 diagnostic failure")
        manifest["validation"] = evidence
    manifest["sha256"] = hashlib.sha256(exe.read_bytes()).hexdigest()
    (output / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    print(args.backend, "Sandbox profile verified", manifest["run"])


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sandbox", type=Path, required=True)
    parser.add_argument("--backend", choices=("vulkan", "d3d12"), required=True)
    parser.add_argument("--adapter")
    parser.add_argument("--output", type=Path, required=True)
    run(parser.parse_args())
