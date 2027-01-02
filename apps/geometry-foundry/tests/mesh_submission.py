"""Verify one externally pinned Foundry publication and its producer-side Mesh tickets."""

import argparse
import hashlib
import json
from pathlib import Path
import struct
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from mesh_reader import check_consumption, digest, measured, read_json
from mesh_replay import MAPS, RUNS, check, decoded_work, expect, read, verify, workload
from visibility_cases import CENTERS, CUBES, SIZE


CASES = {row[0]: row for row in RUNS
         if row[1] and row[2] == "capture" and row[0] != "direct"}
DEVICE = "foundry-device"
SCRIPT = "scripted-plan"
ROW = 16
IMAGE = SIZE * SIZE * 4
GEOMETRY_BYTES = 16 * 1024


def layout(capacity):
    # Versions count actual writes. The first publication clears then fills the tables,
    # compact list, counts and groups. Textures and finalized records have one writer.
    yield "counts.bin", "Work counts", "Append work", 2, ROW
    yield "bucket.bin", "Work bucket", "Finalize work", 1, ROW
    items = "items.bin" if capacity else "storage.bin"
    yield items, "Compact work", "Append work", 2, max(1, capacity)*ROW
    yield "visibility.rgba", "Visibility", "Mesh visibility", 1, IMAGE
    yield "color.rgba", "Scene Color", "Resolve visibility", 1, IMAGE
    if capacity:
        yield "groups.bin", "Mesh groups", "Expand mesh groups", 2, MAPS*ROW
        yield "header.bin", "Mesh draw header", "Finalize mesh draw", 1, ROW
        yield "arguments.bin", "Mesh arguments", "Finalize mesh draw", 1, 12
        for file, role, size in (("instances", "instances", 2*96), ("geometries", "geometries", 2*48),
                                 ("materials", "materials", 2*32), ("materialMaps", "material maps", MAPS*ROW),
                                 ("geometryData", "Scene geometry", GEOMETRY_BYTES)):
            yield file+".bin", role, "Resolve visibility", 2, size


def tickets(directory, manifest, pub, output, kind):
    """Derive addresses from the separately checked Work graph, never from the byte files."""
    graph = pub["execution"]
    resources = graph["meshResources"]
    capacity = pub["mesh"]["capacity"]
    source = manifest["source"]
    graph_id = source["graphId"]  # local Graph token owner, distinct from the execution ID
    check(type(graph_id) is int and 0 < graph_id < 2**64, "graph token owner")
    origin = dict(graph["origin"], graphId=graph_id, point=pub["point"])
    expected = {}
    raw = {}
    for i, (file, role, stage, version, size) in enumerate(layout(capacity)):
        names = resources["names"]
        check(names.count(role) == 1, "missing or ambiguous "+role)
        passes = [p["index"] for p in graph["passes"] if p["name"] == stage]
        check(len(passes) == 1, "missing or ambiguous "+stage)
        resource = names.index(role)
        if role in ("Mesh arguments", "Mesh draw header"):
            producer = resources["buffers"][role]
            expect([resource, version, passes[0], [0, size]],
                   [producer[k] for k in ("resource", "version", "producer", "range")], role)
        before = stage == "Resolve visibility" and role != "Scene Color"
        row = dict(source=origin, resource=resource, version=version, offset=0, size=size,
                   name=role, request=i, passName=stage, boundary=int(not before))
        row["pass"] = passes[0]
        if kind == DEVICE:
            content = (directory / file).read_bytes()
            check(len(content) == size, file+" length")
            raw[file] = content
            row["sha256"] = hashlib.sha256(content).hexdigest()
        expected[file] = row
    key = [int(output[k]) for k in ("run", "operation", "graph", "submission")]
    expect(manifest, dict(schemaVersion=1, kind=kind, source=origin, color=pub["color"],
                          output=key, outputPoint=int(output["point"]), copies=expected), "submission")
    check({p.name for p in directory.iterdir()} == {"submission.json", *raw}, "ticket inventory")
    return raw


def pack(values):
    return struct.pack(f"<{len(values)}I", *values)


def tables(data, raw):
    """Check all slots, including actors and sections outside the retained prefix."""
    instances, maps, geometries, materials = [], [], [], []
    for edit in data["edits"]:
        slot, generation = edit["id"][1:]
        instances.extend([generation, *edit["geometry"][1:], 1, *edit["transform"],
                          slot*len(CUBES[slot]), 0, 0, 0])
        for face, (_, _, default) in enumerate(data["meshes"][edit["geometry"][1]]["sections"]):
            paint = edit["override"] if edit["override"] and face == 1 else default
            maps.extend([*paint[1:], 0, 0])
    for item in data["materials"]:
        materials.extend([item["id"][2], 0, 0, 0, *item["rgba"]])
    for mesh in data["meshes"]:
        lo, hi = mesh["box"]
        geometries.extend([mesh["id"][2], len(mesh["positions"]), len(mesh["indices"])//3,
                           len(mesh["sections"]), *lo, 0, *hi, 0])
    for name, values in (("instances", instances), ("materialMaps", maps),
                         ("materials", materials), ("geometries", geometries)):
        check(raw[name+".bin"] == pack(values), name+" table")

    # Only the common cube is resident. Bytes outside its block and directory
    # are not geometry evidence (the unallocated heap need not be initialized).
    storage = raw["geometryData.bin"]
    cube = data["meshes"][0]
    vertices, indices = b"".join(map(pack, cube["positions"])), pack(cube["indices"])
    block = vertices + indices + b"".join(pack(section[:2]) for section in cube["sections"])
    directory = struct.unpack_from("<8I", storage)
    base = directory[1]
    check(base >= len(data["meshes"])*32 and base % 16 == 0 and
          directory == (cube["id"][2], base, len(block), 1, 0, len(vertices), 0,
                        len(vertices)+len(indices)) and storage[32:64] == bytes(32),
          "geometry directory")
    check(storage[base:base+len(block)] == block, "geometry block")


def consume(data, scene, raw, copies, oracle):
    pub, = data["publications"]
    result = pub["result"]
    stats = result["statistics"]
    capacity = pub["mesh"]["capacity"]
    expected = decoded_work(result)
    check(raw["counts.bin"] == pack([stats["tested"], stats["passed"], stats["requested"], 0]),
          "work counts")
    check(raw["bucket.bin"] == expected["bucket.bin"], "work bucket")
    frame = oracle.Frame(str(data["run"]), data["scene"], pub["sequence"], pub["revision"],
                         1, pub["graph"][0], ("graphics", pub["point"]))
    sources = {name: oracle.Source(*(row[k] for k in ("resource", "version", "offset", "size")))
               for name, row in copies.items()}
    captures = {name: (frame, sources[name], content) for name, content in raw.items()}
    if capacity:
        tables(data, raw)
        check(raw["items.bin"] == expected["items.bin"], "published list order")
    else:
        check(raw["storage.bin"] == bytes(ROW), "placeholder")
        sources["items.bin"] = sources["storage.bin"]._replace(size=0)
        captures["items.bin"] = frame, sources["items.bin"], b""

    canonical = oracle.FIRST
    colors = (oracle.RED, oracle.GREEN)
    hits = oracle.verify_visibility(
        frame, sources, captures.__getitem__, capacity=capacity, requested=stats["requested"],
        group_capacity=MAPS if capacity else 0, extent=(SIZE, SIZE), keys=canonical.keys(),
        material_colors=dict(zip(canonical.paints, colors)) if capacity else None,
        references=oracle.reference(canonical, workload(scene).passing_slots, capacity, colors=colors))
    records = measured(captures)
    records.update(check_consumption(capacity, scene, records, captures, hits, canonical, data,
                                     records["items"]))
    return dict(records, derived={} if capacity else {"items.bin": ["storage.bin", 0, 0]},
                verifiedPixels=len(hits), probes={str(x): hits[x, 32] for x in CENTERS})


def inspect(folder, case, reader, oracle, pin):
    """Callers must freeze the launch record independently of the relocatable folder."""
    kind = pin["kind"]
    check(kind in (DEVICE, SCRIPT), "unknown evidence kind")
    check(digest(folder) == pin["digest"], "input digest")
    row = CASES[case]
    report = verify(folder, row, reader)
    expect(pin, dict(kind=kind, case=case, digest=pin["digest"], run=report["run"]), "launch")
    data = read_json(folder / "replay.json")
    pub, = data["publications"]
    view = read(reader, folder / "view-1")["execution"]
    directory = folder / "mesh"
    manifest = read_json(directory / "submission.json")
    raw = tickets(directory, manifest, pub, view["output"]["id"], kind)
    evidence = None
    if kind == DEVICE:
        check(raw["color.rgba"] == (folder / "color.rgba").read_bytes(), "composite handoff")
        evidence = consume(data, row[1], raw, manifest["copies"], oracle)
    check(digest(folder) == pin["digest"], "input changed")
    return dict(schemaVersion=1, launch=pin, replay=report, tickets=manifest, consumption=evidence)


def reference_reader(support):
    sys.path.insert(0, str(support.resolve()))
    import check_visibility as oracle
    for name in ("check_visibility", "visibility_identity"):
        expected = support / (name+".py")
        check(Path(sys.modules[name].__file__).resolve() == expected.resolve(),
              "unexpected reference reader "+name)
    return oracle


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path)
    parser.add_argument("launch", type=Path, help="trusted external launch JSON")
    parser.add_argument("reader", type=Path, help="trusted capture-reader.pyz")
    parser.add_argument("support", type=Path, help="trusted Render visibility reader directory")
    args = parser.parse_args()
    oracle = reference_reader(args.support)
    pin = read_json(args.launch)
    report = inspect(args.folder, pin["case"], args.reader, oracle, pin)
    print(json.dumps(report, indent=2))


if __name__ == "__main__":
    main()
