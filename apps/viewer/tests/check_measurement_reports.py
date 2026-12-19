"""Check the shared report writer with controlled submissions and no GPU or window."""

import copy
import json
from pathlib import Path
import subprocess
import sys
import tempfile

from run_measurement import require, verify


def reject(document, change):
    altered = copy.deepcopy(document)
    change(altered)
    try:
        verify(altered)
    except ValueError:
        return
    raise AssertionError("accepted an altered measurement")


def check(root):
    def read(name, anchor, stop, success=False):
        doc = json.loads((root / (name + ".json")).read_text(encoding="utf-8"))
        header, summary = doc["header"], doc["summary"]
        require(header["host"] == "fixture" and header["anchor"] == anchor
                and summary["stop"] == stop and summary["success"] == success, "incorrect report")
        doc["members"].reverse()
        verify(doc)
        return doc

    coverage = read("coverage", "scene-submission", "complete")
    stats = coverage["summary"]
    require(stats["members"] == 300 and stats["sceneNs"]["count"] == 298
            and stats["effectiveItems"]["count"] == 295 and stats["sceneAndWork"] == 294
            and stats["sceneNsPerEffectiveItem"]["count"] == 293
            and stats["zeroWorkExcluded"] == 1 and stats["missingRequired"] == 2
            and stats["outputNs"] == {"count": 0}, "incorrect independent denominators")
    require(all(row["acquireSkip"] == "not-ready" and row["presentation"] == "no-output"
                for row in coverage["members"]), "lost acquisition boundary")
    require(stats["sceneNs"]["p50Operation"] == coverage["members"][-151]["operation"],
            "tie order changed")
    reject(coverage, lambda d: d["summary"]["sceneNs"].update(p50Operation=d["members"][0]["operation"]))
    reject(coverage, lambda d: d["summary"].update(sceneAndWork=295))
    reject(coverage, lambda d: d["members"][0].update(presentation="offscreen"))
    reject(coverage, lambda d: d["header"].update(anchor="output-submission"))
    reject(coverage, lambda d: d["members"][0].update(operation=d["members"][1]["operation"]))
    reject(coverage, lambda d: d["summary"].update(success=True))

    output = read("output", "output-submission", "deadline")
    require(output["header"]["failedAttempts"] == 1 and output["summary"]["pendingAtCutoff"] == 1
            and output["summary"]["missingRequired"] == 0 and output["summary"]["sceneNs"]["count"] == 1
            and output["summary"]["outputNs"]["count"] == 2
            and [r["presentation"] for r in output["members"]] == ["pending", "suboptimal"],
            "late presentation rewrote a member")
    reject(output, lambda d: d["members"][0].update(producerPoint="1"))
    reject(output, lambda d: d["members"][0].update(presentation="presented"))
    reject(output, lambda d: d["members"][1].update(presentation="failed"))
    reject(output, lambda d: d["header"].update(requireSceneTime=True))
    reject(output, lambda d: d["members"][0].update(attempt="cancelled"))
    graph = read("independent", "independent-graph", "complete", True)
    require(graph["summary"]["sceneNs"]["max"] == 10, "incorrect wraparound interval")
    reject(graph, lambda d: d["members"][0]["sceneGraph"].update(targetOccurrence=0))
    reject(graph, lambda d: d["members"][0].update(scene="1"))
    changed = read("changed", "operation", "configuration-changed")
    require(changed["summary"]["excluded"] == 1 and changed["summary"]["members"] == 2
            and changed["members"][1]["attempt"] == "rejected", "lost rejected attempt")
    reject(changed, lambda d: d["members"][0].update(configuration="2"))
    early = read("early", "scene-submission", "deadline")
    late = read("late", "scene-submission", "complete")
    old = sorted(early["members"], key=lambda r: int(r["operation"]))
    rows = sorted(late["members"], key=lambda r: int(r["operation"]))
    a, b, c, cancelled, invalid = rows
    require(int(early["header"]["cutoff"]) < int(late["header"]["cutoff"])
            and [r["operation"] for r in old] == [r["operation"] for r in rows]
            and early["summary"]["pendingAtCutoff"] == 2 and late["summary"]["pendingAtCutoff"] == 0
            and [r["sceneGraph"]["state"] for r in old[:2]] == ["pending-at-cutoff", "available"]
            and [r["work"]["state"] for r in old[:2]] == ["available", "pending-at-cutoff"]
            and all(r["work"]["requested"] == 25 and r["sceneGraph"]["state"] == "available"
                    for r in rows[:2]), "a later delivery rewrote the earlier snapshot")
    require(a["revision"] == b["revision"] == c["revision"]
            and a["verticalFovRadians"] != b["verticalFovRadians"]
            and a["presentation"] == "presented" and b["acquireSkip"] == "not-ready"
            and c["work"]["state"] == "budget-full" and c["presentation"] == "out-of-date"
            and cancelled["outputGraph"]["attempt"] == "rejected"
            and invalid["work"]["state"] == "failed-validation" and invalid["work"]["evidence"]
            and invalid["work"]["invalidWorkItems"] == 1 and late["summary"]["excluded"] == 2,
            "failed or skipped observations became successful")
    reject(late, lambda d: d["members"][-1].update(producerPoint=b["sceneGraph"]["point"]))
    reject(late, lambda d: d["members"][0]["work"].update(state="available"))
    reject(early, lambda d: d["summary"].update(pendingAtCutoff=0))

    stopped = read("stopped", "scene-submission", "stopped")
    reject(stopped, lambda d: d["summary"]["cpuNs"].update(p95Operation="1"))


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as directory:
        subprocess.run([sys.argv[1], directory], check=True)
        check(Path(directory))
