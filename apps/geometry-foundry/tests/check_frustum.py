"""Exercise the window reader on a recorded sweep and explicitly synthetic mutations."""

import argparse
from copy import deepcopy
import hashlib
import json
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from check_storm import compare, read, rejected, require, rows, variant
import frustum_reference as reference
from frustum_window import summary


def sweep(run):
    views = run["views"]
    pairs = []
    for a, b in zip(views, views[1:]):
        p, q = (v["report"]["plan"] for v in (a, b))
        if not p["cull"] and q == dict(p, cull=True):
            require(a["frustum"]["bindings"] == b["frustum"]["bindings"]
                    and a["revision"] == b["revision"] and not b["edits"]
                    and a["draws"] == b["draws"] and not b["upload"], "culling changed scene")
            require(run["work"][a["sequence"]]["clip"] == run["work"][b["sequence"]]["clip"],
                    "culling changed projection")
            pairs.append(b)
    require(all(v["report"]["plan"]["mode"] == 2 for v in pairs), "need Detailed pairs")
    crossing = {(face, x) for face in range(5) for x in (3, 4.5, 5.5, 6, 6.00001, 6.5)}
    forms = set(range(9))
    far = {(eye, *condition) for eye in range(4) for condition in
           [(gap, 100, 100, 90, 100) for gap in (-10000, 0, 10, 10000, 500000)] +
           [(10000, 150, 100, 90, 100), (10000, 100, 50, 90, 100),
            (10000, 100, 100, 60, 100), (10000, 100, 100, 90, 25)]}
    cut = {0, 6, 14}
    for view in pairs:
        report = view["report"]
        p = report["plan"]
        if p["recipe"] != 3:
            require(p["capacity"] == 14, "unintended truncation")
        if p["recipe"] == 0:
            crossing.discard((p["plane"], p["position"]))
            require(report["ideal"][0]["maxima"][p["plane"]] == 6-p["position"], "ideal margin")
        elif p["recipe"] == 1:
            forms.discard(p["shape"])
            if p["shape"] == 0:
                require(not report["encoded"][0]["anyCorner"] and report["effective"] == 6,
                        "board without inside corner")
        elif p["recipe"] == 2:
            far.discard(tuple(p[k] for k in ("origin", "microns", "aspect", "scale", "degrees", "near")))
        else:
            cut.discard(p["capacity"])
    require(not (crossing or forms or far or cut), "incomplete scan")
    require({v["report"]["plan"]["mode"] for v in views} == {0, 1, 2}, "missing Work modes")
    print("Paired views", len(pairs), summary(run))


def controls(source, out):
    original = rows(source)
    publications = {v["sequence"]: v for v in original if "frustum" in v and "sequence" in v}
    def find(recipe, **parameters):
        return next(n for n, row in publications.items() if
                    dict(recipe=recipe, cull=True, **parameters).items() <= row["frustum"]["plan"].items())

    def change(label, n, apply):
        data = deepcopy(original)
        view = next(v for v in data if v.get("sequence") == n)
        result = next(v["result"] for v in data if v.get("work") == n)
        apply(view, result)
        variant(source, out / label, data)
        return out / label

    def missing(_, result):
        result["fixed"][:6] = [[0]*4]*6

    for name, n in (("center-only", find(0, plane=1, position=5.5)),
                    ("corner-only", find(1, shape=0)), ("finite-far", find(1, shape=4)),
                    ("boundary-sign", find(0, plane=1, position=6))):
        rejected(change(name, n, missing), "fixed slot 0 expected retain")
    n = find(0, plane=1, position=6.5)
    def retained(_, result):
        result["fixed"][:6] = [[0, j, 1, 1] for j in range(6)]
    rejected(change("outside", n, retained), "expected reject planes ['right']")
    n = find(0, plane=1, position=3)

    def compact_fallback(_, result):
        result["statistics"]["numericFallbacks"] = 1

    def missing_fixed(view, result):
        compact_fallback(view, result)
        missing(view, result)

    # Keep all six compact items and consumer results intact in both copies.
    accepted = change("append-fallback", n, compact_fallback)
    read(accepted)
    rejected(change("fallback-fixed", n, missing_fixed), "fixed slot 0 expected retain")
    read(accepted)
    for label, key, value in (("projection", "clip", 0), ("lens", "lens", 0)):
        rejected(change(label, n, lambda _, r: r[key].__setitem__(0, value)),
                 "worldToClip" if key == "clip" else "executed lens")
    rejected(change("proof", n, lambda v, _: v["frustum"].pop("proof")), "proof")
    rejected(change("bounds", n, lambda v, _: v["frustum"]["bindings"][0].pop("box")), "box")
    rejected(change("missing-clip", n, lambda _, r: r.pop("clip")), "clip")
    rejected(change("position", n, lambda _, r: r["checks"][0]["world"].__setitem__(0, 0)),
             "checks[0] world")
    rejected(change("producer", n, lambda _, r: r["publication"].__setitem__(1, 0)), "producer")
    # The fully observed A cards below are synthetic controls, not evidence
    # of who reserved capacity in the original run.
    n = find(3, capacity=6)
    full = find(3, capacity=14)
    template = next(r["result"] for r in original if r.get("work") == full)
    cards = sorted([(c["section"], item, c) for item, c in zip(template["list"], template["checks"])
                    if item == [0, c["section"], 1, 1]])
    require(len(cards) == 6, "missing complete A")
    def counters(passed, requested):
        def apply(_, r):
            r["list"] = [card[1] for card in cards]
            r["checks"] = [card[2] for card in cards]
            r["statistics"].update(passed=passed, requested=requested, dropped=requested-6,
                                   overflow=int(requested > 6))
        return apply
    for passed, requested in ((1, 6), (2, 8), (2, 12), (3, 14)):
        read(change(f"possible-{passed}-{requested}", n, counters(passed, requested)))
        print("Compatible", passed, requested)
    # Switch off both optional fixed blocks without changing the compact result.
    def independent(_, result):
        result["fixed"][6:] = [[0]*4]*8
        counters(3, 14)(_, result)
    read(change("independent-fixed", n, independent))
    print("Independent fixed and compact decisions accepted")
    bad = change("impossible", n, counters(2, 10))
    reason = "incompatible passed/requested (2, 10)"
    rejected(bad, reason)
    original_check = reference.compatible
    try:
        reference.compatible = lambda *args, **kwargs: 1
        read(bad)
        print("Without joint check, the impossible pair escapes")
    finally:
        reference.compatible = original_check
    rejected(bad, reason)
    read(source)
    print("Original restored")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for arg in ("source", "repeat", "disabled", "controls"):
        parser.add_argument(arg, type=Path)
    args = parser.parse_args()
    live = read(args.source)
    sweep(live)
    print(compare(live, read(args.repeat)))
    # Change a valid, view-independent field on an unobserved publication.
    # Both histories remain internally consistent and must differ at the input layer.
    rows_copy = rows(args.repeat)
    changed = next(v for v in rows_copy if v.get("workStatus") == 0)
    n = changed["sequence"]
    new_plan = changed["frustum"]["plan"]
    new_plan["capacity"] = (new_plan["capacity"]+1) % 15
    schedule = json.loads((args.repeat / "recording.txt.views").read_bytes())
    schedule["frustum"]["frames"][n-1] = new_plan
    raw = json.dumps(schedule).encode()
    rows_copy[0]["scheduleSha256"] = hashlib.sha256(raw).hexdigest()
    other = args.controls / "variant"
    variant(args.repeat, other, rows_copy)
    (other / "recording.txt.views").write_bytes(raw)
    changed_run = read(other)
    try:
        compare(live, changed_run)
    except ValueError as error:
        require(f"sequence {n} " in str(error) and "plan.capacity" in str(error), "wrong first difference")
        print("First difference", error)
    else:
        raise ValueError("Changed capacity compared equal")
    for label, field, value in (("tick", "ticks", True), ("size", "extents", [1024.0, 640])):
        forged = json.loads((args.repeat / "recording.txt.views").read_bytes())
        forged[field][0] = value
        raw = json.dumps(forged).encode()
        damaged = rows(args.repeat)
        damaged[0]["scheduleSha256"] = hashlib.sha256(raw).hexdigest()
        target = args.controls / label
        variant(args.repeat, target, damaged)
        (target / "recording.txt.views").write_bytes(raw)
        rejected(target, "schedule "+field)
    print("Restored", compare(live, read(args.repeat)))
    plain = read(args.disabled)
    require(not plain["observe"] and not plain["work"], "unexpected observation")
    print(compare(live, plain, allow_disabled=True))
    controls(args.source, args.controls)
