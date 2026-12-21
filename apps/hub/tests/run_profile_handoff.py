"""Exercise the real profiler across in-process Hub handoffs on a Windows desktop."""

import argparse
import copy
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import tempfile
import time

from run_handoff import click_control, require
from run_measurement import verify
from run_window_check import Driver
from viewer_test_support import validation_environment, validation_evidence
from tools.win32_window import WM_KILLFOCUS, WM_SETFOCUS, Win32Window
from tools.window_checks import WindowDriver


def verify_report(path, review):
    doc = json.loads(path.read_bytes())
    h, s = doc["header"], doc["summary"]
    doc["members"].reverse()
    verify(doc)
    require(int(h["run"]) == review["run"] and int(h["cutoff"]) == review["cutoff"]
            and h["attempts"] == review["attempts"] and s["success"] == review["success"]
            and s["members"] == review["members"] and s["pendingAtCutoff"] == review["expired"]
            and s["sceneAndWork"] == review["joint"] and s["missingRequired"] == review["missingRequired"]
            and all(s[key]["count"] == review[label] for key, label in (
                ("sceneNs", "scene"), ("outputNs", "output"), ("effectiveItems", "work"),
                ("sceneNsPerEffectiveItem", "nonzeroWork"))), "UI and export disagree")
    for mutation in ("point", "coverage"):
        bad = copy.deepcopy(doc)
        if mutation == "point":
            bad["members"][0]["producerPoint"] = bad["members"][0]["outputGraph"]["point"]
        else:
            bad["summary"]["sceneAndWork"] += 1
        try:
            verify(bad)
        except ValueError:
            continue
        raise ValueError(f"accepted modified {mutation}")
    return doc


class Courtyard(Driver):
    def latest(self, name="profile-ui"):
        self.collect()
        return next(e for e in reversed(self.records) if e["event"] == name)

    def act(self, label, action):
        self.collect()
        start = len(self.records)
        action()
        self.wait_frames(start, label)
        return start

    def at(self, name, x, y):
        self.act(name, lambda: self.window.wheel(x, y, 0))
        self.act(name, lambda: self.window.click(x, y))
        self.wait_frames(len(self.records), name)
        return self.latest()

    def open(self, backend):
        self.wait("Viewer window", self.window.find)
        self.wait("courtyard", lambda: self.event("window-publication", match=lambda e: e["sequence"] >= 12))
        require(self.event("device")["backend"] == backend and self.window.client_extent() == (1000, 780),
                "unexpected Viewer run")
        self.click("Profiler")
        self.wait("compact", lambda: self.event("profile-ui"))
        initial = self.latest()
        require(initial["selection"] == "Live" and not initial["operation"]
                and initial["scenePass"] is None and initial["outputPass"] is None
                and not initial["recording"] and not initial["history"] and not initial["tracked"],
                "Viewer inherited a previous session")
        self.click("Recording")
        self.wait("record popup", lambda: self.event("control", match=lambda e: e["name"] == "All"))
        self.click("All")
        self.click("Apply recording")
        self.wait("rolling history", lambda: self.event("profile-ui", match=lambda e: e["history"] >= 24))
        return self.latest()

    def graphs(self):
        # A right click holds the completed maximum in the track, before the next history update.
        self.act("scene hover", lambda: self.window.wheel(755, 157, 0))
        self.act("scene high", lambda: self.window.press(755, 157, right=True))
        self.act("release", lambda: self.window.release(755, 157, right=True))
        high = self.event("profile-ui", match=lambda e: e["selection"] == "Hold")
        require(high and high["sceneNs"] and not high["sceneRetained"],
                "no completed maximum")
        self.at("focus", 60, 473)
        self.at("scene", 78, 514)
        selected = self.at("consume", 120, 687)
        require(selected["scenePass"] == 7 and selected["operation"] == high["operation"],
                "timing-only source lost")
        require(self.at("track", 656, 550)["tracked"] == "Consume work", "no logical pass track")
        requested = self.at("record once", 554, 550)
        require(requested["operation"] == high["operation"] and not requested["sceneRetained"],
                "request rewrote old evidence")
        graph = self.at("jump", 514, 568)
        publication = self.event("profile-graph")
        require(graph["sceneRetained"] and graph["operation"] == publication["operation"]
                and graph["operation"] > high["operation"], "wrong retained graph")
        require(self.at("reverse from inspector", 578, 680)["scenePass"] == 0,
                "inspector failed to select the interval")
        require(self.at("consume time", 112, 721)["scenePass"] == 7, "timing lookup failed")
        self.at("output", 778, 533)
        composite = self.at("composite", 120, 569)
        require(composite["outputPass"] == 0 and composite["scenePass"] == 7, "color link failed")
        self.at("producer", 784, 533)
        frozen = self.at("freeze", 117, 449)
        require(frozen["selection"] == "Freeze" and frozen["operation"] == graph["operation"]
                and frozen["scenePass"] == 7, "freeze lost the producer")
        require(self.at("resume", 70, 449)["selection"] == "Hold", "Hold did not resume")
        self.at("freeze again", 117, 449)
        freezes = [e for e in self.records if e["event"] == "profile-freeze"]
        require(len(freezes) == 2 and all(e["accepted"] and e["bytes"] > 0
                and e["operation"] == graph["operation"]
                for e in freezes) and freezes[1]["cutoff"] > freezes[0]["cutoff"], "stale freeze")
        live = self.at("live", 22, 450)
        require(live["tracked"] == "Consume work" and live["selection"] == "Live"
                and live["sequence"] > graph["sequence"], "tracking did not follow live submissions")
        return {"high": high, "retained": graph, "graph": publication, "freezes": freezes, "live": live}

    def measurements(self, root, *, compare=True):
        run = self.latest()["run"]
        start = self.click("Measure")
        self.wait("measurement controls", lambda: self.event(
            "control", start, lambda e: e["name"] == "Require work"))
        require(run and not any(e["event"].startswith("measurement-") for e in self.records),
                "Viewer inherited a measurement or selection")
        self.click("Require work")
        self.click("Output time")
        runs = []
        for mode in (("graph", "all") if compare else ("graph",)):
            if runs:
                start = len(self.records)
                self.click("New measurement")
                self.wait("pass options", lambda: self.event(
                    "control", start, lambda e: e["name"] == "All passes"))
                self.click("All passes")
            start = len(self.records)
            self.click("Start measurement")
            review = self.wait(mode, lambda: self.event("measurement-review", start), 40)
            require(review["run"] == run and review["success"] and review["joint"] == 300,
                    "wrong Viewer run or incomplete measurement")
            self.wait_frames(len(self.records), "review")
            self.click("Export JSON")
            exported = self.wait("export", lambda: self.event("measurement-export", start))
            path = Path(exported["path"])
            require(path.parent == root, "unexpected export directory")
            doc = verify_report(path, review)
            h, s = doc["header"], doc["summary"]
            require(h["mode"] == mode and h["workload"]["scene"] == "courtyard", "wrong configuration")
            self.wait_frames(len(self.records), "review saved")
            clicks = []
            for label, rank in (("P50", "p50"), ("P95", "p95"), ("Max", "max")):
                expected = int(s["sceneNs"][rank + "Operation"])
                self.click("Scene ns " + label)
                selection = self.latest("measurement-selection")
                row = next(r for r in doc["members"] if int(r["operation"]) == expected)
                require(selection["operation"] == expected and selection["sceneNs"] == s["sceneNs"][rank]
                        and selection["scenePoint"] == int(row["sceneGraph"]["point"]),
                        "selected the wrong frozen member")
                clicks.append(selection)
            runs.append({"mode": mode, "review": review, "selections": clicks,
                         "exportNs": exported["exportNs"], "file": path.name})

        def signature(run):
            doc = json.loads((root / run["file"]).read_bytes())
            return [[m[k] for k in ("extent", "revision", "worldToView", "verticalFovRadians",
                                     "draws", "triangles", "tableBytes")] +
                    [m["work"][k] for k in ("requested", "effective", "dropped")]
                    for m in doc["members"]]
        if compare:
            require(signature(runs[0]) == signature(runs[1]), "workload changed between measurements")
        return runs

    def input_matrix(self):
        self.click("History")
        before = self.latest("window-publication")
        win = self.window
        for width, height in ((1440, 810), (640, 480), (1000, 780)):
            start = self.act("resize", lambda: win.resize(width, height))
            self.wait("layout", lambda: self.event("window-publication", start,
                      lambda e: e["extent"] == [width, height]))
            self.wait_frames(len(self.records), "stabilize")
            require(0 < self.latest()["height"] < height, "invalid layout")
            self.act("block wheel", lambda: win.wheel(width - 90, height - 50))
        self.act("panel to viewport", lambda: win.drag((430, 590), (630, 250)))
        self.click("Recording")
        require(self.latest()["popup"], "recording popup missing")
        self.act("popup blocks viewport", lambda: win.wheel(480, 315))
        self.act("dismiss", lambda: win.click(480, 315))
        self.act("start UI drag", lambda: win.press(530, 555))
        self.act("lost focus", lambda: win.post(WM_KILLFOCUS, 0, 0))
        self.act("focus", lambda: win.post(WM_SETFOCUS, 0, 0))
        self.act("abandoned drag", lambda: win.move_pointer(602, 218))
        self.act("release", lambda: win.release(602, 218))
        stable = self.latest("window-publication")
        require(all(stable[k] == before[k] for k in ("revision", "worldToView", "rasterDraws", "triangles")),
                "UI input reached camera or scene")
        selected = self.latest()
        start = self.act("viewport to panel", lambda: win.drag((520, 210), (714, 545)))
        moved = self.wait("camera movement", lambda: self.event("window-publication", start,
                          lambda e: e["worldToView"] != before["worldToView"]))
        after = self.latest()
        require(moved["revision"] == before["revision"] and after["selection"] == selected["selection"]
                and (selected["selection"] == "Live" or after["operation"] == selected["operation"]),
                "camera drag edited scene or changed selection")
        # A retained graph owns one pin. Drop the drag's Hold to leave room for all 300 members.
        require(self.at("live", 22, 450)["selection"] == "Live", "drag still owns a history pin")
        self.click("Profiler")
        last = self.latest("window-publication")
        start = self.act("hidden wheel", lambda: win.wheel(830, 592))
        self.wait("wheel", lambda: self.event("window-publication", start,
                  lambda e: e["worldToView"] != last["worldToView"]))
        start = len(self.records)
        win.minimize()
        idle = self.wait("minimized idle", lambda: self.event("profile-idle", start))
        require(not idle["pending"] and not idle["workPending"], "minimized host stopped polling")
        win.restore()
        self.wait("restored", lambda: self.event("restored", start))
        self.wait_frames(len(self.records), "rebuilt")
        return idle


def verify_graph(proof):
    graph = proof["graph"]["graph"]
    passes = {p["name"]: p for p in graph["passes"]}
    consume = passes["Consume work"]
    resources = [r["name"] for r in graph["resources"]]
    items = next(a for a in consume["accesses"] if resources[a["resource"]] == "Compact work")
    dispatch = [c for c in graph["commands"] if c["pass"] == consume["index"] and "groups" in c]
    barriers = [line for line in graph["synchronization"].splitlines()
                if f"before p{consume['index']} " in line]
    require(consume["index"] == 7 and len(dispatch) == 1 and dispatch[0]["groups"] == [1, 1, 1]
            and any(src.get("producer") == passes["Append work"]["index"] for src in items["sources"])
            and any(line.startswith(f"barrier r{items['resource']} ") for line in barriers),
            "missing work dependency, dispatch or synchronization")
    proof["consume"] = {"input": items, "dispatch": dispatch[0], "before": barriers}


def verify_history(driver, proof):
    rows = [e for e in driver.records if e["event"] == "window-profile"]
    for name in ("high", "retained"):
        target = proof[name]
        row = next(e for e in rows if e["operation"] == target["operation"])
        publication = driver.event("window-publication", match=lambda e: e["sequence"] == row["sequence"])
        require(publication and publication["point"] == row["scenePoint"]
                and publication["verticalFovRadians"] == row["fov"]
                and publication["animationPhaseSeconds"] == 2 and not publication["animationPlaying"]
                and all(publication[k] == row[k] for k in ("extent", "worldToView", "colorRevision"))
                and all(target[k] == row[k] for k in ("run", "sequence", "sceneGraph", "sceneNs", "outputGraph"))
                and row["producerPoint"] == row["scenePoint"] and row["sceneTimed"] and row["outputTimed"]
                and row["sceneGraphRetained"] == (name == "retained"), "wrong retained identity")
        if name == "high":
            available = [e["sceneNs"] for e in rows[:target["history"]]
                         if e["sceneTimed"] and e["sceneCollected"] < target["step"]]
            require(available and row["sceneCollected"] < target["step"] and row["sceneNs"] == max(available),
                    "shortcut missed the completed maximum at selection")
        else:
            require(row["scenePoint"] == proof["graph"]["graph"]["point"], "wrong graph point")
        proof[name + "Row"] = row
        proof[name + "Publication"] = publication
    require(sum(e["sceneGraphRetained"] for e in rows) == 1, "unrequested graph snapshot")
    require(not any(e["pending"] for e in rows), "Viewer closed with outstanding deliveries")


class Handoff:
    def __init__(self, child, log, backend):
        self.child = child
        self.log = log
        self.backend = backend
        self.number = 0
        self.thread = None

    def wait(self, predicate, name):
        end = time.monotonic() + 24
        while not predicate(self.log.read_text(errors="replace")):
            require(self.child.poll() is None and time.monotonic() < end, "waiting for " + name)
            time.sleep(.04)

    def window(self, app, marker):
        self.number += 1
        current = Win32Window(self.child.pid, "Origo" + app + "Window")
        start = f"Hub run {self.number} begin {app}"
        self.wait(lambda text: marker in text.partition(start)[2] and current.find(), start)
        thread = current.thread_id()
        require(thread and (not self.thread or thread == self.thread), "changed UI thread")
        self.thread = thread
        return current

    def launch(self, reader, *controls):
        hub = self.window("Hub", "passes 2")
        for name in controls:
            click_control(hub, self.log, name, self.wait)
        reader.seek(0, 2)
        click_control(hub, self.log, "run")
        if controls[0] == "menu":
            window = self.window("Sandbox", "presented output")
            return WindowDriver(self.child, reader, window, "ORIGO_SANDBOX ",
                                frame_event="profile-ui", frames_per_action=5, poll_interval=0.01)
        self.window("Viewer", '"status":"presented"')
        return Courtyard(self.child, reader, False)

    def viewer(self, reader, root):
        app = self.launch(reader, "courtyard", self.backend, "pause", "work-detailed")
        app.open(self.backend)
        proof = app.graphs()
        verify_graph(proof)
        proof["comparisons"] = app.measurements(root)
        proof["idle"] = app.input_matrix()
        # Close during a fresh collection, not just while looking at a completed report.
        start = app.click("Profiler")
        # Measure moves from the expanded history to the compact panel after reopening.
        for name in ("Measure", "New measurement", "Start measurement"):
            app.wait(name, lambda: app.event("control", start, lambda e: e["name"] == name))
            app.wait_frames(len(app.records), name + " layout")
            start = app.click(name)
        app.wait("start before close", lambda: app.event("measurement-start", start))
        app.wait("collecting", lambda: app.event("control", start, lambda e: e["name"] == "Stop measurement"))
        app.wait_frames(len(app.records), "members before close")
        require(not app.event("measurement-review", start), "measurement finished before close")
        app.window.close()
        proof["settled"] = app.wait("Viewer settlement", lambda: app.event("profile-settlement"))
        closing = app.event("measurement-review", start)
        require(closing and closing["run"] == proof["high"]["run"] == proof["settled"]["run"]
                and not closing["success"] and 0 < closing["members"] < 300
                and not app.event("measurement-export", start),
                "closing Viewer lost or exported the active measurement")
        proof["closing"] = closing
        require(not proof["settled"]["pending"] and not proof["settled"]["rejected"], "unsettled Viewer")
        verify_history(app, proof)
        return proof

    def sandbox(self, reader, repeat):
        app = self.launch(reader, "menu", self.backend)

        def ui():
            return next(r for r in reversed(app.records) if r["event"] == "profile-ui")

        require(app.window.client_extent() == (640, 360), "unexpected Sandbox default size")
        app.click("Profiler", (350, 48))
        fresh = ui()
        require(not fresh["operation"] and fresh["live"] and fresh["pass"] is None
                and not fresh["recording"], "stale Sandbox selection")
        app.click("Record")
        app.window.resize(1000, 780)
        app.wait("menu resize", lambda: any("extent=1000x780" in x for x in app.lines))
        app.wait_frames(len(app.records), "new layout")
        app.click("hold independent", (755, 128), separate_edges=True)
        app.click("focus", (60, 473))
        app.click("independent", (92, 514), separate_edges=True)
        app.click("timed pass", (110, 568), separate_edges=True)
        held = ui()
        require(not held["live"] and held["retained"] and held["pass"] == 0 and
                held["point"] < held["outputPoint"], "no retained independent graph")
        linked = None
        if not repeat:
            app.click("color link", (800, 533))
            app.click("timed pass", (110, 568), separate_edges=True)
            require(ui()["outputPass"] == 0 and ui()["pass"] == 0, "wrong output link")
            linked = ui()
            app.click("graph link", (780, 533))
            app.click("timed pass", (110, 585), separate_edges=True)
            require(ui()["pass"] == 0 and ui()["outputPass"] == 0,
                    "graph link left the output graph active")
            app.click("Clear", (33, 48))
            app.click("Triangle", (96, 48))
            require(ui()["operation"] == held["operation"] and ui()["pass"] == 0,
                    "case change retargeted original graph")
            app.wait("late delivery", lambda: app.event("delivery", match=lambda r:
                     r["workload"].startswith("Clear") and r["nextCase"] == "Triangle"))
        app.window.close()
        settled = app.wait("Sandbox settled", lambda: app.event("settled"))
        require(not any(settled[k] for k in ("pending", "timings", "rejected")), "unsettled Sandbox")
        return {"initial": fresh, "selection": held, "output": linked, "settled": settled}

    def drive(self, reader, root):
        proof = self.viewer(reader, root)
        first = self.sandbox(reader, False)
        second = self.sandbox(reader, True)
        again = self.launch(reader, "courtyard", self.backend, "work-detailed")
        fresh = again.open(self.backend)
        returned = again.measurements(root, compare=False)
        again.window.close()
        final = again.wait("Viewer return", lambda: again.event("profile-settlement"))
        require(final["run"] == fresh["run"] and not final["pending"] and not final["rejected"] and len({
            first["initial"]["run"], second["initial"]["run"], proof["high"]["run"], fresh["run"]
        }) == 4, "run identity leaked across launches")
        self.window("Hub", "passes 2").close()
        require(self.child.wait(timeout=20) == 0, "Hub shutdown failed")
        return {"viewer": proof, "sandbox": [first, second], "viewerReturn": final,
                "returnMeasurement": returned[0]}


def run(args):
    root = args.output.resolve()
    root.mkdir(parents=True, exist_ok=False)
    log = root / "native.log"
    env = validation_environment(args.backend, True)
    # Isolate Hub preferences and always launch through the in-process entry points.
    with tempfile.TemporaryDirectory(dir=root) as temp:
        directory = Path(temp)
        exe = shutil.copy2(args.hub.resolve(), directory)
        for name in ("D3D12", "shaders"):
            source = args.hub.parent / name
            if source.exists():
                shutil.copytree(source, directory / name)
        assets = {p.relative_to(directory).as_posix(): hashlib.sha256(p.read_bytes()).hexdigest()
                  for p in directory.rglob("*") if p.is_file()}
        with log.open("wb") as output, log.open("rb") as reader:
            child = subprocess.Popen([exe, "--backend", args.backend, "--window-diagnostics"],
                                     stdout=output, stderr=subprocess.STDOUT, env=env, cwd=root)
            try:
                result = Handoff(child, log, args.backend).drive(reader, root)
            finally:
                if child.poll() is None:
                    child.kill()
                    child.wait()
    text = log.read_text(encoding="utf-8", errors="replace")
    validations = []
    for number, name in enumerate(("Hub", "Viewer", "Hub", "Sandbox", "Hub",
                                   "Sandbox", "Hub", "Viewer", "Hub"), 1):
        part = text.split(f"Hub run {number} begin {name}", 1)[1]
        run, _, end = part.partition(f"Hub run {number} end {name}")
        require("Released swapchain generation" in run and
                (name == "Hub" or end.startswith(" exit=0 threadQuit=0 cleanupFailed=0")),
                f"missing teardown in {number}")
        validations.append(validation_evidence(run, args.backend, True))
    result.update(validation=validations, assets=assets)
    (root / "receipt.json").write_text(json.dumps(result, indent=2), encoding="utf-8")
    print(args.backend, "profile handoffs passed", result["viewer"]["highRow"]["operation"])


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--hub", type=Path, required=True)
    parser.add_argument("--backend", choices=("vulkan", "d3d12"), required=True)
    parser.add_argument("--output", type=Path, required=True)
    run(parser.parse_args())
