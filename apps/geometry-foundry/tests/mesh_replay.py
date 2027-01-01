"""Prepare and verify a fixed offscreen Mesh replay. Never launch the host or infer GPU arguments."""

import argparse
import hashlib
import json
from pathlib import Path
import struct
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from draw_reference import SCENES, Workload, recording
from visibility_cases import ALL, MAPS, scene_views
from visibility_reference import compare_pixels, expected_hits, stable_mask
from check_pressure import (check, direct, early_snapshot, expect, frozen, read, schedule, snapshot,
                            version)


# name, frozen scene, observation, experimental capacity. No-candidate and
# all-culled views deliberately use different recordings with the same clear color.
RUNS = [
    ("direct", "both", "capture", MAPS),
    ("plain", "both", "plain", None),
    ("full", "both", "capture", None),
    ("statistics", "both", "statistics", MAPS),
    ("culled", "empty", "capture", None),
    ("vacant", None, "capture", None),
    ("zero", "both", "capture", 0),
    ("cut", "both", "capture", 8),
    ("right-full", "right", "plain", None),
    ("right-plain-cut", "right", "plain", 2),
    ("right-restore", "right", "plain", None),
    ("right-six", "right", "capture", 6),
    ("right-cut", "right", "capture", 2),
    ("restore", "both", "capture", None),
]


def recipe(scene):
    if scene is None:
        return (Path(__file__).resolve().parents[1] / "recipes/empty.txt").read_bytes()
    return recording(scene)


def plans():
    rows = []
    for name, scene, mode, capacity in RUNS:
        source = (scene or "vacant") + ".txt"
        options = [mode] if name == "direct" else [mode, "--mesh"]
        if capacity is not None:
            options.append(str(capacity))
        rows.append(dict(name=name, plan="outside" if scene else "empty", recipe=source,
                         options=options))
    return rows


def prepare(root):
    root.mkdir(parents=True)
    rows = plans()
    for entry, (_, scene, _, _) in zip(rows, RUNS):
        (root / entry["recipe"]).write_bytes(recipe(scene))
    (root / "runs.json").write_text(json.dumps(rows, indent=2) + "\n", encoding="ascii")


def workload(scene):
    if scene is None:
        return Workload("empty", (), outside=True)
    origins, passing = SCENES[scene]
    return Workload("outside", origins, outside=True, in_frustum=passing)


def unique(pairs):
    value = dict(pairs)
    check(len(value) == len(pairs), "duplicate replay field")
    return value


def decoded_work(result):
    """Repack decoder values in scene ABI order. The original GPU bindings remain unknown."""
    counts = result["statistics"]
    copies = {"bucket.bin": struct.pack("<4I", counts["requested"], counts["effective"],
                                        counts["dropped"], counts["overflow"])}
    if result["detailed"]:
        copies["items.bin"] = b"".join(struct.pack("<4I", *item) for item in result["list"])
    return copies


def verify(folder, row, reader, copies=None, *, legacy_projection=False):
    name, scene, mode, experiment = row
    case = workload(scene)
    raw = {file: (folder / file).read_bytes() for file in ("replay.json", "recipe.txt", "color.rgba")}
    check(raw["recipe.txt"] == recipe(scene), "recipe")
    data = json.loads(raw["replay.json"], object_pairs_hook=unique)
    frozen(data, case)
    capacity = case.maps if experiment is None else experiment
    mesh = None if name == "direct" else dict(experimentalCapacity=experiment)
    items, = schedule(data, mode, None if mode == "plain" else capacity, None, case, mesh=mesh,
                      legacy_projection=legacy_projection)
    pub, = data["publications"]
    snapshots = sorted(p.name for p in folder.iterdir() if p.name == "early" or
                       p.name.startswith("view-"))
    expect(snapshots, ["early", "view-1"] if mode == "capture" else [], "snapshot inventory")
    if snapshots:
        view = read(reader, folder / "view-1")["execution"]
        snapshot(view, data, pub, items, case)
        early_snapshot(read(reader, folder / "early")["execution"], view)

    if scene is None:
        mask, rays = ALL, [[] for _ in ALL]
    else:
        triangles, _, _, rays = scene_views(scene)
        mask = stable_mask(triangles.values())
    if mesh is None:
        direct(folder, case)
        wanted = expected_hits(rays)
    else:
        # A Detailed list belongs to this publication alone. With observation off,
        # a single passing instance fixes membership even when the list is short.
        if items is not None:
            retained = {tuple(item[:2]) for item in items}
        elif capacity >= case.demand:
            retained = None
        else:
            check(len(case.passing_slots) == 1, "ambiguous unobserved truncation")
            retained = {(case.passing_slots[0], face) for face in range(capacity)}
        wanted = expected_hits(rays, retained)
    if not any(wanted):
        mask = ALL
    compare_pixels(raw["color.rgba"], wanted, mask)
    report = dict(files={k: hashlib.sha256(v).hexdigest() for k, v in raw.items()},
                  geometry=version(data["meshes"][0]), run=data["run"], graph=pub.get("graph"),
                  publication=[data["scene"], pub["sequence"], pub["revision"], pub["point"]],
                  operation=data["attempts"][0]["operation"], colorRevision=pub["color"],
                  output=data["output"], mode=mode,
                  request=data.get("mesh"), receipt=pub.get("mesh"), work=pub["work"],
                  prefix=items, statistics=pub.get("result", {}).get("statistics"),
                  stablePixels=len(mask), expectedHits=sum(wanted[i] is not None for i in mask))
    if mesh is not None:
        if copies is not None and "result" in pub:
            copies[name] = decoded_work(pub["result"])
            report["decodedWorkCopies"] = {
                file: hashlib.sha256(content).hexdigest() for file, content in copies[name].items()}
        # Each cube section fits one group. This prediction cannot certify the GPU-written grid.
        draw = pub["mesh"]["indirectDraws"]
        report["argumentEvidence"] = ("unobserved" if mode == "plain" else
                                      "projection-only" if legacy_projection else
                                      "graph-checked" if draw else "no-draw-checked")
        report.update(expectedGroups=min(case.demand, capacity) if draw else None,
                      actualGroups=None, visibility=None, groupTable=None,
                      recorded=None if mode == "plain" else [
                          cmd for p in pub["execution"]["passes"] for cmd in p["commands"]
                          if cmd["kind"] == "mesh-indirect"])
    return report


def collect(root, reader, origin, copies=None, *, legacy_projection=False):
    check(origin.strip(), "empty input origin")
    reports = {}
    for row in RUNS:
        name = row[0]
        try:
            reports[name] = verify(root / name, row, reader, copies,
                                   legacy_projection=legacy_projection)
        except (ValueError, KeyError, IndexError, TypeError, OSError) as error:
            raise ValueError(f"{name}: {error}") from error
    check(len({r["run"] for r in reports.values()}) == len(RUNS), "reused run")
    for reference, names in (("direct", ("plain", "full", "statistics", "restore")),
                             ("right-full", ("right-six", "right-restore")),
                             ("right-cut", ("right-plain-cut",))):
        for name in names:
            expect(reports[name]["files"]["color.rgba"], reports[reference]["files"]["color.rgba"],
                   name+" matching color")
    return dict(origin=origin, cases=reports)


def run(root, reader, origin, work_copy=None, *, legacy_projection=False):
    copies = {} if work_copy else None
    report = collect(root, reader, origin, copies, legacy_projection=legacy_projection)
    if copies is not None:
        work_copy.mkdir(parents=True)
        for name, files in copies.items():
            (work_copy / name).mkdir()
            for file, content in files.items():
                (work_copy / name / file).write_bytes(content)
        (work_copy / "source.json").write_text(json.dumps(report, indent=2), encoding="ascii")
    return report


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(required=True, dest="command")
    commands.add_parser("prepare").add_argument("root", type=Path)
    verify_parser = commands.add_parser("check")
    verify_parser.add_argument("root", type=Path)
    verify_parser.add_argument("reader", type=Path)
    verify_parser.add_argument("--origin", required=True, help="caller-declared source of inputs")
    verify_parser.add_argument("--work-copy", type=Path, help="fresh directory for decoded Work")
    verify_parser.add_argument("--legacy-projection", action="store_true",
                               help="read Mesh execution v1 without checking graph resource identity")
    args = parser.parse_args()
    if args.command == "prepare":
        prepare(args.root)
    else:
        print(json.dumps(run(args.root, args.reader, args.origin, args.work_copy,
                             legacy_projection=args.legacy_projection), indent=2))
