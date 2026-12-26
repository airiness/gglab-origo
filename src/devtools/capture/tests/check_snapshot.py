"""Reopen frozen execution evidence after its host exits, including rehashed broken links."""

import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile


def require(value, reason):
    if not value:
        raise ValueError(reason)


def check_graph(moved, read, reject, log, profiled):
    sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "tools/capture"))
    from graph_receipts import submissions, verify_graphs

    rows = list(submissions(log))
    versions = verify_graphs(rows, lambda name: read(moved / name), profiled)
    first = versions["quadrants"]
    output, clear, next_color = rows[1]["id"], rows[2]["id"], rows[2]["color"]

    def borrow_output(doc, meta):
        doc.update(output=first[1]["execution"]["output"], presentation="offscreen")
        meta["evidence"][0].update(output=output, presentation="offscreen")

    def invent_work(doc, meta):
        doc["work"].update(state="pending")
        meta["evidence"][0].update(work="pending")

    reject("clear-settled", borrow_output)
    reject("clear-settled", invent_work)
    reject("quadrants-settled", lambda d, m: d["output"].update(producer=clear))
    reject("quadrants-settled", lambda d, m: d["output"].update(color=next_color))
    reject("clear-pending", lambda d, m: d["primary"].update(ns=0.0))
    print("Verified four relocated independent snapshots, three receipts and five rehashed errors,"
          " profiling =", profiled)


def check_window(moved, read, reject, events, profiled):
    exports = [e for e in events if e["event"] == "investigation-export"]
    require(len(exports) == 2 and exports[0]["sequence"] == 436, "Missing Viewer selections")
    job, = [e for e in events if e["event"] == "work-once"]
    reports = []
    for detailed, export in enumerate(exports):
        sequence = export["sequence"]

        def event(kind, key="sequence"):
            row, = [e for e in events if e["event"] == kind and e[key] == sequence]
            return row

        source = event("window-publication")
        actual = event("window-output", "sceneSubmissionSequence")
        evidence = event("submission-evidence")
        work = event("geometry-work")
        report = read(moved / f"scene-{sequence}")
        reports.append(report)
        doc = report["execution"]
        require(doc["cutoff"] == str(export["cutoff"]) and doc["publication"] ==
                {key: str(source[key]) for key in ("scene", "sequence", "revision")}
                and source["point"] == actual["sceneSubmissionPoint"] == evidence["primary"]["point"]
                and source["scene"] == actual["scene"] and source["revision"] == actual["sceneRevision"]
                and actual["colorRevision"] == source["colorRevision"] == int(doc["color"])
                and actual["presentExport"] and actual["status"] == doc["presentation"]
                and actual["outputSubmissionPoint"] == evidence["output"]["point"]
                and doc["output"]["producer"] == doc["primary"]["id"], "Crossed Viewer output")
        for role in ("primary", "output"):
            raw = evidence[role]
            identity = dict(run=str(evidence["run"]), operation=str(evidence["operation"]),
                            **{key: str(raw[key]) for key in ("graph", "submission", "point")})
            require(doc[role]["id"] == identity and doc[role]["ns"] == raw["ns"]
                    and doc[role]["timing"] == raw["timing"] == ("available" if profiled else "not-selected"),
                    "Wrong Viewer graph receipt or timing")
        require((doc["profile"] is not None) == profiled and
                (not profiled or doc["profile"]["step"] == str(sequence)), "Wrong Viewer profile")
        counts = doc["work"]["counts"]
        require(counts["requested"] == work["requestedCount"] and counts["effective"] == work["effectiveCount"]
                and work["point"] == source["point"], "Wrong Work receipt")
        if detailed:
            review = report["sceneReview"]
            keys = ("instanceSlot", "sectionIndex", "instanceGeneration", "geometryGeneration")
            expected = [[item[k] for k in keys] for item in work["list"][:counts["effective"]]]
            require(job["point"] == source["point"] and job["operation"] == evidence["operation"]
                    and job["submission"] == evidence["primary"]["submission"] and job["run"] == evidence["run"]
                    and review["consumption"] == "verified" and review["commands"] == "available"
                    and review["resource"] == ("available" if "resource" in job else "not-selected")
                    and doc["scene"]["target"] == job.get("resource", {}).get("target", "none")
                    and job["list"] == work["list"] and doc["work"]["items"] == expected,
                    "Wrong one-shot delivery")
        else:
            require(report["profile"] == "execution-snapshot/1" and doc["work"]["items"] is None,
                    "Statistics bookmark gained Detailed evidence")
    old, current = reports
    require(old["run"] == current["run"] and old["packageId"] != current["packageId"]
            and int(old["cutoff"]) < int(current["cutoff"]), "Crossed Viewer snapshots")
    name = f"scene-{exports[1]['sequence']}"
    prior = old["execution"]

    def borrow_output(doc, meta):
        doc.update(output=prior["output"])
        meta["evidence"][0].update(output=prior["output"]["id"])

    reject(name, borrow_output)
    reject(name, lambda d, m: d["output"].update(producer=prior["primary"]["id"]))
    reject(name, lambda d, m: d["work"]["counts"].update(primary=prior["primary"]["id"]))
    reject(name, lambda d, m: d["scene"].update(publication=prior["publication"]))
    print("Verified two relocated Viewer snapshots, original output receipts and four rehashed errors,"
          " profiling =", profiled)


def check_investigation(root, reader, record):
    selection = root / "selection.json"
    ref = dict(schema="origo.selection/1", revision="1", primary=record["primary"]["id"],
               output=record["output"]["id"], publication=record["publication"], focus="output", section=None)
    selection.write_bytes(json.dumps(ref).encode())
    command = [sys.executable, "-B", "-I", "-S", reader]

    def run(*args, reject=False):
        result = subprocess.run([*command, *args], capture_output=True, cwd=root, timeout=10)
        require(result.returncode == int(reject), (args, result.stderr))
        if reject:
            require(b"Rejected package (investigation)" in result.stderr, result.stderr)
        else:
            return json.loads(result.stdout)

    save = ("--write-report", root, "--selection", selection, "--author", "test", "--rule-version", "1",
            "--finding", "Output submitted.", "--limits", "Presentation failed.", "--next-experiment", "Retry.")
    run(root / "independent", *save, reject=True)
    run(root / "slice", *save[:-1], "line\nbreak", reject=True)
    result = run(root / "slice", *save)
    run(root / "slice", *save, reject=True)
    report = root / result["reportDirectory"]
    meta = (root / "slice/manifest.json").read_bytes()
    key = json.loads(meta)
    expected = dict(packageId=key["packageId"], profile=key["profile"], evidenceId="snapshot",
                    manifestSha256=hashlib.sha256(meta).hexdigest(), cutoff=record["cutoff"],
                    cutoffDomain="evidence-position")
    target = root / "relocated"
    report.rename(target)
    path = target / "report.json"
    original = path.read_bytes()
    read = (target, "--open-report", "--selection", selection)
    verified = run(*read)["investigation"]
    require(verified["source"] == expected and verified["selection"] == ref, "wrong frozen source")
    for change in (lambda r: r["source"].update(packageId="x"),
                   lambda r: r["source"].update(cutoff="0"),
                   lambda r: r["source"].update(path="../slice"),
                   lambda r: r["selection"].update(revision="2"),
                   lambda r: r["selection"]["output"].update(point="1"),
                   lambda r: r.update(limits=" "), lambda r: r.update(author="a" * 1025)):
        doc = json.loads(original)
        change(doc)
        path.write_bytes(json.dumps(doc).encode())
        run(*read, reject=True)
    path.write_bytes(b'{"schema":"origo.investigation/1",' + original[1:])
    run(*read, reject=True)
    path.write_bytes(original)
    artifact = target / "evidence/execution.json"
    artifact.rename(target / "detached.json")
    run(*read, reject=True)
    print("Checked portable report, pinned selection, source binding and malformed handoffs")


def check(root, tool, reader, producer, *options):
    tool = Path(tool).resolve()
    producer = Path(producer).resolve()
    source, moved = root / "host", root / "moved"
    source.mkdir()
    moved.mkdir()
    mode = options[0] if options else None
    if mode in ("--window", "--recorded-graph"):
        # Only mutate disposable copies. The original producer has already exited.
        log = (producer / "native.log").read_text(encoding="utf-8", errors="replace")
        packages = (producer.glob("scene-*") if mode == "--window"
                    else (producer / "exports").iterdir())
        for path in packages:
            if path.is_dir():
                shutil.copytree(path, source / path.name)
    elif mode == "--recorded-scene":
        # The same twelve originals must survive all destructive reader tests.
        for phase in ("early", "late"):
            for sequence in range(1, 7):
                name = f"{phase}-{sequence}"
                shutil.copytree(producer / name, source / name)
    elif mode == "--graph":
        command = [producer, Path(options[1]).resolve(), "--snapshots", source, "--backend", options[2]]
        result = subprocess.run(command, cwd=source, stdout=subprocess.PIPE)
        log = result.stdout.decode("utf-8", errors="replace")
        print(log)
        if result.returncode == 77:
            sys.exit(77)
        result.check_returncode()
    else:
        args = ([options[1], options[2], "--bindings"] if mode == "--scene" else
                [options[0], "--snapshots"] if options else [])
        subprocess.run([producer, *args, source], cwd=source, check=True)
    for path in source.iterdir():
        shutil.move(path, moved / path.name)
    source.rmdir()
    standalone = shutil.copyfile(reader, moved / "reader.pyz")

    def read(path, *, broken=False):
        for cmd in ([tool, "inspect"], [sys.executable, "-I", "-B", "-S", standalone]):
            result = subprocess.run([*cmd, path], cwd=moved, capture_output=True, text=True)
            require(result.returncode == int(broken), (cmd, path, result.stdout, result.stderr))
        if not broken:
            report = json.loads(result.stdout)
            original = json.loads((path / "execution.json").read_bytes())
            require(report["execution"] == original, "Reader lost snapshot fields")
            return report

    def change_package(name, change, check):
        path = moved / name
        manifest = path / "manifest.json"
        artifact = path / "execution.json"
        old_meta, old_data = manifest.read_bytes(), artifact.read_bytes()
        doc, meta = json.loads(old_data), json.loads(old_meta)
        change(doc, meta)
        data = json.dumps(doc).encode("utf-8")
        meta["artifacts"][0].update(bytes=str(len(data)), sha256=hashlib.sha256(data).hexdigest())
        try:
            artifact.write_bytes(data)
            manifest.write_text(json.dumps(meta), encoding="utf-8")
            check(path)
        finally:
            artifact.write_bytes(old_data)
            manifest.write_bytes(old_meta)

    def reject(name, change):
        change_package(name, change, lambda path: read(path, broken=True))

    if mode in ("--graph", "--recorded-graph", "--window"):
        require(options[-1] in ("0", "1"), "Specify the expected profiling configuration")
        profiled = options[-1] == "1"
        if mode == "--window":
            events = [json.loads(line.split(" ", 1)[1]) for line in log.splitlines()
                      if line.startswith("ORIGO_VIEWER ")]
            check_window(moved, read, reject, events, profiled)
        else:
            check_graph(moved, read, reject, log, profiled)
        return

    if mode in ("--scene", "--recorded-scene"):
        def package(sequence):
            return moved / f"late-{sequence}"

        def history(expected_gap=None, *, error=None):
            command = [sys.executable, "-B", "-I", "-S", standalone, package(3),
                       "--override-history", package(4), package(5), package(6)]
            result = subprocess.run(command, cwd=moved, capture_output=True, text=True)
            if error:
                require(result.returncode == 1 and error in result.stderr,
                        (result.stdout, result.stderr))
                return
            require(result.returncode == 0, result.stderr)
            report = json.loads(result.stdout)
            require(report["overrideHistory"] == dict(through="4" if expected_gap else "6",
                    gap=expected_gap, verifiedConsumption=["3", "4", "5", "6"]),
                    "override coverage leaked across a missing edit")

        reports = []
        runs = set()
        for sequence in range(1, 7):
            first = read(moved / f"early-{sequence}")
            last = read(package(sequence))
            a, b = first["execution"], last["execution"]
            runs.add(b["primary"]["id"]["run"])
            require(len(runs) == 1, "scene packages belong to different runs")
            s, t = a["scene"], b["scene"]
            require(first["profile"] == last["profile"] == "execution-snapshot/2"
                    and a["schema"] == b["schema"] == "origo.execution/2"
                    and first["packageId"] != last["packageId"]
                    and int(first["cutoff"]) < int(last["cutoff"])
                    and a["primary"] == b["primary"] and a["publication"] == b["publication"]
                    and b["publication"]["sequence"] == str(sequence), "wrong freeze boundary")
            require(s == dict(t, results=s["results"], resource=s["resource"])
                    and s["results"] == dict(before=None, after=None, counts=None, check=None)
                    and first["sceneReview"]["consumption"] == "pending"
                    and last["sceneReview"]["consumption"] == "verified",
                    "delivery crossed the frozen cutoff")
            resource = {2: "append-counts", 3: "counts", 4: "bucket"}.get(sequence, "none")
            require(t["target"] == resource and (s["resource"], t["resource"]) ==
                    (("pending", "available") if resource != "none" else ("not-selected",)*2),
                    "wrong named capture lifetime")
            require(t["commands"] == t["inputs"] == "available"
                    and t["work"]["append"]["capacity"] == 2
                    and t["work"]["finalize"]["groups"] == [1, 1, 1]
                    and t["draw"]["firstIndex"] == (3 if sequence == 1 else 6)
                    and t["section"]["indices"] == ([2, 3, 0] if sequence == 1 else [3, 0, 1])
                    and t["results"]["counts"] == [1, 1, 2, 0], "wrong producer data")
            reports.append(t)
        left, right = [s["section"]["binding"]["geometry"] for s in reports[:2]]
        require(left["generation"] == right["generation"] and left["slot"] != right["slot"],
                "geometry slots collapsed")
        require(reports[1]["results"]["before"]["words"] == [0]*4
                and reports[1]["results"]["after"]["words"] == [1, 1, 2, 0]
                and reports[2]["results"]["before"]["words"] == [1, 1, 2, 0]
                and reports[3]["results"]["after"]["words"] == [2, 2, 0, 0],
                "unexpected header values")
        require([r["uploadBytes"] for r in reports[2:]] == ["0", "0", "0", "32"]
                and all(r["edit"] for r in reports[3:]), "zero-upload edits lost")
        history()
        # Identical consumption cannot prove the clear at 5. Claiming the still-live
        # override from 4 as the predecessor at 6 must also fail across valid packages.
        previous = reports[3]["section"]["binding"]["overrideMaterial"]
        require(previous and reports[4]["section"]["binding"]["effectiveMaterial"] == previous
                and reports[4]["section"]["binding"]["overrideMaterial"] is None,
                "expected a clear without a material change")

        def replay_consumption(doc, _):
            scene = doc["scene"]
            scene["edit"] = None
            # The list order is local to each execution. Replay only the consumed values.
            old = reports[3]["results"]["check"]
            current = scene["results"]["check"]
            replay = dict(old, listIndex=current["listIndex"])
            require(replay == current, "consumption control changed more than the edit")
            scene["results"]["check"] = replay

        change_package("late-5", replay_consumption, lambda p: history("5"))

        def stale_override(path):
            read(path)
            history(error="Broken override transition")
        change_package("late-6", lambda d, m: d["scene"]["edit"].update(previous=previous),
                       stale_override)

        # Keep every local reference consistent. Only the ordered history can detect reuse.
        def replace_primary(changes):
            def change(doc, meta):
                for key in (doc["primary"]["id"], doc["scene"]["primary"],
                            doc["work"]["counts"]["primary"], meta["evidence"][0]["primary"]):
                    key.update(changes)
            return change

        def crossed_publication(path):
            read(path)
            history(error="Crossed override history")

        checkpoint = reports[2]["primary"]
        change_package("late-4", replace_primary(checkpoint), crossed_publication)
        for key in ("operation", "graph", "submission"):
            change_package("late-6", replace_primary({key: checkpoint[key]}), crossed_publication)
        for point in (reports[4]["primary"]["point"], checkpoint["point"]):
            change_package("late-6", replace_primary(dict(point=point)), crossed_publication)
        # Unrelated graphics submissions may intervene between consecutive publications.
        later = str(int(reports[5]["primary"]["point"]) + 1)
        change_package("late-6", replace_primary(dict(point=later)), lambda p: history())

        def missing_inputs(path):
            report = read(path)
            require(report["sceneReview"]["consumption"] == "missing-inputs"
                    and report["sceneReview"]["resource"] == "available", "wrong dependency scope")
        change_package("late-2", lambda d, m: d["scene"].update(inputs="failed", section=None),
                       missing_inputs)

        # The bucket records requested and effective items, not how many instances passed.
        require(reports[3]["work"]["frustumCulling"] is False, "expected unculled Work")
        for counts in ([1, 0, 2, 0], [3, 3, 2, 0], [2, 1, 2, 0], [1, 1, 2, 1]):
            reject("late-4", lambda d, m: d["scene"]["results"].update(counts=counts))

        def culled(doc, _):
            doc["scene"]["work"]["frustumCulling"] = True
            doc["scene"]["results"]["counts"] = [2, 1, 2, 0]
        change_package("late-4", culled, read)

        # A failed Work delivery can still preserve the independently captured raw header.
        def failed_work(doc, meta):
            doc["work"].update(state="failed", counts=None, payload="absent", items=None)
            meta["evidence"][0].update(work="failed", payload="absent")
            results = doc["scene"]["results"]
            results.update(counts=None, check=None)
            results["before"]["words"] = [1, 1, 2, 1]
        change_package("late-3", failed_work, read)

        for dispatch in ("append", "finalize"):
            for field in ("index", "pass"):
                def reuse_command(doc, _):
                    scene = doc["scene"]
                    scene["draw"]["key"][field] = scene["work"][dispatch]["key"][field]
                reject("late-2", reuse_command)

        def reversed_order(doc, _):
            scene = doc["scene"]
            # Draw retains its early command index but claims a pass after Finalize.
            scene["draw"]["key"]["pass"] = str(int(scene["work"]["finalize"]["key"]["pass"]) + 1)
        reject("late-4", reversed_order)

        # A view cannot depend on its own pass or a later one.
        for offset in (0, 1):
            def wrong_source(doc, _):
                work = doc["scene"]["work"]
                work["bucket"]["producer"] = str(int(work["finalize"]["key"]["pass"]) + offset)
            reject("late-4", wrong_source)

            def wrong_geometry(doc, _):
                draw = doc["scene"]["draw"]
                draw["geometryData"]["producer"] = str(int(draw["key"]["pass"]) + offset)
            reject("late-4", wrong_geometry)

        # The early snapshot has commands but no delivered counts, items or resource samples.
        def delivery(state, *, omit_commands=False):
            def change(doc, meta):
                doc["work"]["state"] = meta["evidence"][0]["work"] = state
                if omit_commands:
                    doc["scene"]["work"] = None
            return change

        for state in ("budget-full", "failed"):
            change_package("early-1", delivery(state), read)
            reject("early-1", delivery(state, omit_commands=True))
        change_package("early-1", delivery("not-selected", omit_commands=True), read)
        for mutate in (
                lambda s: s["primary"].update(point="1"),
                lambda s: s["work"]["append"].update(capacity=1),
                lambda s: s["work"]["finalize"]["counts"].update(resource="999"),
                lambda s: s["work"]["bucket"].update(input="1", output="2"),
                lambda s: s["work"]["bucket"].update(output="2"),
                lambda s: s.update(draw=None),
                lambda s: s.update(work=None),
                lambda s: s["draw"].update(firstIndex=3),
                lambda s: s["results"]["after"].update(version="1"),
                lambda s: s["results"].update(after=None),
                lambda s: s["results"]["before"]["words"].__setitem__(2, 1),
                lambda s: s["results"]["check"]["geometry"].update(slot=left["slot"]),
                lambda s: s["results"]["check"]["indices"].__setitem__(0, 2),
                lambda s: s["section"]["indices"].__setitem__(0, 2),
                lambda s: s["section"]["objectToWorld"].__setitem__(12, 0),
                lambda s: s["section"]["upload"].update(sizeBytes="16")):
            reject("late-2", lambda d, m: mutate(d["scene"]))
        reject("early-2", lambda d, m: d["scene"].update(results=reports[1]["results"]))
        history()
        print("Verified scene snapshots with both readers, rehashed errors and override history")
        return

    if not options:
        read(moved / "blocked", broken=True)
        record = read(moved / "slice")["execution"]
        check_investigation(moved, standalone, record)
        require(record["work"]["items"] == [[4, 2, 1, 8], [5, 0, 4, 7]] and
                record["work"]["first"] == 1 and record["presentation"] == "failed" and
                record["output"]["id"]["point"] == str(2**64 - 1), "Incorrect frozen range")
        other = read(moved / "independent")["execution"]
        require(other["publication"] is None and other["output"] is None and
                other["work"]["state"] == "not-selected", "Independent graph invented scene data")
        reject("slice", lambda d, m: d["output"]["producer"].update(point="1"))
        reject("slice", lambda d, m: d["output"].update(color="3"))
        reject("slice", lambda d, m: d["work"]["items"].pop())
        reject("slice", lambda d, m: d["work"]["items"][0].__setitem__(0, True))
        reject("slice", lambda d, m: d["work"]["counts"]["primary"].update(run="1"))
        reject("slice", lambda d, m: d["work"].update(first=2**32 - 1))
        reject("independent", lambda d, m: m.update(cutoff="99"))
        print("Checked two CPU snapshots and seven rehashed counterexamples with both readers")
        return

    profiled = options[1] == "1"
    for scenario in ("timing", "early", "work"):
        a, b = (read(moved / (scenario + suffix)) for suffix in ("-a", "-b"))
        require(a["packageId"] != b["packageId"] and a["run"] == b["run"] and
                int(a["cutoff"]) < int(b["cutoff"]), "Versions are not independent")
        first, last = a["execution"], b["execution"]
        require(first["primary"]["id"] == last["primary"]["id"] and
                first["publication"] == last["publication"] and
                first["color"] == last["color"], "Lost the held identity")
        for doc in (first, last):
            require(doc["output"] is None and doc["presentation"] == "none" and
                    doc["skip"] == "not-ready", "Acquisition skip acquired an output")
            work = doc["work"]
            available = doc is last or scenario == "work"
            if available:
                require(work["state"] == work["payload"] == "available" and work["items"] == [] and
                        work["counts"]["requested"] == 25 and work["counts"]["effective"] == 0,
                        "Delivered empty Work confused with missing Work")
            else:
                require(work["state"] == "pending" and work["counts"] is None and
                        work["items"] is None, "Late Work leaked into first version")
            timed = doc is last or scenario != "work"
            expected = ("available" if timed else "pending") if profiled else "not-selected"
            require(doc["primary"]["timing"] == expected and
                    (doc["profile"] is not None) == profiled, "Incorrect timing or profile coverage")
        if profiled:
            require(first["profile"]["position"] == last["profile"]["position"] and
                    int(first["profile"]["cutoff"]) <= int(last["profile"]["cutoff"]),
                    "Profile cutoff moved backwards")
    reject("timing-a", lambda d, m: d.update(presentation="presented"))
    reject("timing-a", lambda d, m: d["work"].update(counts={"effective": 0, "requested": 0}))
    reject("timing-a", lambda d, m: d["dictionary"].update(time="ms"))
    reject("timing-b", lambda d, m: d["work"]["counts"]["publication"].update(sequence="0"))
    reject("timing-b", lambda d, m: d["primary"]["id"].update(submission="9"))
    reject("timing-b", lambda d, m: m.update(cutoffDomain="history-position"))
    if profiled:
        reject("work-a", lambda d, m: d["primary"].update(ns=0.0))
        reject("work-b", lambda d, m: d["profile"].update(cutoff="0"))
    print("Checked three Viewer handoffs using both readers, profiling =", profiled)


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as directory:
        check(Path(directory), *sys.argv[1:])
