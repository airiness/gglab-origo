"""Check offline two-cube consumption fixtures. No device or production capture format."""

import hashlib
import json
from pathlib import Path
import struct
import sys
from typing import NamedTuple, Optional

sys.path.insert(0, str(Path(__file__).resolve().parent))
from visibility_cases import (ALL, CUBES, MAPS, RUNS, SCENES, describe, read_direct, scene_views)
from visibility_reference import (check, compare_pixels, compare_visibility, expect, expected_hits,
                                  verify_work)


# Cases are selected by the caller, never by the record being judged.
DIRECT = [(name, scene, c) for name, scene, c in RUNS if c is not None]
PLAN = DIRECT + [("vacant", None, MAPS), ("right-full", "right", MAPS),
                 ("right-cut", "right", 2), ("right-restore", "right", MAPS)]
ARGUMENTS = struct.Struct("<3I")
WORDS = struct.Struct("<4I")


class Input(NamedTuple):
    name: str
    sequence: int
    capacity: int
    sizes: tuple
    view: tuple
    direct: Optional[dict]
    prefix: Optional[list]


class Sample(NamedTuple):
    record: dict
    header: bytes
    arguments: bytes
    visibility: bytes
    color: bytes


def inputs(runs=None):
    """Anchor each archived prefix to its own checked Direct run, never to a Mesh run."""
    views = {name: scene_views(name) for name in SCENES}
    views[None] = ({}, [], ALL, [[] for _ in ALL])
    seen = set()
    # These are synthetic view serials, independent of Direct's publication sequence.
    # Cross a low-word carry between two draws with the same number of groups.
    for serial, (name, scene, capacity) in enumerate(PLAN, (1 << 32)-1):
        view = views[scene]
        direct = prefix = None
        if runs is not None and (name, scene, capacity) in DIRECT:
            _, data, prefix, image = read_direct(runs / name, scene, capacity, view)
            pub, = data["publications"]
            check(data["run"] not in seen, "reused Direct run")
            seen.add(data["run"])
            direct = dict(run=data["run"], publication=pub["result"]["publication"],
                          graph=pub["graph"], color=hashlib.sha256(image).hexdigest())
        yield Input(name, serial, capacity, CUBES if scene else (), view, direct, prefix)


def read_sample(read):
    """Decode identical bytes from an in-memory fixture or a relocated directory."""
    def unique(pairs):
        result = dict(pairs)
        check(len(result) == len(pairs), "duplicate fixture field")
        return result

    record = json.loads(read("record.json"), object_pairs_hook=unique)
    expect(sorted(record), ["case", "direct", "draws", "reads", "receipt", "schema"],
           "record fields")

    def rows(name, limit=MAPS):
        raw = read(name)
        check(len(raw) <= limit*WORDS.size, name+" capacity")
        check(len(raw) % WORDS.size == 0, name+" stride")
        return [list(row) for row in WORDS.iter_unpack(raw)]

    bucket = rows("bucket.bin", 1)
    check(bucket, "missing bucket")
    record["work"] = dict(bucket=bucket[0], items=rows("items.bin"), groups=rows("groups.bin"))
    return Sample(record, read("header.bin"), read("arguments.bin"), read("visibility.rgba"),
                  read("color.rgba"))


def verify_bindings(record, name, draw):
    """Symbolic fixture versions identify the last writer independently of byte equality."""
    if not draw:
        expect(record["reads"], {}, "static reads")
        expect(record["draws"], [], "static draws")
        return

    def reads(*roles):
        return {role: f"{name}/{role}" for role in roles}

    common = ("view", "geometry", "items", "bucket")
    raster = (*common, "groups", "header")
    expect(record["reads"], dict(expand=reads(*common),
           finalize=reads("view", "counts", "bucket", "counter"), mesh=reads(*raster),
           resolve=reads(*raster, "materials", "mapping", "visibility")), "reads")
    # A matching grid alone says nothing about the source of the three words.
    expect(record["draws"], [dict(kind="DrawMeshIndirect", source=f"{name}/gpu-arguments",
           offsetBytes=0, sizeBytes=ARGUMENTS.size, countBuffer=None)], "draws")


def verify(case, sample):
    """Validate the bound snapshot before using any of its indices to look up surfaces."""
    record, header, arguments, visibility, color = sample
    expect(record["schema"], "foundry-mesh-fixture-1", "fixture schema")
    expect(record["case"], case.name, "case")
    expect(record["direct"], case.direct, "Direct input")
    candidates = sum(map(len, case.sizes))
    draw = bool(case.capacity and candidates)
    mesh = dict(capacity=case.capacity, frustumCulling=True, mayTruncate=case.capacity < candidates,
                indirectDraws=int(draw))
    expect(record["receipt"], dict(sequence=case.sequence, mesh=mesh,
           raster=dict(draws=0, triangles=0)), "receipt")
    verify_bindings(record, case.name, draw)
    expect(len(header), WORDS.size if draw else 0, "header bytes")
    expect(len(arguments), ARGUMENTS.size if draw else 0, "argument bytes")
    commands = [list(ARGUMENTS.unpack(arguments))] if draw else []
    count = 0
    if draw:
        count, errors, low, high = WORDS.unpack(header)
        expect(low | (high << 32), case.sequence, "header sequence")
        if errors:
            expect(commands, [[0, 1, 1]], "unsafe error arguments")
            raise ValueError(f"header errorFlags {errors:#x}")
    _, passing, _, rays = case.view
    work = dict(record["work"], count=count, commands=commands)
    prefix = verify_work(case.sizes, passing, case.capacity, work, maps=MAPS, budget=MAPS,
                         limited=case.capacity < MAPS)
    if case.prefix is not None:
        expect(prefix, case.prefix, "Direct compute prefix")

    # Only a validated reservation can restrict the independent ray oracle.
    # Neither the expanded group order nor the image participates in picking a winner.
    wanted = expected_hits(rays, {tuple(item[:2]) for item in prefix})
    compare_visibility(visibility, work, wanted, ALL)
    compare_pixels(color, wanted, ALL)
    return dict(sequence=case.sequence, bucket=work["bucket"], prefix=prefix, groups=count,
                commands=commands, hits=describe(wanted),
                visibility=hashlib.sha256(visibility).hexdigest(),
                color=hashlib.sha256(color).hexdigest())
