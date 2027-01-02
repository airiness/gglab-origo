"""Offline verification and explicit, single-adapter Vulkan mesh evidence runs."""

import argparse
import hashlib
import itertools
import json
import os
from pathlib import Path
import re
import secrets
import struct
import subprocess

import check_visibility as oracle
from mesh_audit import (CASES, EDIT, FRAME, LIMITS, MARKER_CASES, MIXED_CASES, MIXED_GROUPS,
                        MIXED_OFF, OFF, ORIGINAL, RIGHT, TICKETS, audit, check, mixed_order, rows,
                        validation, view_size)
from visibility_identity import (CreationKeys, Frame, Handle, Source, compare_group_members,
                                 compare_runs, verify_group_markers, verify_visibility)


SCENE = """ClearSceneTable ScatterSceneTable ProbeScene Geometry Composite ClearGeometry
ClearCompactWork AppendWork FinalizeWork ClearFixedWork BuildFixedWork ClearWorkChecks ConsumeWork
ClearMeshGroups ExpandMeshGroups FinalizeMeshDraw MeshVisibility ResolveVisibility""".split()
PROBES = ["ProbeMeshArguments", "ProbeMeshBytes", "ProbeLinearColor", "MeshGroupMarkers"]
SIDE = 64
CYAN = bytes((0, 255, 255, 255))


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


def provenance(directory, frame, capacity, draw, alignment, *, marked, command_file, mixed=False):
    plan = audit(directory, frame, capacity, draw, alignment, marked=marked, command_file=command_file,
                 mixed=mixed)
    run = directory.parent.parent if marked else directory.parent
    if mixed:
        run = run.parent
    expected, actual = {}, {}
    for key, access in plan.items():
        version = access.version if access.output == "-" else int(access.output)
        expected[key] = Source(access.resource, version, 0, access.size)
    for row in rows(directory / "sources.tsv", TICKETS):
        key = row["file"]
        check(key in plan and key not in actual, key + " unexpected capture")
        a = plan[key]
        check((a.index, int(a.output != "-")) == (int(row["pass"]), int(row["boundary"])),
              key + " pass or boundary")
        seen = Frame(run.name, int(row["scene"]), int(row["publication"]),
                     int(row["revision"]), 1, int(row["execution"]), ("graphics", int(row["point"])))
        scope = Source(*(int(row[k]) for k in ("resource", "version", "offset", "size")))
        data = (directory / key).read_bytes()
        actual[key] = seen, scope, data
        match_capture(actual[key], frame, expected[key])
    check(expected.keys() == actual.keys(), "missing capture")
    expected_files = set(plan) | {"worldToClip.bin", "lease.rgba"}
    check({p.name for p in directory.iterdir() if p.suffix in (".bin", ".rgba")} == expected_files,
          "unexpected or missing raw file")
    if not capacity:
        # The one physical placeholder stays on disk. The selected logical prefix has no bytes.
        observed, scope, raw = actual["storage.bin"]
        check(raw == bytes(16), "zero-capacity placeholder")
        expected["items.bin"] = expected["storage.bin"]._replace(size=0)
        actual["items.bin"] = observed, scope._replace(size=0), raw[:0]
    return expected, actual


def material(data, handle, expected):
    generation, *rgba = struct.unpack_from("<I12x4f", data, handle.slot * 32)
    check(generation == handle.generation and rgba == [oracle.fp32(c / 255) for c in expected], "material base color")


def inspect(directory, receipt, frame, alignment, *, marked=False, command_file=False):
    capacity, passing, enabled = CASES[directory.name]
    count = len(passing) * oracle.FACES_PER_CUBE
    effective = min(capacity, count)
    draw = bool(capacity and enabled)
    check(receipt["capacity"] == capacity and receipt["indirect"] == int(draw) and
          receipt["direct"] == 0, "path")
    sources, captures = provenance(directory, frame, capacity, draw, alignment,
                                   marked=marked, command_file=command_file)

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
    check(set(births) == {"A", "B", "cube", "red", "green"}, "missing birth")
    scene = oracle.Scene((births["A"], births["B"]), births["cube"], (0, 6),
                         (births["red"], births["green"]))
    projection = struct.unpack("<16f", (directory / "worldToClip.bin").read_bytes())
    expected = (1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, -1, 0, -0.26, 0.1, 2)
    check(all(abs(a - b) < 1e-6 for a, b in zip(projection, expected)), "camera matrix")
    colors = (oracle.RED, CYAN if directory.name == EDIT[0] else oracle.GREEN)
    palette = dict(zip(scene.paints, colors))
    if draw:
        check(len(palette) == 2, "material handle alias")
        for handle, color in palette.items():
            material(raw("materials.bin"), handle, color)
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
    plan = dict(capacity=capacity, requested=count, group_capacity=12 if draw else 0,
                keys=scene.keys(), material_colors=palette if draw else None,
                references=oracle.reference(scene, passing, capacity, colors=colors))
    hits = verify_visibility(frame, sources, captures.__getitem__, extent=(SIDE, SIDE), **plan)
    if marked and draw:
        members = verify_group_markers(frame, sources, captures.__getitem__, **plan)
        check(len(members) == len(set(members)) == effective, "marker membership")
        # The two draws share the exact expansion. Other frames can have another legal order.
        visible = {code >> oracle.LOCAL_BITS for code, in struct.iter_unpack("<I", raw("visibility.rgba"))
                   if code != oracle.BACKGROUND}
        hidden = set(range(len(members))) - visible
        if directory.name == "full":
            check(hidden, "fixture did not exercise a hidden group")
        print("markers", directory.name, "members", members, "without VB pixels", sorted(hidden))
    print(directory.name, frame, "R/E/D", count, effective, count-effective,
          "Q", effective, "pixels", len(hits), "probes", [hits[x, 32] for x in (22, 38, 40, 45)])
    return hits, captures


def probes_ok(output):
    for name, count in (("probe-empty", 0), ("probe-bytes", 1)):
        folder = output / name
        check((folder / "arguments.bin").read_bytes() == struct.pack("<3I", count, 1, 1), name)
        pattern = bytes(channel for i in range(256) for channel in (i, 255-i, i ^ 85, (i+37) % 256))
        expected = pattern * (SIDE * SIDE // 256) if count else bytes(SIDE * SIDE * 4)
        check((folder / "color.rgba").read_bytes() == expected, name + " pixels")


def constant_alignment(section):
    limits = re.findall(r"^VulkanMutableV1 .+ constantsBytes=(\d+) constantAlignment=(\d+)$",
                        section, re.MULTILINE)
    check(len(limits) == 1, "missing or ambiguous constant alignment")
    maximum, alignment = map(int, limits[0])
    view_size(alignment, maximum)
    return alignment


def device_log(log, adapter=None):
    validation(log)
    # Older logs contain the scripted run before the actual instance. It cannot
    # supply any missing device steps or the positive validation evidence.
    section = log.split("CURRENT-VALIDATION-ENABLED", 1)[1]
    match = re.search(r"^(.+) uuid=([0-9a-fA-F-]{36})$", section, re.MULTILINE)
    check(match and (not adapter or match[1] == adapter), "missing adapter or wrong device")
    check("VulkanMutableV1 resources=256 samplers=8 " in section, "missing device strategy")
    return section, constant_alignment(section)


def run_checked(command, env, path, confirm):
    """Drain merged native output, preserve failed logs, and fail closed at each checkpoint."""
    phases = ["device", "probes"]
    with path.open("xb", buffering=0) as record:
        with subprocess.Popen(command, env=env, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                              stderr=subprocess.STDOUT) as child:
            record.write(f"mesh session {secrets.token_hex(16)} pid={child.pid}\n".encode())
            log = bytearray()
            failure = None
            try:
                for line in child.stdout:
                    record.write(line)
                    log.extend(line)
                    if not line.startswith(b"validation checkpoint "):
                        continue
                    phase = line.split()[-1].decode("ascii")
                    try:
                        check(phases and phases.pop(0) == phase, "unexpected checkpoint")
                        confirm(phase, log.decode(errors="replace").replace("\r", ""))
                        child.stdin.write((phase + "\n").encode())
                        child.stdin.flush()
                    except Exception as error:
                        # EOF rejects the checkpoint in C++. Keep draining the diagnostic
                        # and wait for the process to exit before returning to the caller.
                        failure = error
                        child.stdin.close()
            finally:
                child.stdin.close()
            status = child.wait()
            record.write(f"\nmesh exit {status}\n".encode())
            print(log.decode(errors="replace"), flush=True)
            if failure:
                raise failure
            check(status == 0, f"mesh subprocess failed ({status})")
            check(not phases, "missing validation checkpoint")
            validation(log.decode(errors="replace"))


def run_log(output):
    path = output.with_name(output.name + ".validation.log")
    modern = path.exists()
    if not modern:
        path = output.with_name(output.name + ".log")
    check(path.is_file(), "missing validation log: " + str(path))
    log = path.read_text(encoding="utf-8", errors="replace")
    section, alignment = device_log(log)
    lines = [s.strip() for s in section.splitlines() if s.strip()]
    session = None
    transcript = log.splitlines()
    markers = [line for line in transcript if re.match(r"^\s*mesh\s+(?:session|exit)\b", line)]
    if modern:
        start = re.fullmatch(r"mesh session ([0-9a-f]{32}) pid=(\d+)", transcript[0])
        check(start and markers == [transcript[0], "mesh exit 0"] and transcript[-1] == "mesh exit 0",
              "missing session, multiple sessions or failed execution")
        session = start.groups()
    else:
        check(not markers and "validation checkpoint" not in log and "frame right-full" not in log,
              "missing session log for extended capture")
    prologue = [s for s in lines if s.startswith(("validation checkpoint", "qualified indirect="))]
    probes = [f"qualified indirect=({n},1,1) bytes={SIDE * SIDE * 4}" for n in (0, 1)]
    expected = (["validation checkpoint device"] + probes + ["validation checkpoint probes"]
                if modern else probes)
    check(prologue == expected and lines.index(expected[-1]) < lines.index("frame direct"),
          "missing or out-of-order qualification")
    return session, lines, alignment


def verify_marked(output, log, alignment, public_end, previous, original_scene, seen, reference):
    """A separate scene in this process, with its own warm-up, publication and graph history."""
    root = output / "markers"
    check({d.name for d in root.iterdir()} == set(MARKER_CASES), "isolated frame set")
    labels = ["marker frame " + n for n in MARKER_CASES]
    check([s for s in log if s.startswith("marker frame ")] == labels, "marker frame order")
    pos = log.index(public_end) + 1
    births = (root / "direct/births.tsv").read_bytes()
    scene = None
    for number, name in enumerate(MARKER_CASES, 1):
        folder = root / name
        row, = rows(folder / "frame.tsv", FRAME)
        data = {key: int(value) for key, value in row.items()}
        if scene is None:
            scene = data["scene"]
        check(scene > 0 and scene != original_scene and data["scene"] == scene and
              data["publication"] == number and data["point"] == previous + 1 and
              (folder / "births.tsv").read_bytes() == births, "marker session or submission")
        revision = {"empty": 9, "disabled": 11}.get(name, 7)
        check(data["revision"] == revision, "marker fixture revision")
        frame = Frame(output.name, scene, number, revision, 1, data["execution"],
                      ("graphics", data["point"]))
        previous = data["point"] + 1
        check(log[pos:pos+4] == [labels[number-1],
              f"publication={number} revision={revision} point={data['point']}",
              f"scene={scene} execution={frame.execution} capacity={data['capacity']}",
              f"sample point={previous}"], name + " marker receipt")
        pos += 4
        if name == "direct":
            check(not frame.execution and data["direct"] == 12 and not data["indirect"] and
                  not data["capacity"] and {p.name for p in folder.iterdir()} ==
                  {"frame.tsv", "lease.rgba", "births.tsv", "worldToClip.bin"} and
                  (folder / "lease.rgba").read_bytes() == (output / "direct/lease.rgba").read_bytes(),
                  "marker warm-up")
            continue
        check(frame.execution > 0 and frame.execution not in seen, "marker graph execution")
        seen.add(frame.execution)
        hits, _ = inspect(folder, data, frame, alignment, marked=True)
        if name in ("full", "restored"):
            compare_runs(reference, hits)
            check((folder / "lease.rgba").read_bytes() == (root / "direct/lease.rgba").read_bytes(),
                  "marker color recovery")
    return pos, previous, scene


def mixed_camera(folder):
    expected = (1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, -1, 0, 0, 0.1, 2)
    projection = struct.unpack("<16f", (folder / "worldToClip.bin").read_bytes())
    check(all(abs(a - b) < 1e-6 for a, b in zip(projection, expected)), "mixed camera")
    return projection


def grid_plane_maxima(projection, transform, minimum, maximum):
    """Enumerate box corners independently of the shader's support-point calculation."""
    def apply(matrix, point):
        # Captured matrices store columns. Keep homogeneous coordinates through both products.
        return tuple(sum(a * b for a, b in zip(matrix[row::4], point)) for row in range(4))

    planes = []
    for corner in itertools.product(*zip(minimum, maximum)):
        x, y, z, w = apply(projection, apply(transform, (*corner, 1)))
        # Left, top, right, bottom and near. Infinite reverse Z has no far plane.
        planes.append((w + x, w - y, w - x, w + y, w - z))
    return tuple(map(max, zip(*planes)))


def mixed_bindings(captures, actor, grid, paints, projection, translation_x):
    """Check every section and return the frustum result for the bound grid."""
    instances = captures["instances.bin"][2]
    instance = actor.slot * 96
    check(struct.unpack_from("<4I", instances, instance) ==
          (actor.generation, *grid, 1) and struct.unpack_from("<I", instances, instance+80) == (0,),
          "grid instance")
    transform = struct.unpack_from("<16f", instances, instance+16)
    check(transform == (1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, translation_x, 0, 0, 1),
          "grid transform")
    # GeometryRecord has two float4 bounds after the four integer fields. Only XYZ
    # participates in culling. Cell extremes project to pixels (8,54) and (53,8).
    layout = struct.Struct("<4I3f4x3f4x")
    geometry = layout.unpack_from(captures["geometries.bin"][2], grid.slot * layout.size)
    check(geometry[:4] == (grid.generation, 108, 36, 3), "grid geometry")
    minimum, maximum = geometry[4:7], geometry[7:]
    check(minimum == (-1.5, -1.375, 0) and maximum == (1.3125, 1.5, 0), "grid bounds")
    storage = captures["geometryData.bin"][2]
    generation, base, size, flags, positions, indices, _, ranges = struct.unpack_from(
        "<8I", storage, grid.slot * 32)
    check(generation == grid.generation and flags & 1 and base >= 32 and base % 16 == size % 16 == 0
          and base + size <= len(storage), "grid block")
    block = storage[base:base+size]
    sections = struct.pack("<6I", 0, 1, 1, 33, 34, 2)
    corners = struct.pack("<108I", *range(108))
    check(block[ranges:ranges+len(sections)] == sections, "grid sections")
    check(block[indices:indices+len(corners)] == corners, "grid indices")
    for triangle in range(36):
        y, x = divmod(triangle, 6)
        for lane, (dx, dy) in enumerate(((0, 0), (0, 6), (5, 0))):
            first = positions + (3 * triangle + lane) * 12
            point = ((8*x + dx - 24) / 16, (24 - 8*y - dy) / 16, 0)
            check(block[first:first+12] == struct.pack("<3f", *point), "grid positions")
    for i, paint in enumerate((paints[0], paints[1], paints[0])):
        check(struct.unpack_from("<2I", captures["materialMaps.bin"][2], i*16) == paint,
              "grid material map")
    # Both frozen poses have plane maxima well outside the shader's rounding margin.
    return min(grid_plane_maxima(projection, transform, minimum, maximum)) >= 0


def inspect_mixed(folder, frame, alignment, marked):
    case = folder.name
    capacity = MIXED_CASES[case]
    enabled = case != "disabled"
    draw = bool(capacity and enabled)
    projection = mixed_camera(folder)
    sources, captures = provenance(folder, frame, capacity, draw, alignment,
                                   marked=marked, command_file=True, mixed=True)
    # This scene creates a single instance and geometry in fresh tables.
    actor = grid = Handle(0, 1)
    paints = Handle(0, 1), Handle(1, 1)
    keys = CreationKeys({actor: "A"}, {grid: "mixed grid"}, dict(zip(paints, ("red", "green"))))
    # Static clears capture no geometry table for Mesh draw or resolve. Append work still binds it.
    # Zero capacity requests three sections. Disabled instances return before reading geometry.
    passing = case == "zero"
    if draw:
        passing = mixed_bindings(captures, actor, grid, paints, projection,
                                 translation_x=8 if case == "empty" else 0)
    requested = 3 if passing else 0
    effective = min(requested, capacity)
    check(struct.unpack("<4I", captures["counts.bin"][2]) ==
          (int(enabled), int(passing), requested, 0), "mixed work counts")
    # Cumulative (group, triangle) counts after retaining each complete section.
    groups, triangles = ((0, 0), (1, 1), (4, 34), (5, 36))[effective]
    if draw:
        check(struct.unpack("<3I", captures["arguments.bin"][2]) == (groups, 1, 1),
              "mixed indirect groups")
    references = oracle.mixed_reference(actor, grid, paints, capacity=capacity, passing=passing)
    palette = dict(zip(paints, (oracle.RED, oracle.GREEN)))
    plan = dict(capacity=capacity, requested=requested, group_capacity=MIXED_GROUPS if draw else 0,
                references=references, keys=keys, material_colors=palette if draw else None)
    hits = verify_visibility(frame, sources, captures.__getitem__, extent=(SIDE, SIDE), **plan)
    seen = {h[3] for h in hits.values() if h is not None}
    check(len(hits) == SIDE * SIDE and seen == set(range(triangles)),
          "mixed triangle coverage")
    check(captures["color.rgba"][2] == (folder / "lease.rgba").read_bytes(), "mixed color handoff")
    members = ()
    if marked and draw:
        members = verify_group_markers(frame, sources, captures.__getitem__, **plan)
        check(len(members) == groups, "mixed marker count")
    print("mixed", "marked" if marked else "plain", case, frame, "R/E/Q", requested, effective,
          groups, "triangles", len(seen), "members", members)
    return hits, members


def verify_mixed(output, log, alignment, previous_run, original_scene, seen):
    pos, previous, marker_scene = previous_run
    scenes = {original_scene, marker_scene}
    regular = {}
    labels = []
    for marked in (False, True):
        root = output / "mixed"
        if marked:
            root /= "markers"
        names = mixed_order(marked)
        check({p.name for p in root.iterdir()} == set(names) | (set() if marked else {"markers"}),
              "mixed frame set")
        results = {}
        scene = None
        for number, name in enumerate(names, 1):
            folder = root / name
            row, = rows(folder / "frame.tsv", FRAME)
            data = {k: int(v) for k, v in row.items()}
            if scene is None:
                scene = data["scene"]
                check(scene > 0 and scene not in scenes, "mixed scene identity")
                scenes.add(scene)
            revision = {"empty": 5, "disabled": 6}.get(name, 4)
            capacity = 0 if name == "direct" else MIXED_CASES[MIXED_OFF.get(name, name)]
            indirect = int(capacity > 0 and name != "disabled")
            execution = data["execution"]
            check(data == dict(scene=scene, publication=number, revision=revision, point=previous+1,
                               capacity=capacity, indirect=indirect, direct=3 if name == "direct" else 0,
                               execution=execution), "mixed frame receipt")
            frame = Frame(output.name, scene, number, revision, 1, execution, ("graphics", previous+1))
            labels.append(("mixed marker frame " if marked else "mixed frame ") + name)
            check(log[pos:pos+4] == [labels[-1],
                  f"publication={number} revision={revision} point={previous+1}",
                  f"scene={scene} execution={execution} capacity={capacity}", f"sample point={previous+2}"],
                  "mixed execution sequence")
            pos += 4
            previous += 2
            check((folder / "births.tsv").read_text().splitlines() ==
                  ["red\t0\t1", "green\t1\t1", "grid\t0\t1", "A\t0\t1"], "mixed creation keys")
            if name in MIXED_OFF:
                mixed_camera(folder)
            if name not in MIXED_CASES:
                target = MIXED_OFF.get(name, "full")
                check(not execution and {p.name for p in folder.iterdir()} ==
                      {"frame.tsv", "lease.rgba", "births.tsv", "worldToClip.bin"} and
                      (folder / "lease.rgba").read_bytes() == (root / target / "color.rgba").read_bytes(),
                      "mixed Direct or observation-off control")
                continue
            check(execution > 0 and execution not in seen, "mixed graph execution")
            seen.add(execution)
            results[name] = inspect_mixed(folder, frame, alignment, marked)
            if marked:
                compare_runs(regular[name][0], results[name][0])
        compare_runs(results["full"][0], results["restored"][0])
        if marked:
            compare_group_members(results["full"][1], results["restored"][1])
        else:
            regular = results
    check([s for s in log if s.startswith("mixed ")] == labels, "mixed log order")


def verify(output, *, require_markers=False, require_mixed=False):
    session, log, alignment = run_log(output)
    probes_ok(output)
    frames = ORIGINAL + (RIGHT + OFF + EDIT if session else ())
    mixed = require_mixed or (output / "mixed").exists() or any(s.startswith("mixed ") for s in log)
    marked = (mixed or require_markers or (output / "markers").exists() or
              any(line.startswith("marker frame ") for line in log) or
              any((output / n / "draws.tsv").exists() for n in frames))
    check(not marked or session, "markers need a process session")
    check({p.name for p in output.iterdir() if p.is_dir()} ==
          set(frames) | {"probe-empty", "probe-bytes"} | ({"markers"} if marked else set()) |
          ({"mixed"} if mixed else set()),
          "unexpected or missing frames")
    check([s for s in log if s.startswith("frame ")] == ["frame " + n for n in frames],
          "execution log sequence")
    previous = 2
    seen = set()
    scene = None
    results, inputs, steps = {}, {}, {}
    births = (output / "direct/births.tsv").read_bytes()
    for number, name in enumerate(frames, 1):
        folder = output / name
        record, = rows(folder / "frame.tsv", FRAME)
        data = {k: int(v) for k, v in record.items()}
        if scene is None:
            scene = data["scene"]
        check(data["publication"] == number and data["point"] > previous and scene == data["scene"]
              and scene > 0 and data["revision"] > 0, name + " sequence")
        check((folder / "births.tsv").read_bytes() == births, name + " changed creation keys")
        frame = Frame(output.name, scene, number, data["revision"], 1, data["execution"],
                      ("graphics", data["point"]))
        pos = log.index("frame " + name) + 1
        check(log[pos] == f"publication={number} revision={frame.revision} point={data['point']}",
              name + " execution receipt")
        if session:
            pos += 1
            check(log[pos] == f"scene={scene} execution={frame.execution} capacity={data['capacity']}",
                  name + " execution identity")
        previous = data["point"] + 1
        check(log[pos + 1] == f"sample point={previous}", name + " output sample")
        lease = (folder / "lease.rgba").read_bytes()
        if name in CASES:
            check(frame.execution > 0 and frame.execution not in seen, "repeated execution")
            seen.add(frame.execution)
            results[name], inputs[name] = inspect(folder, data, frame, alignment, command_file=marked)
        else:
            direct = name in ("direct", "direct-after")
            limit = LIMITS[OFF.index(name)] if name in OFF else (0 if direct else 12)
            check(data["capacity"] == limit and data["indirect"] == int(not direct) and
                  data["direct"] == (12 if direct else 0) and not frame.execution, "control path")
            check({p.name for p in folder.iterdir()} ==
                  {"worldToClip.bin", "lease.rgba", "frame.tsv", "births.tsv"}, "unexpected capture")
            target = RIGHT[OFF.index(name)] if name in OFF else "full"
            check(lease == (output / target / "color.rgba").read_bytes(), name + " control")
        if name in RIGHT + OFF + EDIT:
            steps[name] = (frame, session, (folder / "worldToClip.bin").read_bytes(),
                           data["capacity"], results.get(name), lease)
    for name in ("restored", "reenabled"):
        compare_runs(results["full"], results[name])
    if session:
        for names in (RIGHT, OFF):
            oracle.verify_right_sequence([steps[name] for name in names])
        original, edited, restored = (steps[n] for n in (RIGHT[0], *EDIT))
        check(len({steps[n][0].revision for n in RIGHT + OFF}) == 1 and
              original[0].revision < edited[0].revision < restored[0].revision, "edit revisions")
        check(original[-1] != edited[-1] and original[-1] == restored[-1], "material recovery")
        for name in EDIT:
            compare_runs(results[RIGHT[0]], results[name])
        print("Verified two right sweeps and same-generation color recovery", session)
    else:
        print("Legacy run: no right sweeps, process key or same-generation edit evidence")
    public = [s for s in log if s.startswith("public sequence=")]
    choices = ((0, 0, 0), (1, 12, 1), (1, 12, 0), (1, 0, 1), (1, 12, 1), (0, 0, 0))
    check(public == [f"public sequence={i} point={previous+i} mesh={m} capacity={c} diagnostics={d}"
                     for i, (m, c, d) in enumerate(choices, 1)], "public session sequence")
    if marked:
        last = verify_marked(output, log, alignment, public[-1], previous + len(public), scene,
                             seen, results["full"])
        if mixed:
            verify_mixed(output, log, alignment, last, scene, seen)
        else:
            print("Earlier capture: no mixed-section execution evidence")
    else:
        print("Earlier capture: no isolated marker or command inventory evidence")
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
    parser.add_argument("--require-markers", action="store_true", help="reject earlier captures")
    parser.add_argument("--require-mixed", action="store_true", help="require both mixed sequences")
    args = parser.parse_args()
    controls()
    if args.mode == "verify":
        verify(args.path, require_markers=args.require_markers, require_mixed=args.require_mixed)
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

    def confirm(phase, log):
        device_log(log, args.adapter)
        check(preflight(args.path)[3] == hashes, "program drift")
        if phase == "probes":
            probes_ok(args.output)

    run_checked([exe, "vulkan", programs, probes, args.output, args.adapter], env,
                args.output.with_name(args.output.name + ".validation.log"), confirm)
    check(preflight(args.path)[3] == hashes, "program drift")
    verify(args.output, require_mixed=True)


if __name__ == "__main__":
    main()
