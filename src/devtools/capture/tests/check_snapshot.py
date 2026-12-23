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
    args = [viewer[0], "--snapshots"] if viewer else []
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

    def reject(name, change):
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
            read(path, broken=True)
        finally:
            artifact.write_bytes(old_data)
            manifest.write_bytes(old_meta)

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
