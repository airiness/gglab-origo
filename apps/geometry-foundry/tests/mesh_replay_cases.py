"""Exercise the deployed shaders and production host on a scripted RHI. No GPU execution."""

from copy import deepcopy
import json
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from mesh_replay import MAPS, RUNS, check, prepare, run, verify as verify_run, workload
from visibility_cases import ALL, CUBES, make_work, raster, scene_views
from visibility_reference import BLUE
from check_pressure import execution, floats, positions, schedule, transform


def words(*values):
    return struct.pack(f"<{len(values)}I", *values)


def checks(case, items):
    result = bytearray()
    for slot, face, generation, _ in items:
        if not generation:
            result += bytes(96)
            continue
        start = 4*face
        local = (*positions(1)[start], 0x3f800000)
        m, v = floats(transform(slot, case)), floats(local)
        world = [sum(m[4*c+r]*v[c] for c in range(4)) for r in range(4)]
        result += words(slot, 1, face, 6*slot+face, 0, 1, int(slot == 1 and face == 1), 1,
                        2*face, 2, start, start+1, start+2, 1, 0, 0, *local)
        result += struct.pack("<4f", *world)
    return result


def script(folder, row):
    # Match resource creation order, independent of completion and mapping order.
    name, scene, mode, experiment = row
    case = workload(scene)
    capacity = MAPS if experiment is None else experiment
    order = list(reversed(case.passing_slots)) if name == "cut" else list(case.passing_slots)
    work = make_work(CUBES if scene else (), order, capacity, reverse=True)
    chunks = []
    if mode == "capture":
        chunks.append(b"".join(words(slot, face, 1, 1) if slot in order else bytes(16)
                               for slot in range(2) for face in range(6)))
        if capacity:
            chunks.append(b"".join(words(*item) for item in work["items"]))
    if mode != "plain":
        chunks.extend([words(case.tested, len(order), case.demand, 0), words(*work["bucket"]),
                       words(0, 0, 1, 0)])
        if mode == "capture" and capacity:
            chunks.append(checks(case, work["items"]))
    chunks.append(raster(scene_views(scene)[0], work)[1] if scene else BLUE*len(ALL))
    folder.mkdir()
    for i, chunk in enumerate(chunks):
        (folder / str(i)).write_bytes(chunk)


def controls(root):
    clipped = root / "right-plain-cut"
    row = next(row for row in RUNS if row[0] == clipped.name)
    damaged = root / "damaged"
    shutil.copytree(clipped, damaged)
    shutil.copyfile(root / "right-full/color.rgba", damaged / "color.rgba")
    try:
        verify_run(damaged, row, None)
    except ValueError as error:
        check("pixel 40,32" in str(error), "wrong pixel rejection")
    else:
        raise AssertionError("accepted complete image for short prefix")
    verify_run(clipped, row, None)

    data = json.loads((root / "full/replay.json").read_bytes())
    good, = data["publications"]
    case = workload("both")

    def verify(pub, *, legacy=False):
        list(schedule(dict(data, publications=[pub]), "capture", MAPS, None, case,
                      mesh=dict(experimentalCapacity=None), legacy_projection=legacy))

    def corrupt(label, change, field):
        bad = deepcopy(good)
        change(bad)
        try:
            verify(bad)
        except (KeyError, ValueError) as error:
            check(field in str(error), f"{label} rejected elsewhere: {error}")
        else:
            raise AssertionError("accepted "+label)
        verify(good)

    def draw(pub):
        return next(p for p in pub["execution"]["passes"] if p["name"] == "Mesh visibility")

    for key, value in (("kind", "dispatch"), ("producer", 0), ("access", 0),
                       ("offsetBytes", 4), ("sizeBytes", 16), ("version", 0),
                       ("resource", 0), ("groups", [12, 1, 1])):
        corrupt(key, lambda p: draw(p)["commands"][0].update({key: value}), "Mesh visibility")
    corrupt("missing draw", lambda p: draw(p)["commands"].clear(), "Mesh visibility")
    corrupt("extra draw", lambda p: draw(p)["commands"].append({}), "Mesh visibility")
    corrupt("version", lambda p: p["execution"].update(schemaVersion=3), "schemaVersion")
    corrupt("absent version", lambda p: p["execution"].pop("schemaVersion"), "execution")
    corrupt("wrong receipt", lambda p: p["mesh"].update(indirectDraws=0), "indirectDraws")
    corrupt("direct", lambda p: p.update(draws=1), "draws")
    other, = json.loads((root / "restore/replay.json").read_bytes())["publications"]
    corrupt("wrong run", lambda p: p.update(execution=other["execution"]), "execution origin")

    def graph(pub):
        return pub["execution"]["meshResources"]

    def arguments(pub):
        return graph(pub)["buffers"]["Mesh arguments"]

    def writer(pub):
        return next(p["arguments"] for p in pub["execution"]["passes"]
                    if p["name"] == "Finalize mesh draw")

    def renumber(pub, slot):
        writer(pub)[0] = draw(pub)["commands"][0]["resource"] = slot

    names = graph(good)["names"]
    header = names.index("Mesh draw header")
    indirect = names.index("Mesh arguments")

    def wrong_writer(pub):
        writer(pub)[0] = header

    corrupt("header as writer", wrong_writer, "Mesh visibility")
    corrupt("header as draw", lambda p: draw(p)["commands"][0].update(resource=header),
            "Mesh visibility")
    for slot in (header, len(names), 2**32-1):
        corrupt("both commands", lambda p: renumber(p, slot), "graph argument identity")
    for slot in (-1, True, 2**32):
        corrupt("invalid slot", lambda p: renumber(p, slot), "argument resource")
    corrupt("missing evidence", lambda p: p["execution"].pop("meshResources"), "execution fields")
    corrupt("other graph", lambda p: p["execution"].update(meshResources=graph(other)),
            "Mesh graph resources.origin")
    corrupt("wrong graph point", lambda p: graph(p).update(point=0), "Mesh graph resources.point")
    corrupt("missing table", lambda p: graph(p).pop("names"), "graph resource names")
    corrupt("duplicate slot", lambda p: graph(p)["names"].append("Mesh arguments"),
            "Mesh arguments count")
    corrupt("missing header", lambda p: graph(p)["names"].remove("Mesh draw header"),
            "Mesh draw header count")
    corrupt("missing buffer", lambda p: graph(p)["buffers"].pop("Mesh arguments"),
            "Mesh graph resources.buffers")
    corrupt("header as indirect", lambda p: graph(p)["buffers"]["Mesh draw header"].update(
        usage="uav-indirect"), "Mesh draw header.usage")
    for key, value in (("resource", header), ("version", 0), ("producer", draw(good)["index"]),
                       ("sizeBytes", 16), ("range", [4, 12]), ("range", [0, 11]),
                       ("range", [0, 13]), ("usage", "uav-srv"), ("reads", [])):
        corrupt(key, lambda p: arguments(p).update({key: value}), "Mesh arguments."+key)
    for key, value in (("pass", arguments(good)["producer"]), ("usage", "mesh-srv"),
                       ("access", 0)):
        corrupt(key, lambda p: arguments(p)["reads"][0].update({key: value}), "reads[0]."+key)
    # The same graph with the slots permuted consistently must remain valid.
    moved = deepcopy(good)
    table = graph(moved)["names"]
    table[header], table[indirect] = table[indirect], table[header]
    graph(moved)["buffers"]["Mesh draw header"]["resource"] = indirect
    arguments(moved)["resource"] = header
    renumber(moved, header)
    verify(moved)

    def downgrade(pub):
        pub["execution"].pop("meshResources")
        pub["execution"]["schemaVersion"] = 1

    corrupt("downgrade", downgrade, "schemaVersion")
    legacy = deepcopy(good)
    downgrade(legacy)
    verify(legacy, legacy=True)
    bad = deepcopy(data)
    bad["mesh"]["schemaVersion"] = True
    try:
        list(schedule(bad, "capture", MAPS, None, case, mesh=dict(experimentalCapacity=None)))
    except ValueError as error:
        check("schemaVersion" in str(error), "wrong request rejection")
    else:
        raise AssertionError("accepted unknown request version")
    verify(good)
    old, = json.loads((root / "direct/replay.json").read_bytes())["publications"]
    old["execution"]["schemaVersion"] = 2
    try:
        execution(old, True, MAPS, False, case)
    except ValueError as error:
        check("execution" in str(error), "legacy rejected elsewhere")
    else:
        raise AssertionError("accepted unknown legacy extension")
    del old["execution"]["schemaVersion"]
    execution(old, True, MAPS, False, case)


def clear_controls(root, report):
    # All three images are clear. Only the dynamically culled case has an indirect source.
    for name, scene, mode, experiment in RUNS:
        if name not in ("vacant", "zero", "culled"):
            continue
        case = report["cases"][name]
        draw = name == "culled"
        check(case["argumentEvidence"] == ("graph-checked" if draw else "no-draw-checked") and
              case["expectedGroups"] == (0 if draw else None) and case["actualGroups"] is None,
              name+" indirect evidence")
        data = json.loads((root / name / "replay.json").read_bytes())
        good, = data["publications"]
        bad = deepcopy(good)
        names = bad["execution"]["meshResources"]["names"]
        if draw:
            names.remove("Mesh arguments")
        else:
            names.append("Mesh arguments")

        def verify(pub):
            list(schedule(dict(data, publications=[pub]), mode,
                          MAPS if experiment is None else experiment, None, workload(scene),
                          mesh=dict(experimentalCapacity=experiment)))

        try:
            verify(bad)
        except ValueError as error:
            check("Mesh arguments count" in str(error), name+" rejected elsewhere")
        else:
            raise AssertionError("accepted inconsistent clear resources for "+name)
        verify(good)


def exercise(record, shaders, reader, root):
    prepare(root)
    inputs = root / "inputs"
    inputs.mkdir()
    plans = json.loads((root / "runs.json").read_bytes())

    def invoke(plan, source, destination, options, failure=None):
        result = subprocess.run([record, source, inputs / plan["name"], plan["plan"],
                                 root / plan["recipe"], root / destination, *options],
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        message = result.stdout.decode(errors="replace")
        if failure:
            check(result.returncode and failure in message and not (root / destination).exists(),
                  f"expected {failure}: {message}")
        else:
            check(result.returncode == 0, f"{destination}: {message}")
        (root / (destination+".log")).write_bytes(result.stdout)

    for row, plan in zip(RUNS, plans):
        script(inputs / plan["name"], row)
        invoke(plan, shaders, plan["name"], plan["options"])
    copies = root / "decoded"
    report = run(root, reader, "scripted TestDevice readbacks from inputs/", copies)
    clear_controls(root, report)
    # Compare to bytes supplied to the backend, including the entire cleared tail.
    for name, _, mode, capacity in RUNS:
        files = copies / name
        if mode == "plain" or name == "direct":
            check(not files.exists(), "spurious Work copy")
            continue
        bucket = 1 if mode == "statistics" else 2 if capacity == 0 else 3
        check((files / "bucket.bin").read_bytes() == (inputs / name / str(bucket)).read_bytes(),
              name+" decoded bucket")
        if mode == "capture":
            expected = b"" if capacity == 0 else (inputs / name / "1").read_bytes()
            check((files / "items.bin").read_bytes() == expected, name+" decoded items")
        else:
            check(not (files / "items.bin").exists(), "statistics list")
    (root / "checked.json").write_text(json.dumps(report, indent=2), encoding="ascii")
    controls(root)
    plain = plans[1]
    for i, options in enumerate((["plain", "--mesh", "13"], ["plain", "--mesh", "-1"],
                                 ["capture", "--mesh", "1", "2"])):
        invoke(plain, shaders, f"bad-options-{i}", options, ("capacity", "integer", "Expected")[i])
    copied = root / "shaders"
    shutil.copytree(shaders, copied)
    file = copied / "MeshVisibility.orsc"
    original = file.read_bytes()
    file.write_bytes((copied / "ResolveVisibility.orsc").read_bytes())
    invoke(plain, copied, "mismatch", plain["options"], "Unexpected bytes")
    file.unlink()
    invoke(plain, copied, "missing", plain["options"], "Missing")
    invoke(plans[0], copied, "direct-no-mesh", plans[0]["options"])
    file.write_bytes(original)
    compact = copied / "AppendWork.orsc"
    compact.unlink()
    invoke(plain, copied, "missing-compact", plain["options"], "Missing")
    shutil.copyfile(shaders / compact.name, compact)
    (copied / "ConsumeWork.orsc").unlink()
    invoke(plain, copied, "recovered", plain["options"])
    invoke(plans[2], copied, "missing-detail", plans[2]["options"], "Missing")
    shutil.copyfile(shaders / "ConsumeWork.orsc", copied / "ConsumeWork.orsc")
    invoke(plans[2], copied, "detail-recovered", plans[2]["options"])
    print("Scripted replay, command projection, damage and recovery passed. No shaders executed.")


if __name__ == "__main__":
    if len(sys.argv) == 5:
        exercise(*map(Path, sys.argv[1:]))
    else:
        with tempfile.TemporaryDirectory() as tmp:
            exercise(*map(Path, sys.argv[1:]), Path(tmp) / "runs")
