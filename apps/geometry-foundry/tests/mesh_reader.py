"""Read relocated Foundry Mesh replays and optionally compare a separate Render capture."""

import argparse
import contextlib
import hashlib
import json
from pathlib import Path
import struct
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from mesh_replay import RUNS, check, collect, decoded_work, expect, plans, recipe, unique
from visibility_cases import ALL, CENTERS, CUBES, MAPS, SIZE, scene_views
from visibility_reference import (compare_pixels, compare_visibility, expected_hits, stable_mask,
                                  verify_work)

SCRIPTED = "scripted TestDevice readbacks from inputs/"


def digest(root, render=False):
    """Pin relative file names and bytes. The caller keeps this digest outside the package."""
    check(root.is_dir(), "missing evidence directory")
    files = {p.relative_to(root).as_posix(): p for p in root.rglob("*") if p.is_file()}
    if render:
        logs = [root.with_name(root.name + suffix) for suffix in (".validation.log", ".log")]
        logs = [p for p in logs if p.is_file()]
        check(len(logs) == 1, "missing or ambiguous Render log")
        files["../" + logs[0].name] = logs[0]
    hashes = {n: hashlib.sha256(p.read_bytes()).hexdigest() for n, p in files.items()}
    return hashlib.sha256(json.dumps(hashes, sort_keys=True).encode("ascii")).hexdigest()


def read_json(path):
    return json.loads(path.read_bytes(), object_pairs_hook=unique)


def decoded(root, report, copies, legacy):
    # Reconstruct from the original publications first. A digest in the same directory
    # cannot establish that the supplied list belongs to that publication or keeps its order.
    directory = root / "decoded"
    expected = {"source.json"}
    for case, files in copies.items():
        for name, data in files.items():
            path = directory / case / name
            expected.add(case + "/" + name)
            check(path.read_bytes() == data, f"{case} decoded {name}")
    actual = {p.relative_to(directory).as_posix() for p in directory.rglob("*") if p.is_file()}
    check(actual == expected, "decoded file inventory")
    source = read_json(directory / "source.json")
    original = report
    # Execution v1 packages predate the evidence-level field. Never promote them to v2.
    if legacy and "argumentEvidence" not in source["cases"]["full"]:
        original = dict(origin=report["origin"], cases={
            name: {k: v for k, v in row.items() if k != "argumentEvidence"}
            for name, row in report["cases"].items()})
    expect(source, original, "decoded source")
    if (root / "checked.json").exists():
        expect(read_json(root / "checked.json"), source, "saved report")


def scripted_work(result, work):
    """Repack the independently checked publication in TestDevice allocation order."""
    chunks = {}
    detailed = result["detailed"]
    if detailed:
        chunks["fixed"] = b"".join(struct.pack("<4I", *item) for item in result["fixed"])
        if result["capacity"]:
            chunks["items"] = work["items.bin"]
    stats = result["statistics"]
    chunks["counts"] = struct.pack("<4I", stats["tested"], stats["passed"], stats["requested"],
                                  stats["invalidInputs"])
    chunks["bucket"] = work["bucket.bin"]
    chunks["diagnostics"] = struct.pack("<IIQ", stats["numericFallbacks"], stats["invalidWorkItems"],
                                       stats["sequence"])
    if detailed and result["capacity"]:
        # SceneAbi::WorkCheck retains two zero padding words and the exact FP32 bit patterns.
        # Include the cleared tail and keep the consumer at each original list position.
        chunks["checks"] = b"".join(
            struct.pack("<14I8x8I", *c["instance"], c["section"], c["map"], *c["geometry"],
                        *c["material"], *c["range"], *c["indices"], c["status"],
                        *c["local"], *c["world"]) for c in result["checks"])
    return chunks


def scripted_inputs(root, report, copies):
    inputs = root / "inputs"
    check(inputs.is_dir() == (report["origin"] == SCRIPTED), "scripted input origin")
    if not inputs.is_dir():
        return
    for name, _, mode, _ in RUNS:
        expected = {}
        if mode != "plain":
            pub, = read_json(root / name / "replay.json")["publications"]
            result = pub["result"]
            # Direct has Work observation but no derived Mesh files.
            work = decoded_work(result) if name == "direct" else copies[name]
            expected = scripted_work(result, work)
        expected["color"] = (root / name / "color.rgba").read_bytes()
        chunks = inputs / name
        check({p.name for p in chunks.iterdir()} == {str(i) for i in range(len(expected))},
              name+" scripted readbacks")
        for i, (key, data) in enumerate(expected.items()):
            check((chunks / str(i)).read_bytes() == data, f"{name} scripted {key} at input {i}")


def foundry(root, reader, legacy=False):
    entries = read_json(root / "runs.json")
    expect(entries, plans(), "replay plan")
    for entry, (_, scene, _, _) in zip(entries, RUNS):
        check((root / entry["recipe"]).read_bytes() == recipe(scene), "frozen recipe")
    origin = read_json(root / "decoded/source.json")["origin"]
    check(type(origin) is str, "Foundry origin")
    copies = {}
    report = collect(root, reader, origin, copies, legacy_projection=legacy)
    decoded(root, report, copies, legacy)
    scripted_inputs(root, report, copies)
    return report


def words(raw):
    return [list(row) for row in struct.iter_unpack("<4I", raw)]


def logical_items(folder, items, effective, instances, edits):
    """Map this Run's handles to A/B only after the Render reader validates its bindings."""
    handles = {}
    for line in (folder / "births.tsv").read_text().splitlines():
        key, slot, generation = line.split("\t")
        handles[key] = int(slot), int(generation)
    actors = {handles[key]: i for i, key in enumerate(("A", "B"))}
    check(len(actors) == 2, "duplicate instance birth")
    if instances is not None:
        for (slot, _), actor in actors.items():
            start = slot * 96 + 16  # Scene instance stride and object-to-world byte offset.
            check(instances[start:start+64] == struct.pack("<16I", *edits[actor]["transform"]),
                  f"instance {actor} transform")
    normalized = []
    for slot, face, generation, geometry in items[:effective]:
        check((slot, generation) in actors and geometry == handles["cube"][1], "foreign item")
        # The Foundry cube reference uses generation one for both logical objects.
        normalized.append([actors[slot, generation], face, 1, 1])
    return normalized + items[effective:]


def measured(captures):
    """Keep the actual records separate from any interpretation of the Work order."""
    bucket, = words(captures["bucket.bin"][2])
    items = words(captures["items.bin"][2])
    header = groups = arguments = None
    if "arguments.bin" in captures:
        header, = words(captures["header.bin"][2])
        groups = words(captures["groups.bin"][2])
        arguments = list(struct.unpack("<3I", captures["arguments.bin"][2]))
    return dict(bucket=bucket, items=items, arguments=arguments, header=header, groups=groups)


def consumption(folder, capacity, scene, records, captures, hits, canonical, data):
    """Recheck the scoped Render bytes with Foundry's independent Work and ray oracles."""
    instances = captures["instances.bin"][2] if records["header"] else None
    ordered = logical_items(folder, records["items"], records["bucket"][1], instances, data["edits"])
    return check_consumption(capacity, scene, records, captures, hits, canonical, data, ordered)


def check_consumption(capacity, scene, records, captures, hits, canonical, data, ordered):
    """Compare the verified logical order, actual groups and decoded hits to independent rays."""
    header, arguments = records["header"], records["arguments"]
    work = dict(bucket=records["bucket"], items=ordered, groups=records["groups"] or [],
                count=header[0] if header else 0, commands=[arguments] if arguments else [])
    triangles, passing, _, rays = scene_views(scene)
    mask = stable_mask(triangles.values())
    prefix = verify_work(CUBES, passing, capacity, work, maps=MAPS, budget=MAPS,
                         limited=capacity < MAPS)
    wanted = expected_hits(rays, {tuple(item[:2]) for item in prefix})
    if not any(wanted):
        mask = ALL
    compare_visibility(captures["visibility.rgba"][2], work, wanted, mask)
    compare_pixels(captures["color.rgba"][2], wanted, mask)
    # Compare logical surface keys with the Foundry ray result for this retained prefix.
    # An object's slot or its material's color alone cannot identify the hit.
    keys = canonical.keys()
    for i in mask:
        xy = i % SIZE, i // SIZE
        surface = wanted[i]
        expected = None
        if surface is not None:
            birth = tuple(data["births"][surface.slot][2:])
            expected = (birth, keys.geometries[canonical.cube], surface.section,
                        surface.triangle, keys.materials[canonical.paints[surface.material]])
        check(xy in hits and hits[xy] == expected, f"reference identity {xy}")
    return dict(logicalPrefix=prefix, stablePixels=len(mask),
                stableHits=sum(wanted[i] is not None for i in mask))


# Match logical experiments, never Run numbers, transient resource slots or raw VB codes.
# The static empty world has no equivalent in Render's two-actor sequence.
PAIRS = {"direct": "direct", "plain": "unobserved", "full": "full", "statistics": "full",
         "culled": "empty", "zero": "zero", "cut": "cut", "restore": "restored",
         "right-six": "right", "right-full": "right-off", "right-plain-cut": "right-off-limited",
         "right-restore": "right-off-restored", "right-cut": "right-limited"}


def compare(row, other, scene, image, lease):
    """Report what two independently verified runs can actually compare."""
    check(len(image) == len(lease) == SIZE*SIZE*4, "cross-run extent")
    if row["receipt"]:
        expect(other["receipt"]["indirect"], row["receipt"]["indirectDraws"], "draw count")
    details = other.get("consumption")
    relation = "no-common-list"
    if details is not None:
        stats = row["statistics"]
        expect(details["bucket"], [stats[k] for k in ("requested", "effective", "dropped",
                                                      "overflow")], "cross-run bucket")
        expect(details["header"][0] if details["header"] else None, row["expectedGroups"],
               "Render Q against Foundry prediction")
        if row["prefix"] is not None:
            first, second = row["prefix"], details["logicalPrefix"]
            if sorted(first) != sorted(second):
                # C=8 can legally keep A6+B2 or B6+A2. The independent checks have
                # already tested each image against its own validated membership.
                return "different-retained-sections", 0
            relation = "same-order" if first == second else "reordered"
    mask = ALL if not row["expectedHits"] else stable_mask(scene_views(scene)[0].values())
    expect(len(mask), row["stablePixels"], "cross-run stable mask")
    for index in mask:
        start = 4*index
        check(image[start:start+4] == lease[start:start+4],
              f"cross-run color {index % SIZE},{index // SIZE}")
    return relation, len(mask)


def right_sweep(reader, root, hits, report):
    """Compare the observed Render sweep to independent rays for the two Foundry prefixes."""
    triangles, _, _, rays = scene_views("right")
    mask = stable_mask(triangles.values())
    check({(i % SIZE, i // SIZE) for i in mask} == reader.oracle.right_mask(), "right stable mask")
    expected = []
    for name in ("right-six", "right-cut"):
        prefix = report["cases"][name]["prefix"]
        expected.append(expected_hits(rays, {tuple(item[:2]) for item in prefix}))
    # The full frame has six passing sections even though its capacity is twelve.
    # Only the observed Render triplet has measured surface keys for all three steps.
    full, cut, restored = reader.RIGHT
    first, second = [(root / n / "lease.rgba").read_bytes() for n in (full, cut)]
    colors = surfaces = 0
    for i in mask:
        xy = i % SIZE, i // SIZE
        check(hits[full][xy] == hits[restored][xy], f"right recovery {xy}")
        changed = hits[full][xy] != hits[cut][xy]
        check(changed == (expected[0][i] != expected[1][i]), f"right surface change {xy}")
        if first[4*i:4*i+4] != second[4*i:4*i+4]:
            colors += 1
        elif changed:
            surfaces += 1
    return dict(frames=reader.RIGHT, stablePixels=len(mask), colorChanges=colors,
                sameColorSurfaceChanges=surfaces)


def render(root, support, host, report):
    # Only use the explicit trusted support directory. No code path comes from a replay.
    sys.path.insert(0, str(support.resolve()))
    import mesh_evidence as reader

    readers = {}
    for name in ("mesh_evidence", "check_visibility", "mesh_audit", "visibility_identity"):
        path = support / (name+".py")
        check(Path(sys.modules[name].__file__).resolve() == path.resolve(), "unexpected Render reader "+name)
        readers[path.name] = hashlib.sha256(path.read_bytes()).hexdigest()
    reader.verify(root)
    session, _, alignment = reader.run_log(root)
    sequence = reader.ORIGINAL + (reader.RIGHT + reader.OFF + reader.EDIT if session else ())
    frames, comparisons, sweep = {}, {}, {}
    for target in sequence:
        folder = root / target
        record, = reader.rows(folder / "frame.tsv", reader.FRAME)
        receipt = {k: int(v) for k, v in record.items()}
        other = frames[target] = dict(receipt=receipt, consumption=None)
        if target not in reader.CASES:
            if not receipt["direct"]:
                check((folder / "worldToClip.bin").read_bytes() ==
                      (root / "full/worldToClip.bin").read_bytes(), "Render control camera "+target)
            continue
        frame = reader.Frame(root.name, receipt["scene"], receipt["publication"],
                             receipt["revision"], 1, receipt["execution"],
                             ("graphics", receipt["point"]))
        hits, captures = reader.inspect(folder, receipt, frame, alignment)
        if target in reader.RIGHT:
            sweep[target] = hits
        records = measured(captures)
        other.update(frame=frame._asdict(), consumption=records,
                     sources={k: source._asdict() for k, (_, source, _) in captures.items()},
                     hashes={k: hashlib.sha256(raw).hexdigest() for k, (_, _, raw) in captures.items()},
                     verifiedPixels=len(hits), surfaceHits=sum(v is not None for v in hits.values()),
                     surfaceProbes={str(x): hits[x, 32] for x in CENTERS})
        if "storage.bin" in captures:
            # The zero-capacity list is a logical slice of the physical placeholder.
            other["derived"] = {"items.bin": dict(parent="storage.bin",
                                                  source=other["sources"].pop("items.bin"),
                                                  sha256=other["hashes"].pop("items.bin"))}
        # Keep unpaired frames under the Render contract alone (including its edit sweep).
        for name, scene, _, _ in RUNS:
            if PAIRS.get(name) == target:
                data = read_json(host / name / "replay.json")
                records.update(consumption(folder, receipt["capacity"], scene, records, captures,
                                           hits, reader.oracle.FIRST, data))

    for name, scene, _, _ in RUNS:
        target = PAIRS.get(name)
        row = report["cases"][name]
        if target not in sequence:
            comparisons[name] = dict(status="no-corresponding-frame")
            continue
        folder = root / target
        other = frames[target]
        # Direct archives a placeholder matrix. Its only common observation is color.
        camera = name != "direct" and row["mode"] != "plain"
        if camera:
            pub, = read_json(host / name / "replay.json")["publications"]
            check((folder / "worldToClip.bin").read_bytes() == struct.pack("<16I", *pub["worldToClip"]),
                  "cross-run camera "+name)
        relation, count = compare(row, other, scene, (host / name / "color.rgba").read_bytes(),
                                  (folder / "lease.rgba").read_bytes())
        same = None if not row["receipt"] else row["receipt"]["capacity"] == other["receipt"]["capacity"]
        comparisons[name] = dict(status="separate-runs", renderFrame=target, sameCapacity=same,
                                 cameraChecked=camera,
                                 membership=relation, comparedColorPixels=count)
    return dict(run=root.name, process=session, verifiedSequence=sequence, readers=readers,
                frames=frames, comparisons=comparisons,
                rightSweep=right_sweep(reader, root, sweep, report) if session else None)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    pin = commands.add_parser("digest")
    pin.add_argument("path", type=Path)
    pin.add_argument("--render", action="store_true")
    read = commands.add_parser("check")
    read.add_argument("root", type=Path)
    read.add_argument("reader", type=Path, help="trusted capture-reader.pyz")
    read.add_argument("--digest", required=True, help="externally frozen Foundry digest")
    read.add_argument("--legacy-projection", action="store_true")
    read.add_argument("--render", type=Path)
    read.add_argument("--render-digest")
    read.add_argument("--render-support", type=Path, help="trusted directory containing mesh_evidence.py")
    args = parser.parse_args()
    if args.command == "digest":
        print(digest(args.path, args.render))
        return
    if not (bool(args.render) == bool(args.render_digest) == bool(args.render_support)):
        parser.error("supply Render directory, digest and trusted support together")

    def verify_inputs():
        check(digest(args.root) == args.digest, "Foundry input digest")
        if args.render:
            check(digest(args.render, True) == args.render_digest, "Render input digest")

    verify_inputs()
    report = foundry(args.root, args.reader, args.legacy_projection)
    result = dict(schemaVersion=1, foundry=report, foundryDigest=args.digest, render=None,
                  captureReader=hashlib.sha256(args.reader.read_bytes()).hexdigest(),
                  foundrySource="scripted" if report["origin"] == SCRIPTED else "host-archive")
    if args.render:
        with contextlib.redirect_stdout(sys.stderr):
            result.update(render=render(args.render, args.render_support, args.root, report),
                          renderDigest=args.render_digest)
    verify_inputs()
    print(json.dumps(result, indent=2))


if __name__ == "__main__":
    main()
