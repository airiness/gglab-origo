"""Exercise the offline Mesh fixture reader with CPU samples or relocated files."""

import argparse
import hashlib
import json
from pathlib import Path
import struct
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from mesh_consumption import Sample, inputs, read_sample, verify
from visibility_cases import (MAPS, REJECTED, damage, expand, make_work, pixel, raster, reject,
                              sample)
from visibility_reference import check, encode, expect


def simulate(case, *, order=None, reverse=False):
    triangles, passing, _, _ = case.view
    if case.prefix is not None and order is None:
        demand = sum(len(case.sizes[slot]) for slot in passing)
        work = expand(case.sizes, case.prefix, demand, case.capacity, reverse)
    else:
        work = make_work(case.sizes, passing if order is None else order, case.capacity, reverse)
    visibility, color = raster(triangles, work)
    records = work.pop("commands")
    count = work.pop("count")
    header = struct.pack("<IIQ", count, 0, case.sequence) if records else b""
    arguments = b"".join(struct.pack("<3I", *dims) for dims in records)
    name = case.name
    reads, draws = {}, []
    if records:
        # These symbolic names are local to this test, including when the
        # list came from an earlier Direct run with no indirect resources.
        versions = {key: f"{name}/{key}" for key in ("items", "bucket", "view", "geometry")}
        reads["expand"] = versions
        reads["finalize"] = dict(view=versions["view"], counts=f"{name}/counts",
                                 bucket=versions["bucket"], counter=f"{name}/counter")
        reads["mesh"] = dict(versions, groups=f"{name}/groups", header=f"{name}/header")
        reads["resolve"] = dict(reads["mesh"], visibility=f"{name}/visibility",
                                mapping=f"{name}/mapping", materials=f"{name}/materials")
        draws.append(dict(kind="DrawMeshIndirect", source=f"{name}/gpu-arguments",
                          offsetBytes=0, sizeBytes=len(arguments), countBuffer=None))
    mesh = dict(capacity=case.capacity, frustumCulling=True, indirectDraws=len(draws),
                mayTruncate=case.capacity < MAPS and bool(case.sizes))
    receipt = dict(sequence=case.sequence, raster=dict(draws=0, triangles=0), mesh=mesh)
    record = dict(schema="foundry-mesh-fixture-1", case=name, direct=case.direct, receipt=receipt,
                  work=work, reads=reads, draws=draws)
    return Sample(record, header, arguments, visibility, color)


def serialize(value):
    record = value.record.copy()
    work = record.pop("work")
    files = {"record.json": (json.dumps(record, indent=2)+"\n").encode(),
             "bucket.bin": struct.pack("<4I", *work["bucket"]),
             "header.bin": value.header, "arguments.bin": value.arguments,
             "visibility.rgba": value.visibility, "color.rgba": value.color}
    for name in ("items", "groups"):
        files[name+".bin"] = b"".join(struct.pack("<4I", *item) for item in work[name])
    return files


def controls(cases, samples):
    def broken(name, label, field, change):
        damage(label, field, samples[name], lambda s: change(s.record),
               lambda s: verify(cases[name], s))

    def swapped(name, label, field, **parts):
        good = samples[name]
        reject(label, field, lambda: verify(cases[name], good._replace(**parts)),
               lambda: verify(cases[name], good))

    # Keep values and statistics unchanged. Only one consumer reads the wrong version.
    left, right = samples["left"], samples["right"]
    expect(left.arguments, right.arguments, "equal work counts")
    files = serialize(right)
    duplicate = files["record.json"].replace(b'"source":', b'"source": "cpu", "source":')
    longer = files["groups.bin"] + struct.pack("<4I", 0, 0, 0, 0)
    for file, raw, field in (("record.json", duplicate, "duplicate fixture field"),
                             ("bucket.bin", b"", "missing bucket"),
                             ("items.bin", files["items.bin"][:-1], "items.bin stride"),
                             ("groups.bin", longer, "groups.bin capacity")):
        bad = {**files, file: raw}
        reject("damaged "+file, field, lambda: read_sample(bad.__getitem__),
               lambda: verify(cases["right"], read_sample(files.__getitem__)))

    for stage, role in (("expand", "items"), ("finalize", "counter"), ("finalize", "counts"),
                        ("mesh", "items"), ("mesh", "bucket"),
                        ("mesh", "groups"), ("mesh", "view"), ("mesh", "geometry"),
                        ("resolve", "header"), ("resolve", "groups"), ("resolve", "items"),
                        ("resolve", "visibility"), ("resolve", "mapping"),
                        ("resolve", "materials")):
        field = f"reads.{stage}.{role}"
        old = left.record["reads"][stage][role]
        broken("right", "old "+field, field, lambda r: r["reads"][stage].update({role: old}))
    broken("right", "old A list", "empty block", lambda r: r["work"].update(
           items=left.record["work"]["items"]))
    swapped("right", "old A color", "pixel", color=left.color)
    swapped("right", "old A visibility", "identity", visibility=left.visibility)
    for source in ("left/gpu-arguments", "right/bucket", "right/header", "requested", "cpu",
                   "readback"):
        broken("right", "arguments from "+source, "draws[0].source",
               lambda r: r["draws"][0].update(source=source))
    for key, value in (("kind", "Dispatch"), ("offsetBytes", 4), ("sizeBytes", 16),
                       ("countBuffer", "right/bucket")):
        broken("right", "invalid "+key, "draws[0]."+key,
               lambda r: r["draws"][0].update({key: value}))
    broken("right", "two commands", "draws length", lambda r: r["draws"].append(r["draws"][0]))
    broken("right", "direct fallback", "receipt.mesh", lambda r: r["receipt"].update(mesh=None))
    broken("right", "direct fill", "receipt.raster.draws",
           lambda r: r["receipt"]["raster"].update(draws=1))
    for key, value in (("frustumCulling", False), ("mayTruncate", False), ("indirectDraws", 0)):
        broken("right", "wrong "+key, "receipt.mesh."+key,
               lambda r: r["receipt"]["mesh"].update({key: value}))
    swapped("right", "old header", "header sequence", header=left.header)
    for word, index in (("low", 2), ("high", 3)):
        header = bytearray(right.header)
        header[index*4] ^= 1
        swapped("right", "wrong "+word, "header sequence", header=bytes(header))
    faulty = struct.pack("<IIQ", 0, 1, cases["right"].sequence)
    swapped("right", "error with live arguments", "unsafe error arguments", header=faulty)
    swapped("right", "masked error", "header errorFlags", header=faulty,
            arguments=samples["empty"].arguments)
    if cases["right"].direct:
        for key in ("run", "graph", "publication"):
            broken("right", "wrong Direct "+key, "Direct input."+key,
                   lambda r: r["direct"].update({key: 0 if key == "run" else []}))

    for name in ("zero", "vacant"):
        broken(name, name+" draw", "static draws", lambda r: r.update(draws=right.record["draws"]))
        swapped(name, name+" stale arguments", "argument bytes", arguments=right.arguments)
    broken("empty", "missing zero draw", "draws length", lambda r: r.update(draws=[]))
    swapped("empty", "stale nonzero count", "commands", arguments=right.arguments)
    swapped("empty", "stale pixels", "pixel", color=right.color)
    swapped("empty", "stale codes", "group outside", visibility=right.visibility)
    swapped("cut", "short record", "argument bytes", arguments=samples["cut"].arguments[:-1])
    swapped("cut", "old full arguments", "commands", arguments=samples["full"].arguments)
    swapped("restore", "old cut arguments", "commands", arguments=samples["cut"].arguments)
    swapped("cut", "incomplete expansion", "group count",
            header=struct.pack("<IIQ", 7, 0, cases["cut"].sequence))
    broken("cut", "dirty tail", "group tail",
           lambda r: r["work"]["groups"][-1].__setitem__(0, 1))
    broken("cut", "wrong generation", "list[0]",
           lambda r: r["work"]["items"][0].__setitem__(2, 2))

    # The same input permits both 6+2 reservations. An archived prefix pins one of them.
    cut = cases["cut"]
    free = cut._replace(direct=None, prefix=None)
    first, second = (simulate(free, order=slots) for slots in ([0, 1], [1, 0]))
    a, b = verify(free, first), verify(free, second)
    check(a["color"] != b["color"], "different reservations")
    if cut.prefix is not None:
        other = simulate(cut, order=[1, 0] if cut.prefix[0][0] == 0 else [0, 1])
        reject("replaced Direct order", "Direct compute prefix", lambda: verify(cut, other),
               lambda: verify(cut, samples["cut"]))
    flipped = simulate(free, order=[0, 1], reverse=True)
    expect(verify(free, flipped)["hits"], a["hits"], "reordered identities")
    check(sample(first.visibility, 45) == bytes.fromhex("81030000") and
          sample(flipped.visibility, 45) == bytes.fromhex("01000000"), "reordered B1 codes")
    reject("stale group order", "identity",
           lambda: verify(free, first._replace(visibility=flipped.visibility)),
           lambda: verify(free, first))

    clipped, restored = samples["right-cut"], samples["right-restore"]
    swapped("right-cut", "full as limited", "pixel 40,32", color=restored.color)
    swapped("right-restore", "limited as full", "pixel 40,32", color=clipped.color)
    at = 4*pixel(38)
    previous = sample(clipped.visibility, 38)
    for label, code, field in (("same red wrong face", previous, "identity 38,32"),
                               ("invalid local", encode(0, 2), "triangle outside"),
                               ("tail group", encode(6, 0), "group outside")):
        vb = restored.visibility
        swapped("right-restore", label, field, visibility=vb[:at]+code+vb[at+4:])


def load(case, args):
    folder = args.read or args.write
    if not args.read:
        files = serialize(simulate(case))
        if not folder:
            return read_sample(files.__getitem__)
        (folder / case.name).mkdir()
        for file, raw in files.items():
            (folder / case.name / file).write_bytes(raw)
    return read_sample(lambda file: (folder / case.name / file).read_bytes())


def run(args):
    cases = {case.name: case for case in inputs(args.runs)}
    samples, reports = {}, {}
    if args.write:
        args.write.mkdir(parents=True)
    for name, case in cases.items():
        try:
            current = load(case, args)
            reports[name] = verify(case, current)
            samples[name] = current
        except (ValueError, KeyError, TypeError, IndexError, OSError) as error:
            raise ValueError(f"{name}: {error}") from error
    for before, after in (("full", "restore"), ("right-full", "right-restore")):
        for key in ("color", "hits", "bucket"):
            expect(reports[after][key], reports[before][key], f"{after} {key}")
    if not args.read:
        controls(cases, samples)
    direct = {name: dict(case.direct, prefix=case.prefix) for name, case in cases.items()
              if case.direct}
    for name, info in direct.items():
        info["origin"] = args.origin
        info["files"] = {file: hashlib.sha256((args.runs / name / file).read_bytes()).hexdigest()
                         for file in ("recipe.txt", "replay.json", "color.rgba")}
    return dict(mode="read" if args.read else "simulate", direct=direct, simulated=reports,
                rejected=REJECTED)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--runs", type=Path, help="one backend's Direct run directories")
    parser.add_argument("--origin", default="unspecified", help="source or derivation of --runs")
    files = parser.add_mutually_exclusive_group()
    files.add_argument("--write", type=Path, help="create and read back a new fixture directory")
    files.add_argument("--read", type=Path, help="verify existing fixtures without rasterizing")
    try:
        print(json.dumps(run(parser.parse_args()), indent=2))
    except (ValueError, KeyError, TypeError, IndexError, OSError) as error:
        sys.exit(f"Mesh fixture failed: {error}")
