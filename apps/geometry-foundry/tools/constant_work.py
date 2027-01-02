"""Reconstruct an investigation without a window or GPU. Exit 3 for incomplete coverage."""

import argparse
import hashlib
import json
import math
from pathlib import Path
import struct
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from check_pressure import array, check, early_snapshot, expect, floats, key, uint
from study_reference import dispatches, inputs, original, recipe, trace


def digest(data):
    return hashlib.sha256(data).hexdigest()


def graph(run, receipt):
    return dict(run=str(run), **{k: str(uint(receipt[k], k, 64))
                                for k in ("operation", "point", "graph", "submission")})


def snapshot(reader, root, row, linked, output, work, state, answer, run, pair, early_at):
    n, study = row["sequence"], row["study"]
    at = f"view {n} snapshot"
    path = root / f"view-{n}"
    manifest = reader.load_manifest(path)
    expect(manifest["profile"], "execution-snapshot/2", at+" unsupported snapshot version")
    doc = reader.read_execution(path, manifest)["execution"]
    primary = graph(run, study["primary"])
    pub = dict(scene=str(row["scene"]), sequence=str(n), revision=str(row["revision"]))
    expect(doc["primary"]["id"], primary, at+" primary")
    expect(doc["publication"], pub, at+" publication")
    expect(doc["output"]["id"], graph(run, linked["graph"]), at+" output")
    expect(doc["output"]["producer"], primary, at+" producer")
    expect(doc["color"], str(linked["color"]), at+" color")
    expect(doc["presentation"], ["presented", "suboptimal", "out-of-date"][output["present"]],
           at+" present")
    scene = doc["scene"]
    expect(scene["uploadBytes"], str(row["upload"]), at+" bytes")
    expect(scene["uploadCounts"], list(map(str, row["tables"])), at+" tables")
    proof = study["binding"]
    binding = dict(instance=key(*proof["instance"]), geometry=key(*proof["geometry"]),
                   section=proof["section"], defaultMaterial=key(*proof["default"]),
                   effectiveMaterial=key(*proof["material"]),
                   overrideMaterial=key(*proof["override"]) if proof["override"] else None)
    section = scene["section"]
    expect(section, dict(binding=binding, mapSlot=proof["map"], rasterEnabled=True,
           objectToWorld=proof["matrix"], firstTriangle=proof["range"][0],
           triangleCount=proof["range"][1], indices=proof["indices"], position=proof["vertex"],
           linearRgba=proof["color"], upload=section["upload"]), at+" inputs")
    uploads = [i for i, edit in enumerate(row["edits"])
               if edit[:2] == ["create", study["object"]]]
    expect(section["upload"] is not None, bool(uploads), at+" map update")
    if uploads:
        revision = row["revision"]-len(row["edits"])+uploads[0]+1
        expect(section["upload"], dict(material=binding["effectiveMaterial"], slot=proof["map"],
               revision=str(revision), sizeBytes="32"), at+" upload")
    stats = answer.get("statistics")
    counts = dict(requested=stats["requested"], effective=stats["effective"],
                  primary=primary, publication=pub) if stats else None
    items = answer.get("original")
    expect(doc["work"], dict(state=state, first=0, limit=len(items or []), counts=counts,
           payload="available" if items else "absent", items=items), at+" Work")
    expect(scene["results"]["counts"], [stats["tested"], stats["passed"], stats["requested"], 0]
           if stats else None, at+" counts")
    i = answer.get("selected")
    selected = None
    if i is not None:
        c = work["result"]["checks"][i]
        selected = dict(listIndex=i, instance=key(*c["instance"]), geometry=key(*c["geometry"]),
                        section=c["section"], mapSlot=c["map"], material=key(*c["material"]),
                        firstTriangle=c["range"][0], triangleCount=c["range"][1],
                        indices=c["indices"], localPosition=c["local"], worldPosition=c["world"])
    expect(scene["results"]["check"], selected, at+" selected consumption")
    if n == pair:
        early = root / "early"
        pending = reader.read_execution(early, reader.load_manifest(early))["execution"]
        early_snapshot(pending, doc)
        expect(pending["cutoff"], str(early_at), at+" early cutoff")
    answer.update(cutoff=doc["cutoff"], manifestSha256=digest((path/"manifest.json").read_bytes()))
    return doc["cutoff"]


def stream(records, total, pair):
    views, work, links, outputs, polls, reclaim, bookmarks = {}, {}, {}, {}, [], {}, []
    # The evidence index advances on Add, Bind, Present and each delivery.
    # A Poll without a delivery and a rejected readback add no Work position.
    seq = delivered = expected = position = 0
    early = None
    for entry in records:
        check(not bookmarks or "firstView" in entry, "event after sealing")
        kinds = ("poll", "sequence", "linked", "output", "work", "reclaimed", "bookmark", "firstView")
        check(isinstance(entry, dict) and sum(name in entry for name in kinds) == 1,
              "expected one journal event tag")
        if any(name in entry for name in ("sequence", "linked", "output", "work")):
            position += 1
        if "poll" in entry:
            check(seq == len(outputs) and seq != pair and delivered == expected, "Poll cadence")
            expect(entry["poll"], seq, "Poll origin")
            expected += uint(entry["deliveries"], "deliveries")
            polls.append(seq)
        elif "sequence" in entry:
            check(seq == len(outputs) and delivered == expected, "missing output or delivery")
            seq += 1
            expect(entry["sequence"], seq, "publication sequence")
            views[seq] = entry
            if seq == pair:
                early = position
        elif "linked" in entry:
            check(seq not in links and seq not in outputs, "duplicate or late output")
            expect(entry["linked"], seq, "link")
            links[seq] = entry
        elif "output" in entry:
            check(seq not in outputs, "duplicate output")
            expect(entry["output"], seq, "output")
            outputs[seq] = entry
        elif "work" in entry:
            n = uint(entry["work"], "Work")
            expect(entry["after"], seq, "delivery position")
            check(delivered < expected and n not in work and 1 <= n <= seq and
                  polls[-1] == seq and (not work or n > max(work)), "duplicate or wrong delivery")
            delivered += 1
            work[n] = entry
        elif "reclaimed" in entry:
            expect(entry["after"], seq, "reclamation")
            check(seq and polls and polls[-1] == seq and uint(entry["reclaimed"], "reclaimed"),
                  "reclamation order")
            reclaim[seq] = reclaim.get(seq, 0) + entry["reclaimed"]
        elif "bookmark" in entry or "firstView" in entry:
            check(seq == len(outputs) == total and polls[-1] == total and delivered == expected,
                  "premature seal")
            field = "firstView" if bookmarks else "bookmark"
            expect(list(entry), [field], "sealed reference")
            expect(entry[field]["cutoff"], str(position), "seal cutoff")
            bookmarks.append(entry[field])
        else:
            raise ValueError("Unknown journal record")
    check(delivered == expected and seq == total == len(outputs) and
          set(polls) == set(range(total+1)) - {pair}, "incomplete plan")
    return views, work, links, outputs, reclaim, bookmarks, early, position


def verify(root):
    source = (root/"recording.txt").read_text(encoding="utf-8")
    steps = (root/"ticks.txt").read_text(encoding="utf-8")
    raw = (root/"recording.txt.views").read_bytes()
    meta, *records, close = map(json.loads, (root/"journal.jsonl").read_bytes().splitlines())
    plan = meta["study"]
    expect(plan, json.loads(raw), "schedule")
    expect(meta["scheduleSha256"], digest(raw), "schedule digest")
    run = uint(meta["run"], "Run", 64)
    rain, observe, capture = plan["rain"], plan["observe"], plan["capture"]
    late = plan["collectAfterRemoval"]
    pair = 2 if late else 1
    check(run and all(type(k) is bool for k in (rain, observe, capture, late, plan["allowGap"]))
          and (observe or not capture), "invalid schedule flags")
    capacity, budget = uint(plan["capacity"], "capacity"), uint(plan["bytes"], "budget")
    _, ticks, slots = recipe(rain)
    total, maps = len(ticks), 6*slots
    check(capacity in (6, 12) and budget in ((9120,) if rain else (1824, 3168)), "C or budget")
    legacy = plan["schema"] == "foundry.constant-work/1"
    schema = "foundry.constant-work/1" if legacy else "foundry.constant-work/2"
    expect(plan, dict(schema=schema, ticks=ticks, rain=rain, maps=maps,
           capacity=capacity, bytes=budget, allowGap=plan["allowGap"], collectAfterRemoval=late, observe=observe,
           capture=capture, section=4, recording=source), "recipe version or plan")
    expect([meta["planned"], meta["capacity"], meta["observe"], meta["mode"]],
           [total, slots, observe, "scheduled"], "header")
    expect([close["closed"], close["status"], close["sequence"], close["tick"]],
           [True, "complete", total, ticks[-1]], "unsettled plan")
    objects, deaths = trace(source, steps, rain)
    (views, delivered, links, outputs, collections, bookmarks,
     early_at, sealed_at) = stream(records, total, pair)
    reclaimed, retired = [], 0
    expect(sorted(links), list(views) if observe else [], "output coverage")
    size = 48+16*maps+112*capacity if observe else 0
    check(plan["allowGap"] or size*2 <= budget, "inadmissible pair")
    checked, active, generations, runs = [], {}, [0]*slots, {}
    origin = next(r for r in views[2]["study"]["objects"] if r["id"] == 2)["instance"]
    followed = uint(origin[0], "B slot")
    history = []
    graphs, submissions, operations = set(), set(), set()
    point, cutoff = 0, None
    revision = 4  # Two materials and two immutable mesh registrations.
    scene = uint(views[1]["scene"], "scene", 64)
    for n, v in views.items():
        at = f"view {n}"
        row, output, link = v["study"], outputs[n], links.get(n)
        expect([v["scene"], v["tick"]], [scene, ticks[n-1]], at+" target")
        slot_map = inputs(v, objects, deaths, generations, active, n, observe,
                          None if legacy else followed, runs)
        owner = slot_map.get(followed)
        history.append(dict(scene=str(scene), sequence=n, tick=v["tick"], slot=followed,
                            object=owner["id"] if owner else None,
                            generation=owner["instance"][1] if owner else None))
        revision += len(v["edits"])
        expect(v["revision"], revision, at+" revision")
        expect(v["counts"]["failed"], 0, at+" edits")
        expect(v["counts"]["enabled"], len(slot_map), at+" enabled")
        released = 6 * sum(edit[0] == "remove" for edit in v["edits"])
        expect(v["counts"]["retired"], released, at+" retired mappings")
        # A retiring submission can reclaim immediately. Poll only accounts
        # for the outstanding balance and must settle it before reuse.
        retired += released
        collected = uint(v["counts"]["reclaimed"], at+" inline reclamation") + collections.get(n, 0)
        check(collected <= retired, at+" excess reclamation")
        retired -= collected
        if collected:
            reclaimed.append(n)
        check(n == pair or retired == 0, at+" missing reclamation")
        check(scene and point < uint(v["point"], at, 64) < uint(output["point"], at, 64)
              and uint(output["ui"], "UI draws") > 0 and uint(output["present"], "present") < 3,
              at+" direct output")
        point = output["point"]
        expect(output["producer"], v["point"], at+" producer")
        prior = size if n == pair + 1 else 0
        busy = prior+size > budget
        expect([row["required"], row["outstanding"], v["workStatus"]],
               [size, prior, 0 if not observe else 2 if busy else 1], at+" admission")
        state = "budget-full" if busy else "available" if observe else "not-selected"
        answer = dict(sequence=n, tick=v["tick"], scene=str(scene), revision=str(v["revision"]),
                      point=str(v["point"]), live=v["live"], state=state, focus=row["object"],
                      instance=next(r["instance"] for r in slot_map.values() if r["id"] == row["object"]),
                      copied=0 if busy else size, upload=v["upload"])
        work = delivered.get(n)
        if observe:
            primary, secondary = row["primary"], link["graph"]
            expect([primary["point"], link["producer"], secondary["point"], secondary["operation"]],
                   [v["point"], v["point"], point, primary["operation"]], at+" output link")
            check(primary["operation"] not in operations, at+" reused operation")
            operations.add(primary["operation"])
            for receipt in (primary, secondary):
                check(all(uint(receipt[k], at, 64) for k in ("operation", "graph", "submission"))
                      and receipt["graph"] not in graphs and receipt["submission"] not in submissions,
                      at+" reused graph or submission")
                graphs.add(receipt["graph"])
                submissions.add(receipt["submission"])
            answer.update(primary=graph(run, primary), output=graph(run, secondary))
            if capture:
                dispatches(v, maps, capacity, busy)
        if state == "available":
            check(work is not None, at+" missing Detailed delivery")
            expect(work["after"], n+1 if n == pair else n, at+" late origin")
            r = work["result"]
            expect([r["run"], r["publication"], r["mapCapacity"], r["capacity"], r["culling"],
                    r["detailed"]], [run, [scene, n, v["revision"], v["point"]], maps, capacity,
                                      True, True], at+" Work identity")
            width, height = v["extent"]
            view = [width/height, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1]
            check(math.dist(floats(r["view"]), view) < 1e-5, at+" view")
            answer.update(original(r, slot_map, maps, capacity, n, row["object"]))
            expect(work["selected"], answer["selected"], at+" selected position")
            answer["after"] = work["after"]
        else:
            check(work is None, at+" backfill")
        if capture:
            import verify_package as reader
            current = snapshot(reader, root, v, link, output, work, state, answer, run, pair, early_at)
            expect(current, str(sealed_at), at+" final cutoff")
            if cutoff is not None:
                expect(current, cutoff, at+" mixed cutoffs")
            cutoff = current
        checked.append(answer)
    complete = capture and all(row["state"] == "available" for row in checked)
    authorized = []
    if capture:
        authorized.append(("bookmark.json", 2, "1"))
        if not legacy and complete and not rain:
            authorized.append(("first.json", 1, "2"))
    expected = []
    for file, sequence, revision_id in authorized:
        frozen = reader.selected_snapshot(root/f"view-{sequence}", reader.read_selection(root/file))
        expect(frozen.selection["revision"], revision_id, file+" revision")
        expect(frozen.selection["focus"], "primary", file+" focus")
        expected.append(dict(selection=frozen.selection, cutoff=cutoff,
                             manifestSha256=frozen.source["manifestSha256"]))
    expect(bookmarks, expected, "sealed references")
    expect({k for k in ("bookmark.json", "first.json") if (root/k).exists()},
           {k for k, _, _ in authorized}, "selection files")
    check(3 in reclaimed and views[3]["counts"]["retired"] > 0, "missing retirement or collection")
    expect(history[1]["object"], 2, "crossing owner")
    expect(history[2]["object"], None, "B removal")
    successor = next((r for r in history[3:] if r["object"] is not None), None)
    if successor or not rain:
        check(successor and successor["object"] != 2 and
              successor["generation"] == origin[1]+1, "B slot successor")
    return dict(run=str(run), coverage="complete" if complete else "incomplete", plan=plan,
                slotHistory=history, successor=successor, earlyCutoff=str(early_at) if capture else None,
                cutoff=cutoff, deaths=deaths, reclaimed=reclaimed, views=checked,
                pixels="unknown: no image", performance="unqualified: no matched timing cohort")


def compare(left, right):
    check(left["run"] != right["run"], "comparison requires a new Run")
    a, b = left["plan"], right["plan"]
    for name in ("recording", "ticks", "maps", "rain"):
        expect(a[name], b[name], "different workload "+name)
    first = coverage = delivery = None
    for x, y in zip(left["views"], right["views"]):
        for field in ("live", "focus", "instance"):
            expect(x[field], y[field], "different workload "+field)
        if x["state"] != y["state"] and coverage is None:
            coverage = [x, y]
        if (delivery is None and "after" in x and "after" in y and x["after"] != y["after"]):
            delivery = [x, y]
        if first is None and x.get("statistics") != y.get("statistics"):
            first = [x, y]
    equal = (not coverage and left["coverage"] == right["coverage"] == "complete")
    return dict(firstDifference=first, firstCoverageGap=coverage, firstDeliveryDifference=delivery,
                notCompared=["wall-clock timing", "pixels", "reservation offsets outside prefix"],
                sameCoverage=equal,
                eligibleForTiming=False, cause="Capacity changes logical copies and clearing. "
                "No matched timed cohort." if equal else "Unequal or missing observation coverage.")


def first_reports(roots, runs, comparison):
    """Verify both separately returned findings against the earliest count difference."""
    import verify_package as reader

    check(comparison["sameCoverage"] and comparison["firstDifference"] and
          {r["plan"]["capacity"] for r in runs} == {6, 12}, "need complete C6 and C12 evidence")
    result = []
    for root, run, side in zip(roots, runs, comparison["firstDifference"]):
        check(not run["plan"]["rain"] and side["sequence"] == 1 and
              side["state"] == "available", "missing first execution")
        selection = root/"first.json"
        folder = root/"reports"/("origo-report-"+run["run"]+"-2")
        opened = reader.investigation(argparse.Namespace(open_report=True, directory=folder,
                                                        selection=selection))
        report = opened["investigation"]
        expect(report["source"]["cutoff"], side["cutoff"], "report cutoff")
        expect(report["source"]["manifestSha256"], side["manifestSha256"], "report manifest")
        expect(report["selection"]["primary"], side["primary"], "report primary")
        expect(report["selection"]["output"], side["output"], "report output")
        result.append(report)
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--first-reports", action="store_true",
                        help="Require a validated T1 investigation report from each Run")
    parser.add_argument("directories", type=Path, nargs="+")
    parser.add_argument("--reader", type=Path, help="Trusted capture-mcp.pyz or tools/capture directory")
    args = parser.parse_args()
    if args.reader:
        sys.path.insert(0, str(args.reader.resolve(strict=True)))
    if len(args.directories) not in (1, 2):
        parser.error("Supply one investigation or a pair")
    if args.first_reports and len(args.directories) != 2:
        parser.error("Supply both report owners")
    try:
        runs = [verify(path) for path in args.directories]
        report = dict(runs=runs)
        if len(runs) == 2:
            report["comparison"] = compare(*runs)
            if args.first_reports:
                report["firstReports"] = first_reports(args.directories, runs, report["comparison"])
        print(json.dumps(report, allow_nan=False))
        return 0 if all(r["coverage"] == "complete" for r in runs) else 3
    except (OSError, ValueError, LookupError, TypeError, StopIteration, ImportError, struct.error,
            ArithmeticError, AttributeError, RecursionError) as exc:
        print(f"Invalid investigation: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
