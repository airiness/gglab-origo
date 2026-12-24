"""Exercise controlled Viewer launches, rejection paths and independent cutoff checks."""

import argparse
import copy
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
from unittest.mock import patch
import zipfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from check_replay_run import MISSING, ROOT, compare, invoke, launch, replay, request, require, source

sys.path.insert(0, str(ROOT / "apps/viewer/tests"))
import viewer_receipts

COURTYARD = "viewer-courtyard"
MEASUREMENT = "viewer-measurement"


def reject(action):
    try:
        action()
    except ValueError:
        return
    raise AssertionError("Accepted a broken Viewer receipt")


def progress_checks(out, measurement):
    text = (out / "native.log").read_text(encoding="utf-8", errors="replace")
    plan = json.loads((out / "check.json").read_bytes())["plan"]
    prefix = "ORIGO_VIEWER "
    records = [json.loads(s[len(prefix):]) for s in text.splitlines() if s.startswith(prefix)]
    attempts = [e for e in records if e["event"] == "execution-attempt"]

    def audit():
        report = dict(run=None, submissions=[])
        changed = "\n".join("ORIGO_VIEWER " + json.dumps(e) for e in records)
        events = viewer_receipts.collect(changed, report)
        published = viewer_receipts.progress(events, report, plan)
        if measurement:
            viewer_receipts.measurement(out, events, report, plan, published)
        return report

    def change(item, key, value):
        original = item[key]
        item[key] = value
        reject(audit)
        item[key] = original

    audit()
    a, b = attempts[:2]
    change(b, "step", 1)
    change(b, "sequence", 1)
    change(b["output"], "operation", a["operation"])
    change(b, "run", b["run"] + 1)
    change(b["primary"], "status", "cancelled")
    if measurement:
        change(b, "warmup", False)
        change(attempts[2], "step", 3)
        change(attempts[2]["output"], "submission", 999999)
        change(attempts[2], "color", 999999)
        # A later valid delivery cannot replace an original member.
        lost = attempts[18]
        index = records.index(lost)
        records.pop(index)
        extra = copy.deepcopy(attempts[-1])
        extra.update(step=301, sequence=303)
        records.append(extra)
        reject(audit)
        return

    cancelled = copy.deepcopy(b)
    cancelled.update(operation=90, decision="cancellation-pending", settled=True, sequence=0,
                     scene=0, point=0, revision=0, color=0)
    cancelled["primary"].update(status="not-enqueued", operation=90, graph=91, submission=0, point=0)
    cancelled["output"] = dict(run=0, operation=0, graph=0, submission=0, point=0, status="none")
    records.insert(records.index(b), cancelled)
    require(audit()["progress"]["retries"] == 1, "A settled retry must retain the event")
    change(cancelled, "settled", False)
    change(cancelled, "sequence", 2)
    change(cancelled, "step", 1)
    change(cancelled["primary"], "point", 3)
    change(cancelled, "decision", "terminal")


def failed_write(args, out, viewer):
    # Make the image destination unwritable after the runner has claimed the directory.
    original = subprocess.run

    def conflict(cmd, **kwargs):
        if cmd[0] == viewer:
            (out / "color.ppm").mkdir()
        return original(cmd, **kwargs)

    request_args = argparse.Namespace(recipe=out.parent / "original.json", input=source(COURTYARD),
                                      output=out, environment=None, strict_validation=args.strict_validation)
    with patch.object(subprocess, "run", conflict):
        report = replay.run(request_args, args.bundle)
    require(report["status"] == "failed" and report["stage"] == "host"
            and report["hostExitCode"] != 0 and report["error"] and not report["packages"]
            and len(report["submissions"]) == 4 and len(report["attempts"]) == 2
            and (out / "replay.json").is_file(), report)
    return report["run"]["id"]


def check(args, out):
    with zipfile.ZipFile(args.bundle) as bundle:
        inventory = json.loads(bundle.read("deployment.json"))
    paths = {key: args.bundle.parent / file["path"] for key, file in inventory["files"].items()}
    cases = {c["template"]["case"]: c for c in json.loads(invoke([paths["tool"], "list-cases"]))["cases"]}
    api = args.backend
    adapter = args.adapter
    if not adapter:
        devices = json.loads(invoke([paths["viewer"], "--list-adapters", "--backend", api]))
        eligible = [d for d in devices if not d["rejectionReasons"]]
        if not eligible:
            sys.exit(77)
        adapter = eligible[0]["uuid" if api == "vulkan" else "luid"]
    config = inventory["configuration"]
    original = request(cases, COURTYARD, api, adapter, config)
    diagnostic = dict(original, mode="diagnostic", overrides={"inspection": "detailed"})
    variant = dict(original, mode="variant", overrides={"capacity": 0})
    measurement = request(cases, MEASUREMENT, api, adapter, config)
    scenarios = [("original", original), ("repeat", original), ("diagnostic", diagnostic), ("zero", variant)]
    if inventory["measurement"]:
        scenarios.extend([("measurement", measurement), ("measurement-repeat", measurement)])
    else:
        launch(args.bundle, measurement, out / "measurement-disabled", "requirements")
    runs = set()
    for label, recipe in scenarios:
        dest = out / label
        report = launch(args.bundle, recipe, dest, strict=args.strict_validation)
        run = report["run"]["id"]
        require(run not in runs and report["conditions"] == recipe["conditions"]
                and report["actual"]["configuration"] == config and report["hostExitCode"] == 0, label)
        runs.add(run)
        if args.strict_validation:
            require(report["validation"]["status"] == "passed", label)
        progress = report["progress"]
        require(report["cutoff"] == dict(recipe["cutoff"], sequence=progress["lastSequence"]), label)
        if recipe["case"] == COURTYARD:
            require(len(report["submissions"]) == 4 and progress["publications"] == 2
                    and [a["event"] for a in report["attempts"]] == ["initial", "unchanged"]
                    and len(report["packages"]) == (2 if label == "diagnostic" else 0)
                    and report["image"]["sha256"] == replay.digest(out / "original/color.ppm"), label)
        else:
            require(progress["warmup"] == 2 and progress["members"] == 300
                    and progress["firstSequence"] == "3" and progress["lastSequence"] == "302"
                    and len(report["submissions"]) == 604 and report["packages"][0]["run"] == report["run"]
                    and progress["historyCutoff"] == report["packages"][0]["cutoff"], label)
        if label in ("original", "measurement"):
            progress_checks(dest, label == "measurement")
        if label == "original":
            baseline = {p: replay.digest(p) for p in dest.rglob("*") if p.is_file()}
    def pair(first, second, expected, *options):
        result = compare(paths["tool"], out / first, out / second, out / ("compare-" + second),
                         expected, *options)
        return result["questions"]

    repeat = pair("original", "repeat", 4)
    require(repeat["alignment"]["status"] == repeat["counts"]["status"] == "equivalent"
            and repeat["work"]["status"] == "insufficient", "Statistics mistaken for Detailed")
    zero = pair("original", "zero", 3)
    require(zero["counts"]["status"] == "different" and zero["image"]["status"] == "equivalent",
            "Changed capacity undetected")
    diagnostic = pair("original", "diagnostic", 4)
    lanes = diagnostic["graph"]["events"]["initial/primary"]["lanes"]
    require(lanes["business"]["status"] == "equivalent" and lanes["observation"]["status"] == "different",
            "Observation contaminated business dependencies")
    # A bare package alone has no cross-run event ordinal. Pick the target explicitly.
    old = out / "diagnostic/detailed-1"
    selected = out / "selected"
    invoke([sys.executable, "-B", "-I", "-S", paths["tool"].with_name("capture-compare.pyz"),
            old, out / "original", "--publication", "unchanged", "--output", selected], 4)
    chosen = json.loads((selected / "comparison.json").read_bytes())
    require(chosen["questions"]["counts"]["status"] == "equivalent" and
            chosen["questions"]["work"]["status"] == "insufficient"
            and chosen["right"]["workSelection"]["localEvent"] == "unchanged", "Wrong publication")
    partial = out / "partial"
    shutil.copytree(out / "repeat", partial)
    (partial / "input.json").unlink()
    limited = pair("original", "partial", 4)
    require(limited["alignment"]["status"] == "insufficient" and limited["counts"]["status"] == "equivalent",
            "Lost input did not narrow scope")
    if inventory["measurement"]:
        measured = pair("measurement", "measurement-repeat", 4)
        performance = measured["performance"]
        require(performance["improvement"] is None and performance["status"] == "insufficient"
                and all(item["members"] == 300 for item in performance["coverage"]), "Unpaired performance")

    absent = launch(args.bundle, request(cases, COURTYARD, api, MISSING, config),
                    out / "absent", "host", args.strict_validation)
    require(absent["run"]["id"] not in runs and not absent["submissions"] and not absent["attempts"]
            and "actual" not in absent, absent)
    runs.add(absent["run"]["id"])
    require(failed_write(args, out / "write-failure", paths["viewer"]) not in runs, "Reused Run")
    require(all(replay.digest(p) == value for p, value in baseline.items()), "Earlier run changed")
    print(api, adapter, len(scenarios), "successful launches, rejected crossed receipts and retained failures")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("bundle", type=Path)
    parser.add_argument("--backend", choices=("vulkan", "d3d12"), required=True)
    parser.add_argument("--adapter")
    parser.add_argument("--strict-validation", action="store_true")
    parser.add_argument("--output", type=Path)
    args = parser.parse_args()
    args.bundle = args.bundle.resolve()
    if args.output:
        args.output.mkdir(parents=True)
        check(args, args.output.resolve())
    else:
        with tempfile.TemporaryDirectory() as temp:
            check(args, Path(temp).resolve())
