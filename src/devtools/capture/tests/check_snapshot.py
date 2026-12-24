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


def check(root, tool, reader, producer, *viewer):
    source, moved = root / "host", root / "moved"
    source.mkdir()
    moved.mkdir()
    scene_case = viewer and viewer[0] == "--scene"
    args = ([viewer[1], viewer[2], "--bindings"] if scene_case else
            [viewer[0], "--snapshots"] if viewer else [])
    subprocess.run([producer, *args, source], cwd=source, check=True)
    for path in source.iterdir():
        path.rename(moved / path.name)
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

    if scene_case:
        def package(sequence):
            return moved / f"late-{sequence}"

        def history(expected_gap=None):
            command = [sys.executable, "-B", "-I", "-S", standalone, package(3),
                       "--override-history", package(4), package(5), package(6)]
            report = json.loads(subprocess.check_output(command, cwd=moved))
            require(report["overrideHistory"] == dict(through="4" if expected_gap else "6",
                    gap=expected_gap, verifiedConsumption=["3", "4", "5", "6"]),
                    "override coverage leaked across a missing edit")

        reports = []
        for sequence in range(1, 7):
            first = read(moved / f"early-{sequence}")
            last = read(package(sequence))
            a, b = first["execution"], last["execution"]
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
        change_package("late-5", lambda d, m: d["scene"].update(edit=None), lambda p: history("5"))
        def missing_inputs(path):
            report = read(path)
            require(report["sceneReview"]["consumption"] == "missing-inputs"
                    and report["sceneReview"]["resource"] == "available", "wrong dependency scope")
        change_package("late-2", lambda d, m: d["scene"].update(inputs="failed", section=None),
                       missing_inputs)
        for mutate in (
                lambda s: s["primary"].update(point="1"),
                lambda s: s["work"]["append"].update(capacity=1),
                lambda s: s["work"]["finalize"]["counts"].update(resource="999"),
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
        print("Verified 12 scene snapshots, two coverage gaps and 15 rehashed errors with both readers")
        return

    if not viewer:
        record = read(moved / "slice")["execution"]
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

    profiled = viewer[1] == "1"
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
