"""Offline verification and explicit, single-adapter Vulkan mesh evidence runs."""

import argparse
import csv
import hashlib
import json
import os
from pathlib import Path
import re
import struct
import subprocess

import check_visibility as oracle
from visibility_identity import Frame, Handle, Source, compare_runs, verify_visibility


SCENE = """ClearSceneTable ScatterSceneTable ProbeScene Geometry Composite ClearGeometry
ClearCompactWork AppendWork FinalizeWork ClearFixedWork BuildFixedWork ClearWorkChecks ConsumeWork
ClearMeshGroups ExpandMeshGroups FinalizeMeshDraw MeshVisibility ResolveVisibility""".split()
PROBES = ["ProbeMeshArguments", "ProbeMeshBytes", "ProbeLinearColor"]
SIDE = 64
FULL = (0, 1)
# Capacity, surviving actors and enabled actors are fixed before reading any device bytes.
CASES = {
    "full": (12, FULL, 2), "half": (6, FULL, 2), "cut": (8, FULL, 2),
    "zero": (0, FULL, 2), "restored": (12, FULL, 2), "left": (6, (0,), 2),
    "right": (6, (1,), 2), "empty": (6, (), 2), "disabled": (12, (), 0),
    "reenabled": (12, FULL, 2),
}
FILES = {"Geometry Color": "color.rgba", "Work counts": "counts.bin", "Work bucket": "bucket.bin",
         "Compact work": "items.bin", "Visibility": "visibility.rgba",
         "Mesh groups": "groups.bin", "Mesh draw header": "header.bin",
         "Mesh arguments": "arguments.bin", "instances": "instances.bin",
         "geometries": "geometries.bin", "materials": "materials.bin",
         "material maps": "materialMaps.bin", "Scene geometry": "geometryData.bin"}


def check(condition, message):
    if not condition:
        raise ValueError(message)


def digest(data):
    return hashlib.sha256(data).hexdigest()


def validate_program(name, built, deployed, expected):
    check(built and digest(built) == expected, f"{name}: producer digest")
    check(built == deployed, f"{name}: deployment")
    return expected


def preflight(manifest):
    exe, *paths = map(Path, manifest.read_text(encoding="utf-8").splitlines())
    hashes = {exe.name: digest(exe.read_bytes())}
    for names, (built, deployed, digests) in zip((SCENE, PROBES), (paths[:3], paths[3:])):
        for name in names:
            filename = name + ".orsc"
            hashes[deployed.name + "/" + filename] = validate_program(
                filename, (built / filename).read_bytes(), (deployed / filename).read_bytes(),
                (digests / (name + ".sha256")).read_text(encoding="ascii").strip())
    return exe, paths[1], paths[4], hashes


def rows(path):
    with path.open(encoding="utf-8", newline="") as stream:
        return list(csv.DictReader(stream, delimiter="\t"))


def commands(header, groups, args, publication, count):
    check(header == (count, 0, publication & 0xffffffff, publication >> 32), "group header")
    check(args == (count, 1, 1), "indirect record")
    # Each retained cube face has two triangles and exactly one independent group.
    check(len(groups) == 12, "allocated group count")
    check(sorted(groups[:count]) == [(i, 0, 2, 0) for i in range(count)], "group owner or extent")
    check(not any(any(g) for g in groups[count:]), "group tail")


def reject(callback, expected):
    try:
        callback()
    except ValueError as error:
        check(expected in str(error), f"unexpected rejection: {error}")
    else:
        raise ValueError("accepted " + expected)


def controls():
    red = Handle(0, 1)
    data = struct.pack("<4I4f", 1, 0, 0, 0, 1, 0, 0, 1)
    material(data, red, oracle.RED)
    reject(lambda: material(data, red, oracle.GREEN), "base color")
    material(data, red, oracle.RED)
    validate_program("probe", b"a", b"a", digest(b"a"))
    reject(lambda: validate_program("probe", b"a", b"b", digest(b"a")), "deployment")
    reject(lambda: validate_program("probe", b"b", b"b", digest(b"a")), "producer digest")
    good = [(1, 0, 2, 0), (0, 0, 2, 0)] + [(0, 0, 0, 0)] * 10
    header = (2, 0, 0, 1)
    args = (2, 1, 1)

    def verify(h=header, g=good, a=args):
        commands(h, g, a, 1 << 32, 2)

    verify()
    reject(lambda: verify(h=(2, 0, 0, 0)), "group header")
    reject(lambda: verify(a=(1, 1, 1)), "indirect record")
    reject(lambda: verify(g=good[:-1]), "allocated group count")
    for field in range(4):
        bad = list(good[0])
        bad[field] ^= 1
        reject(lambda: verify(g=[tuple(bad)] + good[1:]), "group owner or extent")
    reject(lambda: verify(g=good[:-1] + good[:1]), "group tail")
    commands((0, 0, 1, 0), [(0, 0, 0, 0)] * 12, (0, 1, 1), 1, 0)
    verify()


def provenance(directory, frame, capacity, draw):
    # Read the executed graph independently of the copy tickets, including static clears.
    expected = {}
    records = {}
    for row in rows(directory / "graph.tsv"):
        name = row["buffer"]
        if name not in FILES:
            continue
        key = FILES[name]
        table = name in ("instances", "geometries", "materials", "material maps", "Scene geometry")
        if table and (not draw or row["name"] != "Resolve visibility"):
            continue
        if not table and row["output"] == "-":
            continue
        if row["name"] == "Clear compact work" or row["name"] == "Clear mesh groups":
            continue
        if key == "items.bin" and not capacity:
            key = "storage.bin"
        check(key not in expected and int(row["point"]) == frame.submission[1], key + " graph")
        version = row["input" if table else "output"]
        expected[key] = Source(int(row["resource"]), int(version), int(row["offset"]), int(row["size"]))
        records[key] = (int(row["pass"]), int(not table))

    actual = {}
    for row in rows(directory / "sources.tsv"):
        key = row["file"]
        check(key in expected and key not in actual, key + " unexpected capture")
        check(records[key] == (int(row["pass"]), int(row["boundary"])), key + " pass")
        seen = Frame(directory.parent.name, int(row["scene"]), int(row["publication"]),
                     int(row["revision"]), 1, int(row["execution"]), ("graphics", int(row["point"])))
        scope = Source(*(int(row[k]) for k in ("resource", "version", "offset", "size")))
        data = (directory / key).read_bytes()
        actual[key] = seen, scope, data
        match_capture(actual[key], frame, expected[key])
    check(expected.keys() == actual.keys(), "missing capture")
    if not capacity:
        # The one physical placeholder stays on disk. The selected logical prefix has no bytes.
        observed, scope, raw = actual["storage.bin"]
        check(raw == bytes(16), "zero-capacity placeholder")
        expected["items.bin"] = expected["storage.bin"]._replace(size=0)
        actual["items.bin"] = observed, scope._replace(size=0), raw[:0]
    return expected, actual


def material(data, handle, expected):
    generation, *rgba = struct.unpack_from("<I12x4f", data, handle.slot * 32)
    check(generation == handle.generation and rgba == [c / 255 for c in expected], "material base color")


def inspect(directory, receipt):
    capacity, passing, enabled = CASES[directory.name]
    count = len(passing) * oracle.FACES_PER_CUBE
    effective = min(capacity, count)
    draw = bool(capacity and enabled)
    check(receipt["capacity"] == capacity and receipt["indirect"] == int(draw) and
          receipt["direct"] == 0, "path")
    frame = Frame(directory.parent.name, receipt["scene"], receipt["publication"],
                  receipt["revision"], 1, receipt["execution"], ("graphics", receipt["point"]))
    sources, captures = provenance(directory, frame, capacity, draw)

    def raw(name):
        return captures[name][2]

    check(struct.unpack("<4I", raw("counts.bin")) == (enabled, len(passing), count, 0), "work counts")
    if draw:
        commands(struct.unpack("<4I", raw("header.bin")),
                 list(struct.iter_unpack("<4I", raw("groups.bin"))),
                 struct.unpack("<3I", raw("arguments.bin")), frame.publication, effective)
    else:
        check(not {"groups.bin", "header.bin", "arguments.bin"}.intersection(captures), "static draw")
    check(raw("color.rgba") == (directory / "lease.rgba").read_bytes(), "color handoff")
    births = {}
    for line in (directory / "births.tsv").read_text().splitlines():
        key, slot, generation = line.split("\t")
        check(key not in births, "duplicate birth")
        births[key] = Handle(int(slot), int(generation))
    scene = oracle.Scene((births["A"], births["B"]), births["cube"], (0, 6),
                         (births["red"], births["green"]))
    projection = struct.unpack("<16f", (directory / "worldToClip.bin").read_bytes())
    expected = (1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, -1, 0, -0.26, 0.1, 2)
    check(all(abs(a - b) < 1e-6 for a, b in zip(projection, expected)), "camera matrix")
    if draw:
        material(raw("materials.bin"), births["red"], oracle.RED)
        material(raw("materials.bin"), births["green"], oracle.GREEN)
        storage = raw("geometryData.bin")
        generation, base, size, flags, positions, indices, _, _ = struct.unpack_from(
            "<8I", storage, scene.cube.slot * 32)
        check(generation == scene.cube.generation and flags & 1 and base + size <= len(storage),
              "geometry range")
        for vertex, expected in enumerate(oracle.POINTS):
            check(struct.unpack_from("<3f", storage, base + positions + vertex * 12) == expected,
                  f"vertex {vertex}")
        for face in range(6):
            expected = tuple(face * 4 + i for i in (0, 1, 2, 0, 2, 3))
            check(struct.unpack_from("<6I", storage, base + indices + face * 24) == expected,
                  f"face {face}")
        for i, actor in enumerate(scene.instances):
            x, c, s = oracle.POSES[i]
            if i not in passing:
                x = 7 + i
            matrix = struct.pack("<16f", c, 0, -s, 0, 0, 0.5, 0, 0, s, 0, c, 0, x, 0.26, 0, 1)
            base = 96 * actor.slot + 16
            check(raw("instances.bin")[base:base+64] == matrix, f"actor {i} transform")
    hits = verify_visibility(frame, sources, captures.__getitem__, capacity=capacity, requested=count,
                             group_capacity=12 if draw else 0, extent=(SIDE, SIDE), keys=scene.keys(),
                             references=oracle.reference(scene, passing, capacity))
    print(directory.name, frame, "R/E/D", count, effective, count-effective,
          "Q", effective, "pixels", len(hits), "probes", [hits[x, 32] for x in (22, 38, 40, 45)])
    return hits, captures


def verify(output):
    for name, count in (("probe-empty", 0), ("probe-bytes", 1)):
        folder = output / name
        check((folder / "arguments.bin").read_bytes() == struct.pack("<3I", count, 1, 1), name)
        pattern = bytes(channel for i in range(256) for channel in (i, 255-i, i ^ 85, (i+37) % 256))
        expected = pattern * (SIDE * SIDE // 256) if count else bytes(SIDE * SIDE * 4)
        check((folder / "color.rgba").read_bytes() == expected, name + " pixels")
    previous = 0
    seen = set()
    scene = None
    results = {}
    inputs = {}
    for number, name in enumerate(("direct", "full", "unobserved", "half", "cut", "zero",
                                   "restored", "left", "right", "empty", "disabled", "reenabled",
                                   "direct-after"), 1):
        folder = output / name
        record, = rows(folder / "frame.tsv")
        data = {k: int(v) for k, v in record.items()}
        if scene is None:
            scene = data["scene"]
        check(data["publication"] == number and data["point"] > previous and scene == data["scene"],
              name + " sequence")
        previous = data["point"]
        if name in CASES:
            check(data["execution"] and data["execution"] not in seen, "repeated execution")
            seen.add(data["execution"])
            results[name], inputs[name] = inspect(folder, data)
        else:
            direct = name != "unobserved"
            check(data["indirect"] == int(not direct) and data["direct"] == (12 if direct else 0),
                  "control path")
            check(not (folder / "sources.tsv").exists(), "unexpected capture")
            check((folder / "lease.rgba").read_bytes() == (output / "full/color.rgba").read_bytes(),
                  name + " control")
    for name in ("restored", "reenabled"):
        compare_runs(results["full"], results[name])
    # Substitute valid, completed earlier resources off device. Equal extents and even
    # identical bytes cannot legitimize the wrong submission.
    for source, target, names in (("left", "right", ("items.bin", "groups.bin", "instances.bin",
                                                    "visibility.rgba", "materialMaps.bin")),
                                  ("full", "half", ("arguments.bin", "header.bin"))):
        for key in names:
            old, current = inputs[source][key], inputs[target][key]
            check(len(old[2]) == len(current[2]), "unequal negative control")
            reject(lambda: match_capture(old, *current[:2]), "foreign submission")
            match_capture(current, *current[:2])


def match_capture(actual, frame, source):
    check(actual[0] == frame, "foreign submission")
    check(actual[1] == source and len(actual[2]) == source.size, "source or size")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("mode", choices=("check", "run", "verify"))
    parser.add_argument("path", type=Path, help="generated mesh-inputs.txt or existing output for verify")
    parser.add_argument("--adapter")
    parser.add_argument("--output", type=Path)
    args = parser.parse_args()
    controls()
    if args.mode == "verify":
        verify(args.path)
        return
    exe, programs, probes, hashes = preflight(args.path)
    print(json.dumps(hashes, indent=2), flush=True)
    if args.mode == "check":
        return
    check(args.adapter and args.output and not args.output.exists(), "exact adapter and fresh output required")
    subprocess.run([exe, "scripted", programs, probes], check=True)
    env = dict(os.environ, VK_LOADER_LAYERS_ENABLE="VK_LAYER_KHRONOS_validation",
               VK_KHRONOS_VALIDATION_VALIDATE_SYNC="true",
               VK_KHRONOS_VALIDATION_REPORT_FLAGS="info,warn,perf,error",
               VK_KHRONOS_VALIDATION_DEBUG_ACTION="VK_DBG_LAYER_ACTION_LOG_MSG")
    result = subprocess.run([exe, "vulkan", programs, probes, args.output, args.adapter],
                            env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    log = result.stdout
    print(log.decode(errors="replace"), flush=True)
    result.check_returncode()
    check(not re.search(rb"VUID-|SYNC-HAZARD|Validation (Error|Warning)", log), "validation failure")
    check(preflight(args.path)[3] == hashes, "program drift")
    verify(args.output)


if __name__ == "__main__":
    main()
