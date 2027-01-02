"""Offline verification and explicit, single-adapter Vulkan or D3D12 mesh evidence runs."""

import argparse
import hashlib
import itertools
import json
import os
from pathlib import Path, PureWindowsPath
import re
import secrets
import struct
import subprocess

import check_visibility as oracle
from mesh_audit import (CASES, DYNAMIC_CASES, DYNAMIC_DIRECT, DYNAMIC_EDITS, DYNAMIC_OFF,
                        EDIT, FRAME, LIMITS, MARKER_CASES, MIXED_CASES, MIXED_GROUPS,
                        MIXED_OFF, OFF, ORIGINAL, RIGHT, TICKETS, audit, check, dynamic_order,
                        mixed_order, rows, stable_id, validation, view_size)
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


def anchored(path, expected):
    # Refuse both a different path and a redirected file under the intended root.
    check(path.is_absolute() and path == expected and path.resolve(strict=True) == expected,
          "foreign installation path " + str(path))


def program_roots(manifest):
    manifest = manifest.absolute()
    origin = manifest.with_name(manifest.name + ".origin")
    anchored(origin, origin)
    filename, program, root, config, multi = origin.read_text(encoding="utf-8").splitlines()
    tests = Path(root)
    anchored(manifest, Path(filename))
    anchored(manifest, tests / config / "mesh-inputs.txt")
    exe, *paths = map(Path, manifest.read_text(encoding="utf-8").splitlines())
    anchored(exe, Path(program))
    check(multi in ("0", "1") and len(paths) == 6, "deployment manifest")
    expected = []
    for base, target, namespace in ((tests.parent, "origo_render", "SceneShaders"),
                                    (tests, "render-scene-shaders", "SceneTestShaders")):
        expected += [base / "generated" / target / config / namespace,
                     base / (config if multi == "1" else "") / namespace,
                     base / "shader-digests" / target / config / namespace]
    for path, intended in zip(paths, expected):
        anchored(path, intended)
    return exe, paths


# ShaderContainerFormat.h serializes each key before the entry name and bytecode ranges.
ORSC_HEADER = struct.Struct("<4sIQQQ16xIII")
ORSC_ENTRY = struct.Struct("<IIQI12xIQQQ")
ORSC_STRIDES = {1: ORSC_ENTRY.size, 2: ORSC_ENTRY.size + 16}
VULKAN, D3D12 = 1, 2
PROFILE_BINDING = {VULKAN: 1, D3D12: 2}  # VulkanMutableV1 and D3d12DirectV1
VERTEX, FRAGMENT, COMPUTE, MESH = 1, 2, 3, 4


def program_identity(name, data, header, *, backend="vulkan"):
    """Match required bindless ShaderKeys. Full bytecode validation belongs to the loader."""
    check(len(data) >= ORSC_HEADER.size, "truncated program")
    magic, version, size, program, layout, count, slang, dxc = ORSC_HEADER.unpack_from(data)
    check(magic == b"ORSC" and version in ORSC_STRIDES and size == len(data), "program header")
    check(str(program) == stable_id("program:" + name), f"{name}: program identity")

    def generated(field, value):
        check(re.findall(rf"\bk{field}\s*=\s*(\d+)ull;", header) == [str(value)],
              f"{name}: generated {field}")

    generated("ProgramId", program)
    generated("LayoutSignature", layout)
    short = name.split("::")[-1]
    variants = ["default"]
    if short in ("ClearSceneTable", "ScatterSceneTable"):
        variants += ["Geometry", "Material", "MaterialMap"]
    if short in ("MeshVisibility", "MeshGroupMarkers", "ProbeMeshBytes"):
        stages = (MESH, FRAGMENT)
    elif short in ("Composite", "Geometry", "ResolveVisibility", "ProbeLinearColor"):
        stages = (VERTEX, FRAGMENT)
    else:
        stages = (COMPUTE,)
    variant_ids = []
    for variant in variants:
        key = int(stable_id("variant:" + name + "::" + variant))
        generated(("Default" if variant == "default" else variant) + "VariantId", key)
        variant_ids.append(key)

    # The scripted gate needs SPIR-V even before a D3D12 run. If DXIL is also packaged,
    # check that entire profile, including every table specialization.
    profiles = [VULKAN]
    if dxc or backend == "d3d12":
        profiles.append(D3D12)
    expected = sorted((profile, PROFILE_BINDING[profile], variant, stage)
                      for profile in profiles for variant in variant_ids for stage in stages)
    stride = ORSC_STRIDES[version]
    cursor = ORSC_HEADER.size + stride * count + slang + dxc
    end = size - (8 if version == 2 else 0)  # Version 2 has a trailing checksum.
    check(count == len(expected) and slang and cursor <= end and (dxc or D3D12 not in profiles)
          and (version == 2 or MESH not in stages), f"{name}: program directory size")
    for i, required in enumerate(expected):
        entry = ORSC_ENTRY.unpack_from(data, ORSC_HEADER.size + stride * i)
        check(entry[:4] == required, f"{name}: program directory entry {i} expected {required}")
        length, offset, code, byte_count = entry[4:]
        check(length and offset == cursor and code == ((offset + length + 3) & ~3)
              and byte_count and code + byte_count <= end
              and (required[0] != VULKAN or byte_count % 4 == 0), f"{name}: program range {i}")
        cursor = code + byte_count
    check(cursor == end, f"{name}: trailing program data")


def preflight(manifest, *, backend="vulkan"):
    exe, paths = program_roots(manifest)
    hashes = {exe.name: digest(exe.read_bytes())}
    for names, (built, deployed, digests) in zip((SCENE, PROBES), (paths[:3], paths[3:])):
        for name in names:
            filename = name + ".orsc"
            code, loaded = built / filename, deployed / filename
            stamp, header = digests / (name + ".sha256"), built / (name + ".h")
            for path in (code, loaded, stamp, header):
                anchored(path, path)
            data = code.read_bytes()
            hashes[deployed.name + "/" + filename] = validate_program(
                filename, data, loaded.read_bytes(), stamp.read_text(encoding="ascii").strip())
            program_identity(deployed.name + "::" + name, data, header.read_text(encoding="utf-8"),
                             backend=backend)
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


def provenance(directory, frame, capacity, draw, alignment, *, marked, command_file, mixed=False,
               dynamic=False):
    plan = audit(directory, frame, capacity, draw, alignment, marked=marked, command_file=command_file,
                 mixed=mixed, dynamic=dynamic)
    run = directory.parent.parent if marked else directory.parent
    if mixed or dynamic:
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
    if dynamic:
        expected_files.add("worldToView.bin")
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


def constant_alignment(section, strategy="VulkanMutableV1"):
    limits = re.findall("^" + strategy + r" .+ constantsBytes=(\d+) constantAlignment=(\d+)$",
                        section, re.MULTILINE)
    check(len(limits) == 1, "missing or ambiguous constant alignment")
    maximum, alignment = map(int, limits[0])
    view_size(alignment, maximum)
    return alignment


def d3d_validation(log, *, complete):
    """Require the actual debug queue reports. Device and DXGI finish at teardown."""
    check("CURRENT-VALIDATION-ENABLED" not in log, "mixed validation backends")
    checked = []
    for line in log.splitlines():
        if "ORIGO_D3D12_VALIDATION" not in line:
            continue
        # The RHI classifies only the documented optimized-clear mismatch as benign.
        if re.fullmatch(r"ORIGO_D3D12_VALIDATION device allowed warning 820 .+", line):
            continue
        report = re.fullmatch(r"ORIGO_D3D12_VALIDATION (probe|device|dxgi) checked [0-9]+", line)
        check(report, "D3D12 validation failure: " + line)
        checked.append(report[1])
    probes = checked.count("probe")
    check(probes > 0 and checked == ["probe"] * probes + (["device", "dxgi"] if complete else []),
          "missing or ambiguous D3D12 validation")
    first = log.partition("validation checkpoint device")[0]
    check(first.count("ORIGO_D3D12_VALIDATION probe checked ") == probes, "late D3D12 validation")
    if complete:
        check(log.rfind("sample point=") < log.index("ORIGO_D3D12_VALIDATION device checked "),
              "premature D3D12 teardown")


def device_log(log, adapter=None, *, backend=None, luid=None, complete=True):
    d3d = "D3d12DirectV1" in log
    check(not backend or backend == ("d3d12" if d3d else "vulkan"), "backend mismatch")
    if d3d:
        d3d_validation(log, complete=complete)
        section = log
        names = re.findall(r"^D3D12 adapter=(.+)$", section, re.MULTILINE)
        strategy = "D3d12DirectV1"
        check("VulkanMutableV1" not in log, "mixed device strategies")
    else:
        validation(log)
        # Legacy logs can contain a scripted prologue before the actual instance.
        section = log.split("CURRENT-VALIDATION-ENABLED", 1)[1]
        names = re.findall(r"^(.+) uuid=[0-9a-fA-F-]{36}$", section, re.MULTILINE)
        strategy = "VulkanMutableV1"
        check("ORIGO_D3D12_VALIDATION" not in log, "mixed validation backends")
    check(len(names) == 1 and (not adapter or names[0] == adapter), "missing adapter or wrong device")
    if d3d or luid:
        actual = re.findall(r"^luid=([a-f0-9]{16})$", section, re.MULTILINE)
        check(len(actual) == 1 and int(actual[0], 16) and (not luid or actual[0] == luid), "device LUID")
    check(strategy + " resources=256 samplers=8 " in section, "missing device strategy")
    return section, constant_alignment(section, strategy)


def mesh_limits(log):
    # Charge the same rounded vertex and index arrays as the scene mesh ABI.
    rows = re.findall(r"^local=(\d+),(\d+),(\d+) invocations=(\d+) vertices=(\d+) primitives=(\d+) "
                      r"output=(\d+) shared=(\d+) grid=(\d+),(\d+),(\d+) total=(\d+)$", log, re.MULTILINE)
    minimum = (16, 1, 1, 16, 48, 16, 64 * 32 + 32 * 12, 4, 12, 1, 1, 12)
    check(len(rows) == 1 and all(int(v) >= m for v, m in zip(rows[0], minimum)), "mesh limits")


def deployment(manifest, backend):
    exe, programs, probes, hashes = preflight(manifest, backend=backend)
    if backend == "d3d12":
        for name in ("D3D12Core.dll", "d3d12SDKLayers.dll"):
            runtime = exe.parent / "D3D12" / name
            anchored(runtime, runtime)
            data = runtime.read_bytes()
            check(data, "missing D3D12 runtime")
            hashes["D3D12/" + name] = digest(data)
    return exe, programs, probes, hashes


def actual_device(log, inputs, exe=None):
    """Match the request to the completed device checkpoint, never to its JSON header."""
    prefix, checkpoint, _ = log.partition("validation checkpoint device")
    check(checkpoint, "missing device checkpoint")
    backend = inputs["backend"]
    section, _ = device_log(prefix, inputs["adapter"], backend=backend, luid=inputs["luid"],
                            complete=False)
    mesh_limits(section)
    selected = re.findall(r"^selected luid=([a-f0-9]{16})$", section, re.MULTILINE)
    check(selected == ([inputs["luid"]] if inputs["luid"] else []), "selected adapter LUID")
    actual = dict(inputs)
    if inputs["windows"]:
        values = re.findall(r"^luid=([0-9a-f]{16})$", section, re.MULTILINE)
        check(len(values) == 1 and int(values[0], 16), "device LUID")
        actual["luid"] = values[0]
    if backend == "d3d12":
        check(inputs["windows"] and inputs["luid"] and not inputs["uuid"], "D3D12 adapter identity")
        runtime = re.findall(r"^D3D12 sdk=([1-9]\d*) loaded=([1-9]\d*) core=(.+)$", section, re.MULTILINE)
        check(len(runtime) == 1 and runtime[0][0] == runtime[0][1], "D3D12 SDK version")
        path = PureWindowsPath(runtime[0][2])
        expected = PureWindowsPath("D3D12/D3D12Core.dll")
        check(path.is_absolute() and PureWindowsPath(*path.parts[-2:]) == expected,
              "D3D12 runtime path")
        if exe:
            check(Path(path).is_file() and Path(path).samefile(exe.parent / "D3D12" / "D3D12Core.dll"),
                  "D3D12 deployment")
    else:
        actual["uuid"], = re.findall(r"^.+ uuid=([0-9a-fA-F-]{36})$", section, re.MULTILINE)
        check(not inputs["uuid"] or actual["uuid"] == inputs["uuid"], "device UUID")
    return actual


def run_identity(output, *, installation=None):
    lines = output.with_name(output.name + ".validation.log").read_text(
        encoding="utf-8", errors="replace").splitlines()
    headers = [line for line in lines if line.startswith("mesh inputs ")]
    check(len(lines) > 2 and len(headers) == 1 and headers[0] == lines[1], "missing or duplicate run inputs")
    inputs = json.loads(headers[0][len("mesh inputs "):])
    check(isinstance(inputs, dict) and set(inputs) ==
          {"backend", "adapter", "run", "windows", "hashes", "luid", "uuid"}
          and isinstance(inputs["windows"], bool) and isinstance(inputs["hashes"], dict),
          "run input fields")
    backend = inputs["backend"]
    check(backend in ("vulkan", "d3d12") and inputs["adapter"] and inputs["run"] == output.name,
          "run identity")
    names = {f"SceneShaders/{n}.orsc" for n in SCENE} | {f"SceneTestShaders/{n}.orsc" for n in PROBES}
    names.add("render-mesh-consumption.exe" if inputs["windows"] else "render-mesh-consumption")
    if backend == "d3d12":
        names.update(("D3D12/D3D12Core.dll", "D3D12/d3d12SDKLayers.dll"))
    check(set(inputs["hashes"]) == names and all(re.fullmatch("[a-f0-9]{64}", h)
          for h in inputs["hashes"].values()), "deployment inventory")
    # Do not allow the request header to supply device evidence.
    log = "\n".join(lines[2:])
    device_log(log, inputs["adapter"], backend=backend, luid=inputs["luid"])
    exe = None
    if installation is not None:
        exe, _, _, hashes = deployment(installation, backend)
        check(inputs["hashes"] == hashes, "capture installation mismatch")
    return actual_device(log, inputs, exe)


def run_checked(command, env, path, confirm, *, inputs=None):
    """Drain merged native output, preserve failed logs, and fail closed at each checkpoint."""
    phases = ["device", "probes"]
    with path.open("xb", buffering=0) as record:
        with subprocess.Popen(command, env=env, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                              stderr=subprocess.STDOUT) as child:
            record.write(f"mesh session {secrets.token_hex(16)} pid={child.pid}\n".encode())
            if inputs:
                record.write(("mesh inputs " + json.dumps(inputs, sort_keys=True) + "\n").encode())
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
            if inputs and inputs["backend"] == "d3d12":
                d3d_validation(log.decode(errors="replace"), complete=True)
            else:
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


def mixed_camera(folder, translation=0):
    expected = (1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, -1, translation, 0, 0.1, 2)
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


def mixed_bindings(captures, actor, grid, paints, projection, translation_x, *, override=False,
                   fallback=False):
    """Check every section and return the frustum result for the bound grid."""
    instances = captures["instances.bin"][2]
    instance = actor.slot * 96
    check(struct.unpack_from("<4I", instances, instance) ==
          (actor.generation, *grid, 1) and struct.unpack_from("<I", instances, instance+80) == (0,),
          "grid instance")
    transform = struct.unpack_from("<16f", instances, instance+16)
    shear = 2**-100 if fallback else 0
    check(transform == (1, 0, 0, 0, 0, 1, 0, 0, shear, 0, 1, 0, translation_x, 0, 0, 1),
          "grid transform")
    minimum, maximum = grid_geometry(captures, grid)
    for i, paint in enumerate((paints[0], paints[0 if override else 1], paints[0])):
        check(struct.unpack_from("<2I", captures["materialMaps.bin"][2], i*16) == paint,
              "grid material map")
    # All frozen boxes have plane maxima well outside the rounding margin. A nonzero
    # object coefficient below the trusted FP32 range bypasses even a clear rejection.
    outside = min(grid_plane_maxima(projection, transform, minimum, maximum)) < 0
    conservative = any(0 < abs(v) < 2**-96 for v in transform)
    check(conservative == fallback and (not fallback or outside), "fallback input")
    return conservative or not outside


def grid_geometry(captures, grid):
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
    check(generation == grid.generation and flags & 1 and base >= len(captures["geometries.bin"][2]) // layout.size * 32
          and base % 16 == size % 16 == 0
          and base + size <= len(storage), "grid block")
    block = storage[base:base+size]
    sections = struct.pack("<6I", 0, 1, 1, 33, 34, 2)
    order = list(range(108))
    if grid.slot == 1:
        order[:3], order[102:105] = order[102:105], order[:3]
    corners = struct.pack("<108I", *order)
    check(block[ranges:ranges+len(sections)] == sections, "grid sections")
    check(block[indices:indices+len(corners)] == corners, "grid indices")
    for triangle in range(36):
        y, x = divmod(triangle, 6)
        for lane, (dx, dy) in enumerate(((0, 0), (0, 6), (5, 0))):
            first = positions + (3 * triangle + lane) * 12
            point = ((8*x + dx - 24) / 16, (24 - 8*y - dy) / 16, 0)
            check(block[first:first+12] == struct.pack("<3f", *point), "grid positions")
    return minimum, maximum


def view_translation(case):
    if case in ("outside", "fallback", "rejected"):
        return 8
    return 0.25 if case == "moved" else 0


def diagnostics(data, publication, fallback):
    check(struct.unpack("<4I", data) ==
          (int(fallback), 0, publication & 0xffffffff, publication >> 32), "work diagnostics")


def inspect_mixed(folder, frame, alignment, marked, *, dynamic=False):
    case = folder.name
    capacity = (DYNAMIC_CASES if dynamic else MIXED_CASES)[case]
    enabled = case != "disabled"
    draw = bool(capacity and enabled)
    translation = view_translation(case)
    projection = mixed_camera(folder, translation)
    sources, captures = provenance(folder, frame, capacity, draw, alignment,
                                   marked=marked, command_file=True, mixed=True, dynamic=dynamic)
    actor, original, alternate = Handle(0, 1), Handle(0, 1), Handle(1, 1)
    swap = case in DYNAMIC_EDITS[:-1]
    grid = alternate if swap else original
    fallback = case == "fallback"
    override = case == "red"
    paints = Handle(0, 1), Handle(1, 1)
    geometries = {original: "mixed grid"}
    if dynamic:
        diagnostics(captures["diagnostics.bin"][2], frame.publication, fallback)
        geometries[alternate] = "alternate"
        if draw:
            # The other block must survive a rebind; a correct active slot alone is insufficient.
            grid_geometry(captures, original if swap else alternate)
    keys = CreationKeys({actor: "A"}, geometries, dict(zip(paints, ("red", "green"))))
    # Static clears capture no geometry table for Mesh draw or resolve. Append work still binds it.
    # Zero capacity requests three sections. Disabled instances return before reading geometry.
    passing = case == "zero"
    if draw:
        passing = mixed_bindings(captures, actor, grid, paints, projection,
                                 translation_x=8 if case == "empty" else 0,
                                 override=override, fallback=fallback)
    requested = 3 if passing else 0
    effective = min(requested, capacity)
    check(struct.unpack("<4I", captures["counts.bin"][2]) ==
          (int(enabled), int(passing), requested, 0), "mixed work counts")
    # Cumulative (group, triangle) counts after retaining each complete section.
    groups, triangles = ((0, 0), (1, 1), (4, 34), (5, 36))[effective]
    if draw:
        check(struct.unpack("<3I", captures["arguments.bin"][2]) == (groups, 1, 1),
              "mixed indirect groups")
    colors = (oracle.RED, CYAN if case == "cyan" else oracle.GREEN)
    if dynamic:
        references = oracle.dynamic_reference(actor, grid, paints, capacity=capacity, passing=passing,
                                              swapped=swap, shift_x=int(translation * SIDE / 4),
                                              override=override, colors=colors)
    else:
        references = oracle.mixed_reference(actor, grid, paints, capacity=capacity, passing=passing)
    palette = dict(zip(paints, colors))
    plan = dict(capacity=capacity, requested=requested, group_capacity=MIXED_GROUPS if draw else 0,
                references=references, keys=keys, material_colors=palette if draw else None)
    hits = verify_visibility(frame, sources, captures.__getitem__, extent=(SIDE, SIDE), **plan)
    seen = {h[3] for h in hits.values() if h is not None}
    visible = 0 if translation == 8 else triangles
    check(len(hits) == SIDE * SIDE and seen == set(range(visible)),
          "mixed triangle coverage")
    check(captures["color.rgba"][2] == (folder / "lease.rgba").read_bytes(), "mixed color handoff")
    members = ()
    if marked and draw:
        members = verify_group_markers(frame, sources, captures.__getitem__, **plan)
        check(len(members) == groups, "mixed marker count")
    print("dynamic" if dynamic else "mixed", "marked" if marked else "plain", case, frame,
          "R/E/Q", requested, effective, groups, "triangles", len(seen), "members", members)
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
    return pos, previous, scenes


PUBLIC = ("scene sequence revision point path direct triangles capacity culling mayTruncate indirect "
          "observed run operation graph submission contentRevision producer outputPoint "
          "source sourceVersion importRevision target targetVersion "
          "outputRun outputOperation outputGraph outputSubmission")
BINDING = ("scene sequence revision instance instanceGeneration section geometry geometryGeneration "
           "default defaultGeneration override overrideGeneration material materialGeneration "
           "mapSlot first count i0 i1 i2 enabled r g b a")


def public_binding(folder, frame, case, swapped, colors):
    # This is a CPU publication sample of one section. It cannot attest GPU table contents.
    row, = rows(folder / "binding.tsv", BINDING)
    middle = int(case not in ("full", "swap", "original"))
    override = case == "red"
    effective = 0 if override else middle
    first_index = 3 if middle else 102 if swapped else 0
    expected = (frame.scene, frame.publication, frame.revision, 0, 1, middle, int(swapped), 1,
                middle, 1, *(("0", "1") if override else ("-", "-")), effective, 1,
                middle, middle, 33 if middle else 1, first_index, first_index+1, first_index+2,
                1, *(byte // 255 for byte in colors[effective]))
    check(list(row.values()) == list(map(str, expected)), "public section binding")
    check(struct.unpack("<16f", (folder / "objectToWorld.bin").read_bytes()) ==
          (1, 0, 0, 0, 0, 1, 0, 0, 2**-100 if case == "fallback" else 0, 0, 1, 0, 0, 0, 0, 1),
          "public transform")


def verify_public(root, alignment, *, previous, scenes, log=None, scripted=False):
    """Verify actual receipts, observed graph commands and the separate output submission."""
    names = dynamic_order(False)
    check({p.name for p in root.iterdir()} == set(names), "public frame set")
    next_id = 1

    def key(scene, observed):
        # Each graph reserves an operation even with observation off. Recording and
        # submission issue the next two IDs only for observed graphs.
        nonlocal next_id
        operation = next_id
        next_id += 3 if observed else 1
        return (scene, operation, operation + 1, operation + 2) if observed else ("-",) * 4

    scene, revision, last_content = None, 5, 0
    transcript = []
    for number, name in enumerate(names, 1):
        folder = root / name
        case = DYNAMIC_OFF.get(name, name)
        direct, observed = name in DYNAMIC_DIRECT, name in DYNAMIC_CASES
        capacity = 3 if direct else DYNAMIC_CASES[case]
        if case in (*DYNAMIC_EDITS, "direct", "fallback", "rejected"):
            revision += 1
        files = {"receipt.tsv", "worldToView.bin"}
        if observed:
            files.update(("binding.tsv", "objectToWorld.bin", "graph.tsv", "sync.txt",
                          "bindings.tsv", "draws.tsv"))
        if not scripted:
            files.add("lease.rgba")
        check({p.name for p in folder.iterdir()} == files, "public observation scope")
        receipt, = rows(folder / "receipt.tsv", PUBLIC)
        if scene is None:
            scene = int(receipt["scene"])
            check(0 < scene < 2**64 and scene not in scenes, "public scene")
        point = previous + 1
        scene_key, output_key = key(scene, observed), key(scene, observed)
        content = int(receipt["contentRevision"])
        check(last_content < content < 2**64, "public color revision")
        mesh = ("-",) * 4 if direct else (capacity, 1, int(capacity < 3), int(bool(capacity)))
        expected = (scene, number, revision, point, "direct" if direct else "mesh",
                    3 if direct else 0, 36 if direct else 0, *mesh, int(observed), *scene_key,
                    content, point, point + 1, 1, 0, content, 0, 1, *output_key)
        check(list(receipt.values()) == list(map(str, expected)), f"public receipt {name}")
        transcript.append(f"session frame {name} " + "\t".join(receipt.values()))
        last_content, previous = content, point + 1
        shift = view_translation(name)
        check(struct.unpack("<16f", (folder / "worldToView.bin").read_bytes()) ==
              (1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, shift, 0, -2, 1), "public view")
        swapped = case in DYNAMIC_EDITS[:-1] or case == "warm"
        colors = (oracle.RED, CYAN if case == "cyan" else oracle.GREEN)
        if observed:
            frame = Frame(root.parent.name, scene, number, revision, 1, scene_key[2], ("graphics", point))
            public_binding(folder, frame, case, swapped, colors)
            audit(folder, frame, capacity, bool(capacity), alignment, dynamic=True, public=True)
        if not scripted:
            # Public output has no identity attachment. Compare its own pixels independently.
            refs = oracle.dynamic_reference(
                Handle(0, 1), Handle(int(swapped), 1), (Handle(0, 1), Handle(1, 1)),
                capacity=capacity, passing=case not in ("outside", "rejected"),
                swapped=swapped, shift_x=int(shift * 16), override=case == "red", colors=colors)
            image, = refs.values()
            check((folder / "lease.rgba").read_bytes() == b"".join(options[0][1] for options in image),
                  f"public output pixels {name}")
    if log is not None:
        check(log == transcript, "public submission transcript")


def verify_dynamic(output, log, alignment, last, seen, *, public):
    pos, previous, scenes = last
    labels, aligned = [], {}
    for marked in (False, True):
        root = output / "dynamic"
        if marked:
            root /= "markers"
        names = dynamic_order(marked)
        check({p.name for p in root.iterdir()} == set(names) | (set() if marked else {"markers"}),
              "dynamic frame set")
        scene = None
        revision = 5  # Two materials, two geometries, one instance bound to G1.
        for number, name in enumerate(names, 1):
            folder = root / name
            row, = rows(folder / "frame.tsv", FRAME)
            data = {k: int(v) for k, v in row.items()}
            if scene is None:
                scene = data["scene"]
                check(scene > 0 and scene not in scenes, "dynamic scene")
                scenes.add(scene)
            case = DYNAMIC_OFF.get(name, name)
            if case in (*DYNAMIC_EDITS, "direct", "fallback", "rejected"):
                revision += 1
            direct = name in DYNAMIC_DIRECT
            capacity = 0 if direct else DYNAMIC_CASES[case]
            execution = data["execution"]
            check(data == dict(scene=scene, publication=number, revision=revision, point=previous+1,
                               capacity=capacity, indirect=int(bool(capacity)), direct=3 if direct else 0,
                               execution=execution), "dynamic frame receipt")
            frame = Frame(output.name, scene, number, revision, 1, execution, ("graphics", previous+1))
            labels.append(("dynamic marker frame " if marked else "dynamic frame ") + name)
            check(log[pos:pos+4] == [labels[-1],
                  f"publication={number} revision={revision} point={previous+1}",
                  f"scene={scene} execution={execution} capacity={capacity}", f"sample point={previous+2}"],
                  "dynamic execution sequence")
            pos += 4
            previous += 2
            check((folder / "births.tsv").read_text().splitlines() ==
                  ["red\t0\t1", "green\t1\t1", "grid\t0\t1", "alternate\t1\t1", "A\t0\t1"],
                  "dynamic creation keys")
            # Direct has no work constants. Save and verify its actual request separately.
            check(struct.unpack("<16f", (folder / "worldToView.bin").read_bytes()) ==
                  (1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, view_translation(name), 0, -2, 1),
                  "dynamic view request")
            if direct or name in DYNAMIC_OFF:
                if not direct:
                    mixed_camera(folder)
                target = "full" if direct else case
                check(not execution and {p.name for p in folder.iterdir()} ==
                      {"frame.tsv", "lease.rgba", "births.tsv", "worldToClip.bin", "worldToView.bin"}
                      and (folder / "lease.rgba").read_bytes() == (root / target / "color.rgba").read_bytes(),
                      "dynamic Direct or observation-off control")
                continue
            check(execution > 0 and execution not in seen, "dynamic graph execution")
            seen.add(execution)
            hits, members = inspect_mixed(folder, frame, alignment, marked, dynamic=True)
            if marked:
                compare_runs(aligned[False, name][0], hits)
            aligned[marked, name] = hits, members, (folder / "lease.rgba").read_bytes()
        for key in ("restored", "repeat", "original", "centered", "home"):
            compare_runs(aligned[marked, "full"][0], aligned[marked, key][0])
        for key in ("default", "cyan", "green"):
            compare_runs(aligned[marked, "swap"][0], aligned[marked, key][0])
        full, swap = (aligned[marked, key] for key in ("full", "swap"))
        changes = [(hit[3], swap[0][xy][3]) for xy, hit in full[0].items()
                   if hit and swap[0][xy] and hit[3] != swap[0][xy][3]]
        # Each grid triangle covers 5 + 4 + 3 + 2 + 1 pixel centers.
        check(full[2] == swap[2] and sorted(changes) == [(0, 34)] * 15 + [(34, 0)] * 15,
              "dynamic same-color swap")
    check([s for s in log if s.startswith("dynamic ")] == labels, "dynamic log order")
    if public:
        labels = [s for s in log if s.startswith("session frame ")]
        check(log[pos:pos+len(labels)] == labels, "public log order")
        verify_public(output / "public-dynamic", alignment, previous=previous, scenes=scenes, log=labels)
    return aligned


def verify(output, *, require_markers=False, require_mixed=False, require_dynamic=False,
           require_public=False):
    session, log, alignment = run_log(output)
    probes_ok(output)
    frames = ORIGINAL + (RIGHT + OFF + EDIT if session else ())
    public = (require_public or (output / "public-dynamic").exists() or
              any(s.startswith("session frame ") for s in log))
    dynamic = (public or require_dynamic or (output / "dynamic").exists() or
               any(s.startswith("dynamic ") for s in log))
    aligned = {}
    if dynamic:
        check(session, "dynamic run needs process session")
        run_identity(output)
    mixed = dynamic or require_mixed or (output / "mixed").exists() or any(s.startswith("mixed ") for s in log)
    marked = (mixed or require_markers or (output / "markers").exists() or
              any(line.startswith("marker frame ") for line in log) or
              any((output / n / "draws.tsv").exists() for n in frames))
    check(not marked or session, "markers need a process session")
    check({p.name for p in output.iterdir() if p.is_dir()} ==
          set(frames) | {"probe-empty", "probe-bytes"} | ({"markers"} if marked else set()) |
          ({"mixed"} if mixed else set()) | ({"dynamic"} if dynamic else set()) |
          ({"public-dynamic"} if public else set()),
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
    smoke = [s for s in log if s.startswith("public sequence=")]
    choices = ((0, 0, 0), (1, 12, 1), (1, 12, 0), (1, 0, 1), (1, 12, 1), (0, 0, 0))
    check(smoke == [f"public sequence={i} point={previous+i} mesh={m} capacity={c} diagnostics={d}"
                     for i, (m, c, d) in enumerate(choices, 1)], "public session sequence")
    if marked:
        last = verify_marked(output, log, alignment, smoke[-1], previous + len(smoke), scene,
                             seen, results["full"])
        if mixed:
            end = verify_mixed(output, log, alignment, last, scene, seen)
            if dynamic:
                aligned = verify_dynamic(output, log, alignment, end, seen, public=public)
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
    return aligned


def match_capture(actual, frame, source):
    check(actual[0] == frame, "foreign submission")
    check(actual[1] == source and len(actual[2]) == source.size, "source or size")


def compare_backends(first, second, *, public=False):
    public = public or any((p / "public-dynamic").exists() for p in (first, second))
    left, right = (verify(out, require_dynamic=True, require_public=public) for out in (first, second))
    x, y = map(run_identity, (first, second))
    check(first.name != second.name and x["backend"] != y["backend"] and x["adapter"] == y["adapter"] and
          x["luid"] and x["luid"] == y["luid"] and run_log(first)[0] != run_log(second)[0],
          "expected independent backends on the same adapter")
    common = lambda info: {k: v for k, v in info["hashes"].items() if not k.startswith("D3D12/")}
    check(common(x) == common(y), "different executable or programs")
    check(left and left.keys() == right.keys(), "dynamic frame coverage")
    for key, (hits, members, color) in left.items():
        other_hits, other_members, other_color = right[key]
        compare_runs(hits, other_hits)
        compare_group_members(members, other_members)
        check(color == other_color, f"dynamic cross-backend color {key}")
    if public:
        for name in dynamic_order(False):
            path = Path("public-dynamic") / name / "lease.rgba"
            check((first / path).read_bytes() == (second / path).read_bytes(), f"public colors {name}")
        print("Matched dual-backend public frames", len(dynamic_order(False)))
    print("Matched dual-backend dynamic frames", len(left))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("mode", choices=("check", "run", "verify"))
    parser.add_argument("path", type=Path, help="generated mesh-inputs.txt or existing output for verify")
    parser.add_argument("--adapter")
    parser.add_argument("--output", type=Path)
    parser.add_argument("--require-markers", action="store_true", help="reject earlier captures")
    parser.add_argument("--require-mixed", action="store_true", help="require both mixed sequences")
    parser.add_argument("--require-dynamic", action="store_true", help="require both dynamic sequences")
    parser.add_argument("--require-public", action="store_true", help="require public session output")
    parser.add_argument("--installation", type=Path, help="match captures to this build's mesh-inputs.txt")
    parser.add_argument("--compare", type=Path, help="verify two dynamic captures on different backends")
    parser.add_argument("--backend", choices=("vulkan", "d3d12"))
    parser.add_argument("--luid", help="Windows adapter LUID in RHI byte order")
    parser.add_argument("--uuid", help="Vulkan device UUID")
    args = parser.parse_args()
    controls()
    if args.mode == "verify":
        if args.installation:
            for path in (args.path, args.compare):
                if path:
                    run_identity(path, installation=args.installation)
        if args.compare:
            compare_backends(args.path, args.compare, public=args.require_public)
        else:
            verify(args.path, require_markers=args.require_markers, require_mixed=args.require_mixed,
                   require_dynamic=args.require_dynamic, require_public=args.require_public)
        if args.backend or args.luid or args.adapter or args.uuid:
            inputs = run_identity(args.path)
            for key in ("backend", "luid", "adapter", "uuid"):
                check(not getattr(args, key) or inputs[key] == getattr(args, key), "unexpected " + key)
        return
    check(not args.compare and not args.installation, "comparison requires verify")
    backend = args.backend or "vulkan"
    exe, programs, probes, hashes = deployment(args.path, backend)
    print(json.dumps(hashes, indent=2), flush=True)
    if args.mode == "check":
        return
    check(args.adapter and args.output and not args.output.exists(), "exact adapter and fresh output required")
    if backend == "d3d12":
        check(not args.uuid and args.luid and re.fullmatch("[0-9a-f]{16}", args.luid), "D3D12 requires exact LUID")
    subprocess.run([exe, "scripted", programs, probes], check=True)
    if backend == "d3d12":
        env = dict(os.environ, ORIGO_D3D12_DEBUG_LAYER="1")
    else:
        env = dict(os.environ, VK_LOADER_LAYERS_ENABLE="VK_LAYER_KHRONOS_validation",
                   VK_KHRONOS_VALIDATION_VALIDATE_SYNC="true",
                   VK_KHRONOS_VALIDATION_REPORT_FLAGS="info,warn,perf,error",
                   VK_KHRONOS_VALIDATION_DEBUG_ACTION="VK_DBG_LAYER_ACTION_LOG_MSG")

    def confirm(phase, log):
        device_log(log, args.adapter, backend=backend, luid=args.luid, complete=False)
        actual_device(log, inputs, exe)
        check(deployment(args.path, backend)[3] == hashes, "program drift")
        if phase == "probes":
            probes_ok(args.output)

    inputs = dict(backend=backend, adapter=args.adapter, luid=args.luid, uuid=args.uuid, hashes=hashes,
                  run=args.output.name, windows=os.name == "nt")
    command = [exe, backend, programs, probes, args.output, args.adapter]
    if args.luid:
        command.append(args.luid)
    run_checked(command, env,
                args.output.with_name(args.output.name + ".validation.log"), confirm, inputs=inputs)
    check(deployment(args.path, backend)[3] == hashes, "program drift")
    verify(args.output, require_public=True)


if __name__ == "__main__":
    main()
