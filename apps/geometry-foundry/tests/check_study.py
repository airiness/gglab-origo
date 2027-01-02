"""Corrupt copies of an actual C=12 investigation, then reopen the unchanged original."""

import argparse
import hashlib
import json
from pathlib import Path
import shutil
import sys
from tempfile import TemporaryDirectory

sys.path.insert(0, str(Path(__file__).resolve().parents[1]/"tools"))
from constant_work import compare, first_reports, verify


def check_damage(root, out):
    baseline = verify(root)
    if baseline["plan"]["capacity"] != 12 or baseline["coverage"] != "complete":
        raise ValueError("Use a complete two-cube C=12 Run")
    if baseline["pixels"] != "unknown: no image" or not baseline["performance"].startswith("unqualified"):
        raise AssertionError("Unsupported pixel or timing claim")

    def write(path, value):
        path.write_text(json.dumps(value), encoding="utf-8")

    def exercise(case):
        with TemporaryDirectory(dir=out) as tmp:
            copy = Path(tmp)/"copy"
            shutil.copytree(root, copy)
            path = copy/"journal.jsonl"
            records = list(map(json.loads, path.read_bytes().splitlines()))
            scene = next(r for r in records if r.get("sequence") == 1)
            delivery = next(r for r in records if r.get("work") == 1)
            result = delivery["result"]
            slot = delivery["selected"]
            if case == "missing death":
                ticks = copy/"ticks.txt"
                ticks.write_text("\n".join(s for s in ticks.read_text().splitlines()
                                           if " death " not in s), encoding="utf-8")
            elif case == "old slot relabeled":
                scene["study"]["objects"][1]["instance"][1] += 1
            elif case == "wrong publication":
                result["publication"][1] += 1
            elif case == "wrong output":
                next(r for r in records if r.get("linked") == 1)["graph"]["submission"] += 1
            elif case == "wrong section":
                delivery["selected"] = slot-1
            elif case == "joined fragments":
                for name in ("list", "checks"):
                    data = result[name]
                    data[4], data[6] = data[6], data[4]
            elif case == "material":
                result["checks"][slot]["material"] = [0, 1]
            elif case == "consumer":
                result["checks"][slot]["world"][0] = 0
            elif case == "fixed omission":
                result["fixed"][10] = [0]*4
            elif case == "camera":
                result["clip"][0] = 0
            elif case == "poll between":
                second = next(i for i, r in enumerate(records) if r.get("sequence") == 2)
                records.insert(second, dict(poll=1, deliveries=0, closing=False))
            elif case == "duplicate reclamation":
                collected = next(i for i, r in enumerate(records) if r.get("poll") == 3)
                records.insert(collected+1, dict(after=3, reclaimed=6))
            elif case == "wrong retirement count":
                removal = next(r for r in records if r.get("sequence") == 3)
                removal["counts"]["retired"] -= 1
            elif case == "missing observation":
                records.remove(delivery)
            elif case == "late result backfilled":
                for name in ("execution.json", "manifest.json"):
                    shutil.copyfile(copy/"view-1"/name, copy/"early"/name)
            elif case == "missing bookmark":
                (copy/"bookmark.json").unlink()
            elif case == "unsupported version":
                file = copy/"view-2"/"manifest.json"
                write(file, dict(json.loads(file.read_bytes()), profile="execution-snapshot/999"))
            elif case == "wrong grant":
                file = copy/"bookmark.json"
                doc = json.loads(file.read_bytes())
                doc["primary"]["run"] = "0"
                write(file, doc)
            elif case == "duplicate consumption":
                result["checks"][slot] = result["checks"][slot-1]
            else:
                raise AssertionError(case)
            path.write_text("\n".join(map(json.dumps, records)), encoding="utf-8")
            try:
                verify(copy)
            except (OSError, ValueError, LookupError, StopIteration) as error:
                if case == "unsupported version" and "unsupported snapshot version" not in str(error):
                    raise AssertionError("Unexpected version failure") from error
                print(case, "rejected", type(error).__name__, str(error).replace(str(copy), "<copy>")[:150])
            else:
                raise AssertionError(case)
            if verify(root) != baseline:
                raise AssertionError("Original changed")

    for case in ("missing death", "old slot relabeled", "wrong publication", "wrong output",
                 "wrong section", "joined fragments", "material", "consumer", "fixed omission",
                 "camera", "poll between", "duplicate reclamation", "wrong retirement count",
                 "missing observation", "late result backfilled",
                 "missing bookmark", "unsupported version", "wrong grant", "duplicate consumption"):
        exercise(case)
    print("Original restored after every negative control")


def check_history(root, out):
    """Check complete, delayed, budget-limited and two-wave recordings from one sweep."""
    import verify_package as reader

    runs = {key: verify(root/key/"record") for key in ("pair", "late", "gap", "rain")}
    for name, early, sealed in (("pair", "1", "16"), ("late", "5", "16"),
                                ("gap", "1", "15"), ("rain", "1", "28")):
        assert (runs[name]["earlyCutoff"], runs[name]["cutoff"]) == (early, sealed)
    delta = compare(runs["pair"], runs["late"])
    assert delta["firstDifference"] is None and delta["firstCoverageGap"] is None
    assert [v["after"] for v in delta["firstDeliveryDifference"]] == [2, 1]
    assert not delta["eligibleForTiming"]
    history = runs["rain"]["slotHistory"]
    assert [v["tick"] for v in history] == [1, 25, 35, 36, 60, 70, 71]
    assert history[1]["object"] == 2 and history[2]["object"] is None
    successor = runs["rain"]["successor"]
    if successor:
        assert successor["slot"] == history[1]["slot"]
        assert successor["generation"] == history[1]["generation"] + 1

    def change_cutoff(folder, value):
        path = folder/"execution.json"
        manifest = folder/"manifest.json"
        meta = json.loads(manifest.read_bytes())
        doc = json.loads(path.read_bytes())
        doc["cutoff"] = meta["cutoff"] = value
        payload = json.dumps(doc).encode()
        meta["artifacts"][0].update(bytes=str(len(payload)), sha256=hashlib.sha256(payload).hexdigest())
        path.write_bytes(payload)
        manifest.write_bytes(json.dumps(meta).encode())
        # The single package is internally consistent. Only the event history can reject it.
        reader.read_execution(folder, reader.load_manifest(folder))

    def damage(name, case, expected):
        with TemporaryDirectory(dir=out) as tmp:
            folder = Path(tmp)/"trial"
            shutil.copytree(root/name/"record", folder)
            log = folder/"journal.jsonl"
            rows = list(map(json.loads, log.read_bytes().splitlines()))
            if case in ("advance", "delay"):
                change_cutoff(folder/"early", "1" if case == "advance" else "6")
            elif case == "early seal":
                marker = next(i for i, r in enumerate(rows) if "bookmark" in r)
                rows.insert(marker-1, rows.pop(marker))
            elif case == "wrong seal":
                for directory in folder.glob("view-*"):
                    change_cutoff(directory, "14")
                for row in rows:
                    if "bookmark" in row:
                        row["bookmark"]["cutoff"] = "14"
                        row["bookmark"]["manifestSha256"] = hashlib.sha256(
                            (folder/"view-2/manifest.json").read_bytes()).hexdigest()
            else:
                successor = runs[name]["successor"]
                if not successor:
                    raise ValueError("The sweep needs a successor for the negative controls")
                record = next(r["study"] for r in rows
                              if r.get("sequence") == successor["sequence"])
                if case == "wrong slot":
                    record["slotOwner"]["instance"][0] += 1
                elif case == "wrong generation":
                    record["slotOwner"]["instance"][1] -= 1
                elif case == "wrong owner":
                    record["slotOwner"]["object"] = 1
                else:
                    raise AssertionError(case)
            log.write_text("\n".join(map(json.dumps, rows)), encoding="utf8")
            try:
                verify(folder)
            except ValueError as error:
                if expected not in str(error):
                    raise
                print(name, case, "rejected", error)
            else:
                raise AssertionError(case)
        assert runs[name] == verify(root/name/"record")

    for case in ("advance", "delay"):
        damage("late", case, "early cutoff")
    damage("pair", "early seal", "premature seal")
    damage("gap", "wrong seal", "seal cutoff")
    for case in ("wrong slot", "wrong generation", "wrong owner"):
        damage("rain", case, "slot owner")
    print("Restored slot history and event cutoffs", successor)


def check_reports(roots, out):
    runs = [verify(r) for r in roots]
    comparison = compare(*runs)
    expected = first_reports(roots, runs, comparison)
    for i in range(2):
        for field in ("cutoff", "run", "observation"):
            with TemporaryDirectory(dir=out) as tmp:
                trial = list(roots)
                trial[i] = Path(tmp)/"side"
                shutil.copytree(roots[i], trial[i])
                folder = trial[i]/"reports"/("origo-report-"+runs[i]["run"]+"-2")
                if field == "observation":
                    (folder/"evidence"/"execution.json").unlink()
                else:
                    path = folder/"report.json"
                    doc = json.loads(path.read_bytes())
                    if field == "cutoff":
                        doc["source"]["cutoff"] = "1"
                    else:
                        doc["selection"]["primary"]["run"] = runs[1-i]["run"]
                    path.write_text(json.dumps(doc), encoding="utf8")
                try:
                    first_reports(trial, runs, comparison)
                except (OSError, ValueError) as error:
                    print("report", i, field, "rejected", type(error).__name__)
                else:
                    raise AssertionError((i, field))
            assert first_reports(roots, runs, comparison) == expected


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path)
    parser.add_argument("reader", type=Path, help="Trusted capture-mcp.pyz")
    parser.add_argument("--temporary", type=Path)
    parser.add_argument("--sweep", type=Path, help="Parent of pair, late, gap and rain recordings")
    parser.add_argument("--reports", nargs=2, type=Path, help="Two independently reported Run roots")
    args = parser.parse_args()
    sys.path.insert(0, str(args.reader.resolve(strict=True)))
    check_damage(args.directory, args.temporary)
    if args.sweep:
        check_history(args.sweep, args.temporary)
    if args.reports:
        check_reports(args.reports, args.temporary)
