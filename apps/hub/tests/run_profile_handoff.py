"""Exercise the real profiler across in-process Hub handoffs on a Windows desktop."""

import argparse
import hashlib
import json
from pathlib import Path
import tempfile

from run_handoff import (
    Handoff, add_options, deploy, launch_hub, require, shot_backend, validation_env,
)
from run_measurement import verify
from run_window_check import Driver
from viewer_test_support import verify_conditions
from tools.win32_window import WM_KILLFOCUS, WM_SETFOCUS


def verify_report(path, review, app, scene, mode):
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
    workload = h["workload"]
    verify_conditions(app.records, None, workload)
    require(h["device"] == app.event("device") and h["mode"] == mode
            and h["requireOutputTime"] and h["requireWork"]
            and workload["event"] == "viewer-window" and workload["scene"] == scene
            and workload["inspection"] == "Detailed" and workload["capacity"] is None
            and all(int(workload[k]) == review[k] for k in ("startSequence", "firstWarmup", "firstMember")),
            "Export belongs to a different configuration or collection")
    # A consistent report from another launch can still pass independent recomputation.
    # Match its rows to this window's actual publications, queue points and deliveries.
    frames = {e["sequence"]: e for e in app.records if e["event"] == "window-publication"}
    outputs = {e["sceneSubmissionSequence"]: e for e in app.records if e["event"] == "window-output"}
    deliveries = {e["sequence"]: e for e in app.records if e["event"] == "geometry-work"}
    for member in doc["members"]:
        sequence = int(member["sequence"])
        frame, output, work = frames[sequence], outputs[sequence], deliveries[sequence]
        require(sequence > review["startSequence"] and int(member["scene"]) == frame["scene"]
                and int(member["revision"]) == frame["revision"]
                and int(member["sceneGraph"]["point"]) == frame["point"]
                and int(member["outputGraph"]["point"]) == output["outputSubmissionPoint"]
                and int(member["color"]) == frame["colorRevision"]
                and member["worldToView"] == frame["worldToView"]
                and all(member["work"][k] == work[k + "Count"] for k in ("requested", "effective", "dropped")),
                f"Member {sequence} differs from the live Viewer")
    member = doc["members"][0]
    for target, key, replacement in ((member, "producerPoint", member["outputGraph"]["point"]),
                                     (s, "sceneAndWork", s["sceneAndWork"] + 1)):
        original = target[key]
        target[key] = replacement
        try:
            verify(doc)
        except ValueError:
            continue
        finally:
            target[key] = original
        raise ValueError(f"accepted modified {key}")
    return doc


class ProfileViewer(Driver):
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

    def open(self):
        self.wait_frames(len(self.records), "restored layout")
        self.click("Profiler")
        self.wait("compact", lambda: self.event("profile-ui"))
        initial = self.latest()
        require(initial["selection"] == "Live" and not initial["operation"] and not initial["popup"]
                and initial["scenePass"] is None and initial["outputPass"] is None
                and not initial["recording"] and not initial["history"] and not initial["tracked"],
                "Viewer inherited a previous session")
        self.click("Recording")
        self.wait("record popup", lambda: self.event("control", match=lambda e: e["name"] == "All"))
        self.click("All")
        self.click("Apply recording")
        self.wait("rolling history", lambda: self.event("profile-ui", match=lambda e: e["history"] >= 24))
        return initial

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

    def measurements(self, root, scene, *, compare):
        run = self.latest()["run"]
        start = self.click("Measure")
        self.wait("measurement controls", lambda: self.event(
            "control", start, lambda e: e["name"] == "Require work"))
        require(run and not any(e["event"].startswith("measurement-") for e in self.records),
                "Viewer inherited a measurement or selection")
        self.click("Require work")
        self.click("Output time")
        runs = []
        reference = None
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
            started = self.event("measurement-start", start)
            require(started and started["sequence"] == review["startSequence"]
                    and review["run"] == run and review["success"] and review["joint"] == 300,
                    "wrong Viewer run or incomplete measurement")
            self.wait_frames(len(self.records), "review")
            self.click("Export JSON")
            exported = self.wait("export", lambda: self.event("measurement-export", start))
            path = Path(exported["path"])
            require(path.parent == root and exported["success"] and exported["members"] == review["members"]
                    and path.name == f"origo-measurement-{run}-{review['cutoff']}.json",
                    "Export was not written for the active run and cutoff")
            doc = verify_report(path, review, self, scene, mode)
            s = doc["summary"]
            if compare:
                signature = [[m[k] for k in ("extent", "revision", "worldToView", "verticalFovRadians",
                                              "draws", "triangles", "tableBytes")] +
                             [m["work"][k] for k in ("requested", "effective", "dropped")]
                             for m in doc["members"]]
                require(reference is None or signature == reference, "workload changed between measurements")
                reference = signature
            self.wait_frames(len(self.records), "review saved")
            clicks = []
            for label, rank in (("P50", "p50"), ("P95", "p95"), ("Max", "max")):
                expected = int(s["sceneNs"][rank + "Operation"])
                self.click("Scene ns " + label)
                selection = self.latest("measurement-selection")
                row = next(r for r in doc["members"] if int(r["operation"]) == expected)
                require(selection["operation"] == expected and selection["sceneNs"] == s["sceneNs"][rank]
                        and selection["sequence"] == int(row["sequence"])
                        and selection["scenePoint"] == int(row["sceneGraph"]["point"]),
                        "selected the wrong frozen member")
                clicks.append(selection)
            runs.append({"mode": mode, "review": review, "selections": clicks,
                         "exportNs": exported["exportNs"], "file": path.name})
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
    first = driver.event("profile-ui", match=lambda e: e["history"] == 1)
    require(first and rows and rows[0]["operation"] == first["operation"],
            f"Initial peak candidates missing from {len(rows)} shutdown records")
    for name in ("high", "retained"):
        target = proof[name]
        row = next((e for e in rows if e["operation"] == target["operation"]), None)
        require(row, f"Missing {name} operation {target['operation']} in {len(rows)} shutdown records")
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


class ProfileHandoff(Handoff):
    driver = ProfileViewer
    detailed = True

    def exercise(self, app, mode, returning):
        run = self.runs[-1]
        if mode == "reverse-edited":
            # Fixed shots have neither a panel nor a recording. The shared handoff
            # still checks the new scene, work deliveries, resize and shutdown.
            self.finish(app)
            return

        initial = app.open()
        identity = app.latest()["run"]
        require(identity and not any(r.get("profileRun") == identity for r in self.runs),
                f"Reused profile run {identity}")
        run.update(profileRun=identity, initial=initial)
        first = mode == "courtyard" and not returning
        if first:
            run["inspection"] = app.graphs()
            verify_graph(run["inspection"])
        # The first window must still have the peak and captured graph in its rolling
        # history at shutdown. Compare Graph and All in the fresh courtyard instead.
        run["measurements"] = app.measurements(self.log.parent, mode, compare=returning)
        if first:
            run["idle"] = app.input_matrix()
            self.interrupt(app, run)
            verify_history(app, run["inspection"])
        else:
            self.finish(app)

        settled, = [e for e in app.records if e["event"] == "profile-settlement"]
        rows = [e for e in app.records if e["event"] == "window-profile"]
        require(settled["run"] == identity and not settled["pending"] and not settled["rejected"]
                and settled["retained"] == len(rows) and rows and not any(e["pending"] for e in rows)
                and all(e["run"] == identity for e in app.records if e["event"] in (
                    "window-profile", "measurement-review") or (e["event"] == "profile-ui" and e["operation"])),
                f"Unsettled or foreign profile history for run {identity}")
        expected = ["measurement-start", "measurement-review", "measurement-export"] * len(run["measurements"])
        if first:
            expected.extend(("measurement-start", "measurement-review"))
        require([e["event"] for e in app.records if e["event"].startswith("measurement-")
                 and e["event"] != "measurement-selection"] == expected,
                f"Unexpected measurement task in run {identity}")
        run["settled"] = settled

    def interrupt(self, app, run):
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
        self.finish(app)
        closing = app.event("measurement-review", start)
        require(closing and closing["run"] == run["profileRun"]
                and closing["startSequence"] == app.event("measurement-start", start)["sequence"]
                and not closing["success"] and 0 < closing["members"] < 300
                and not app.event("measurement-export", start),
                "closing Viewer lost or exported the active measurement")
        run["closing"] = closing


def run(args):
    args.output = args.output.resolve()
    args.output.mkdir(parents=True, exist_ok=False)
    log = args.output / "native.log"
    with tempfile.TemporaryDirectory(dir=args.output) as temp:
        directory = Path(temp)
        deploy(args.hub, directory)
        assets = {p.relative_to(directory).as_posix(): hashlib.sha256(p.read_bytes()).hexdigest()
                  for p in directory.rglob("*") if p.is_file()}
        with launch_hub(args, directory, log, validation_env(True), "profile", ProfileHandoff) as session:
            session.reenter(shot_backend(args))
    reports = [measurement["file"] for entry in session.runs
               for measurement in entry.get("measurements", ())]
    require(len(set(reports)) == len(reports)
            and sorted(reports) == sorted(p.name for p in args.output.glob("origo-measurement-*.json")),
            "Missing, reused or unrequested measurement export")
    result = {"pid": session.child.pid, "runs": session.runs, "assets": assets}
    (args.output / "receipt.json").write_text(json.dumps(result, indent=2), encoding="utf-8")
    print(f"Passed profile handoffs ({args.backend}), PID {session.child.pid}, {log}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    add_options(parser)
    parser.set_defaults(strict_validation=True)
    run(parser.parse_args())
