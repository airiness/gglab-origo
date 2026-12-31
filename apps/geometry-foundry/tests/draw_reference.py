"""Prepare or verify paired direct raster and compute references using the offscreen host."""

import argparse
from copy import deepcopy
import hashlib
import json
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from check_offscreen import BLUE, GREEN, RED, check, read
from check_pressure import (Workload, direct, early_snapshot, expect, frozen, schedule,
                            snapshot, verify_result, version)


# At depth 2 the horizontal frustum planes are x = +/-2 at the cube centres.
# Even a rotated half-metre cube cannot straddle a plane at these positions.
SCENES = {
    "left": ((-0.625, 8), (0,)),
    "right": ((7, 0.625), (1,)),
    "empty": ((7, 8), ()),
    "both": ((-0.625, 0.625), (0, 1)),
}
# Keep C=0 (demand but no list storage) distinct from zero demand with storage.
RUNS = [
    ("left", "left", 6), ("right", "right", 6), ("empty", "empty", 6),
    ("full", "both", 12), ("half", "both", 6), ("cut", "both", 8),
    ("zero", "both", 0), ("restore", "both", 12),
] + [(name + "-plain", name, None) for name in SCENES]

# Fixed face interiors at y=32 in the 64 x 64 output. A and B never overlap.
PROBES = ((22, 0, 1, RED), (40, 1, 5, RED), (45, 1, 1, GREEN))


def recording(scene):
    lines = ["foundry-cpu-1 120 2 0 2 1 4"]
    for i, x in enumerate(SCENES[scene][0]):
        lines.append(f"1 {2*i+1} 0 configure cube 0 0 0.5 0.25 0 {x} 0.26 0 0 0 0 0 0 0")
        lines.append(f"1 {2*i+2} 0 burst 1")
    return ("\n".join(lines) + "\n").encode("ascii")


def prepare(root):
    root.mkdir(parents=True)
    for scene in SCENES:
        (root / (scene + ".txt")).write_bytes(recording(scene))
    rows = [dict(name=name, recipe=scene + ".txt", plan="outside",
                 options=["plain"] if capacity is None else ["capture", str(capacity)])
            for name, scene, capacity in RUNS]
    (root / "runs.json").write_text(json.dumps(rows, indent=2) + "\n", encoding="ascii")


def probes(pixels, scene, items):
    samples = []
    for x, slot, face, color in PROBES:
        visible = slot in SCENES[scene][1]
        start = 4*(32*64+x)
        expected = color if visible else BLUE
        check(pixels[start:start+4] == expected, f"pixel {x},32")
        # This reports membership of the front face only. A missing face does
        # not predict the visibility of a different triangle behind it.
        samples.append(dict(x=x, y=32, rgba=expected.hex(), object=slot+1, section=face,
                            retained=None if items is None else [slot, face, 1, 1] in items))
    return samples


def verify(root, scene, capacity, reader):
    origins, passing = SCENES[scene]
    case = Workload("outside", origins, outside=True, in_frustum=passing)
    recipe = (root / "recipe.txt").read_bytes()
    check(recipe == recording(scene), "recording")
    data = json.loads((root / "replay.json").read_bytes())
    frozen(data, case)
    mode = "plain" if capacity is None else "capture"
    (items,) = schedule(data, mode, capacity, None, case)
    (pub,) = data["publications"]
    selected = {"early", "view-1"} if items is not None else set()
    expect(sorted(p.name for p in root.iterdir() if p.name == "early" or p.name.startswith("view-")),
           sorted(selected), "snapshot inventory")
    if items is not None:
        view = read(reader, root / "view-1")["execution"]
        snapshot(view, data, pub, items, case)
        early_snapshot(read(reader, root / "early")["execution"], view)
    pixels = (root / "color.rgba").read_bytes()
    samples = probes(pixels, scene, items)
    direct(root, case)
    report = dict(scene=scene, recipe=hashlib.sha256(recipe).hexdigest(), run=data["run"],
                  publication=[data["scene"], pub["sequence"], pub["revision"], pub["point"]],
                  output=data["output"], graph=pub.get("graph"), geometry=version(data["meshes"][0]),
                  draws=pub["draws"], rgba=hashlib.sha256(pixels).hexdigest(), probes=samples,
                  capacity=capacity, work=pub["work"], consumed=items)
    if items is not None:
        report["statistics"] = pub["result"]["statistics"]
        report["consumeGroups"] = [groups for p in pub["execution"]["passes"]
                                   for command, groups in p["dispatches"] if command == "Consume work"]
    return report, data, pixels, case


def controls(records):
    """Mutate copies after loading real runs. Never submit an invalid record to a device."""
    _, left, old_pixels, _ = records["left"]
    _, right, pixels, case = records["right"]
    pub = right["publications"][0]
    original = pub["result"]
    stale = left["publications"][0]["result"]
    rejected = {}

    def reject(label, action, field):
        try:
            action()
        except ValueError as error:
            check(field in str(error), f"{label} failed elsewhere: {error}")
            rejected[label] = str(error)
        else:
            raise ValueError("accepted " + label)

    def consume(result):
        return verify_result(right, dict(pub, result=result), 6, True, case)

    # Both instances still have valid map addresses. Keep B's publication and
    # all counts while replacing the consumer alone, then the list as well.
    reject("old checks", lambda: consume(dict(original, checks=stale["checks"])), "checks[0]")
    reject("old block", lambda: consume(dict(original, list=stale["list"],
                                             checks=stale["checks"])), "empty block")
    reject("old image", lambda: probes(old_pixels, "right", None), "pixel 22,32")
    reject("wrong run", lambda: consume(dict(original, run=left["run"])), "Work origin run")
    wrong = deepcopy(original)
    wrong["publication"][2] -= 1
    reject("wrong revision", lambda: consume(wrong), "Work origin publication")
    wrong = deepcopy(original)
    wrong["checks"][1]["instance"][1] += 1
    reject("wrong generation", lambda: consume(wrong), "checks[1]")
    wrong = deepcopy(original)
    wrong["checks"][1]["material"] = [0, 1]
    reject("wrong B1 material", lambda: consume(wrong), "checks[1] attributes.material")
    probes(pixels, "right", consume(original))

    # Exercise both legal reservation orders even on a GPU that always picks A.
    _, full, _, both = records["full"]
    full_pub = full["publications"][0]
    full_result = full_pub["result"]
    items, checks = full_result["list"], full_result["checks"]
    swapped = dict(full_result, list=items[6:]+items[:6], checks=checks[6:]+checks[:6])

    def complete(result):
        verify_result(full, dict(full_pub, result=result), 12, True, both)

    complete(swapped)
    reject("unpaired reorder", lambda: complete(dict(swapped, checks=checks)), "checks[0]")
    complete(full_result)

    # Rebuild both 6+2 prefixes from the full publication. Leave the cut
    # publication and overflow counters in place. Never sort the real samples.
    _, cut, _, _ = records["cut"]
    cut_pub = cut["publications"][0]

    def truncated(order):
        result = dict(cut_pub["result"], list=[items[i] for i in order],
                      checks=[checks[i] for i in order])
        verify_result(cut, dict(cut_pub, result=result), 8, True, both)

    truncated(range(8))
    truncated((6, 7, 8, 9, 10, 11, 0, 1))
    reject("interleaved blocks", lambda: truncated((0, 1, 2, 3, 6, 7, 8, 9)), "list[4]")
    verify_result(cut, cut_pub, 8, True, both)
    return rejected


def compare(root, reader):
    records = {}
    for name, scene, capacity in RUNS:
        try:
            records[name] = verify(root / name, scene, capacity, reader)
        except (ValueError, KeyError, TypeError, IndexError, OSError) as error:
            raise ValueError(f"{name}: {error}") from error
    check(len({row[1]["run"] for row in records.values()}) == len(records), "reused run")
    for name, scene, capacity in RUNS:
        if capacity is not None:
            _, data, pixels, _ = records[name]
            _, plain, reference, _ = records[scene + "-plain"]
            check(pixels == reference, name + " changed direct image")
            # IDs are local to each process. Both versions of the scene were
            # independently checked against the same recipe and slot generations.
            expect(data["end"], plain["end"], name + " changed simulation")
    return dict(runs={name: row[0] for name, row in records.items()},
                rejected=controls(records))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    actions = parser.add_subparsers(dest="action", required=True)
    actions.add_parser("prepare").add_argument("directory", type=Path)
    verify_parser = actions.add_parser("check")
    verify_parser.add_argument("directory", type=Path)
    verify_parser.add_argument("--reader", type=Path, required=True)
    args = parser.parse_args()
    try:
        if args.action == "prepare":
            prepare(args.directory)
        else:
            print(json.dumps(compare(args.directory, args.reader), indent=2))
    except (ValueError, KeyError, TypeError, IndexError, OSError) as error:
        sys.exit(f"Reference failed: {error}")
