"""Scripted ticket controls and optional fault tests on relocated device submissions."""

import argparse
import hashlib
import json
from pathlib import Path
import shutil
import struct
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from mesh_submission import (CASES, DEVICE, SCRIPT, SIZE, check, digest, inspect, layout, read,
                             read_json, reference_reader, tickets)
from visibility_reference import BACKGROUND, LOCAL_BITS


def rejected(callback, reason):
    try:
        callback()
    except (ValueError, FileNotFoundError) as error:
        check(reason in str(error), f"expected {reason}, got {error}")
    else:
        raise AssertionError("accepted "+reason)


def set_graph_owner(manifest, owner):
    # Keep the execution key intact even when every local token owner agrees.
    manifest["source"]["graphId"] = owner
    for copy in manifest["copies"].values():
        copy["source"]["graphId"] = owner


def script_controls(folder, reader):
    """Exercise the join without a GPU, a Render test tree or an external archive."""
    data = read_json(folder / "replay.json")
    pub, = data["publications"]
    graph = pub["execution"]
    names = graph["meshResources"]["names"]
    stages = {p["name"]: p["index"] for p in graph["passes"]}
    output = read(reader, folder / "view-1")["execution"]["output"]["id"]
    origin = dict(graph["origin"], point=pub["point"], graphId=1)
    copies = {}
    for i, (file, name, stage, version, size) in enumerate(layout(pub["mesh"]["capacity"])):
        row = dict(name=name, passName=stage, request=i, source=origin, offset=0, size=size,
                   version=version, resource=names.index(name))
        row["boundary"] = int(name not in ("instances", "materials", "geometries",
                                          "material maps", "Scene geometry"))
        row["pass"] = stages[stage]
        copies[file] = row
    manifest = dict(schemaVersion=1, kind=SCRIPT, source=origin, copies=copies, color=pub["color"],
                    output=[int(output[k]) for k in ("run", "operation", "graph", "submission")],
                    outputPoint=int(output["point"]))
    with tempfile.TemporaryDirectory() as tmp:
        directory = Path(tmp)
        (directory / "submission.json").write_text(json.dumps(manifest))
        def verify():
            check(not tickets(directory, manifest, pub, output, SCRIPT), "script promoted")

        verify()
        set_graph_owner(manifest, 2**64 - 1)
        verify()
        set_graph_owner(manifest, 2**64)
        rejected(verify, "graph token owner")
        set_graph_owner(manifest, 1)
        verify()
        copies["visibility.rgba"]["source"] = dict(origin, graphId=2)
        rejected(verify, "visibility.rgba.source.graphId")
        copies["visibility.rgba"]["source"] = origin
        verify()
        for key in ("version", "resource", "request", "offset", "pass", "boundary", "size"):
            row = copies["visibility.rgba"]
            row[key] += 1
            rejected(verify, "visibility.rgba."+key)
            row[key] -= 1
            verify()
        manifest["kind"] = DEVICE
        rejected(verify, "submission.kind")
        manifest["kind"] = SCRIPT
        verify()


def damage(folder, pin, reader, oracle, changes, reason):
    """Refresh both local hashes, so only semantic checks can reject the changed case."""
    directory = folder / "mesh"
    ticket = directory / "submission.json"
    old = ticket.read_bytes()
    manifest = read_json(ticket)
    saved = {}

    def verify(anchor):
        return inspect(folder, pin["case"], reader, oracle, anchor)

    try:
        for name, change in changes.items():
            if name == "submission.json":
                change(manifest)
                continue
            path = directory / name
            saved[path] = path.read_bytes()
            if change is None:
                path.unlink()
            else:
                raw = change(saved[path])
                path.write_bytes(raw)
                manifest["copies"][name]["sha256"] = hashlib.sha256(raw).hexdigest()
        ticket.write_text(json.dumps(manifest), encoding="ascii")
        changed = digest(folder)
        check(changed != pin["digest"], "missed corruption")
        rejected(lambda: verify(pin), "input digest")
        rejected(lambda: verify(dict(pin, digest=changed)), reason)
    finally:
        for path, raw in saved.items():
            path.write_bytes(raw)
        ticket.write_bytes(old)
    verify(pin)
    print("rejected and restored", pin["case"], reason)


def exercise(root, reader, oracle):
    """Use independent launch records for all seven producer captures."""
    reports = {}
    runs = set()
    for case in CASES:
        pin = read_json(root / (case+".pin.json"))
        check(pin["kind"] == DEVICE and pin["run"] not in runs, "reused or scripted Run")
        runs.add(pin["run"])
        reports[case] = inspect(root / case, case, reader, oracle, pin)

    def image(case):
        return (root / case / "color.rgba").read_bytes()

    def sample(case):
        return reports[case]["consumption"]

    check(image("full") == image("restore") and sample("full")["probes"] == sample("restore")["probes"],
          "full recovery")
    check(image("culled") == image("zero") and sample("culled")["arguments"] == [0, 1, 1] and
          sample("zero")["arguments"] is None, "clear cases")
    # The right cube loses a red surface while exposing a different red triangle.
    x = 38
    start = 4*(32*SIZE+x)
    before, after = "right-six", "right-cut"
    check(image(before)[start:start+4] == image(after)[start:start+4] and
          [sample(k)["probes"][str(x)][3] for k in (before, after)] == [11, 0],
          "same-color surface change")

    def flip(raw):
        return bytes([raw[0] ^ 1]) + raw[1:]

    def swap(raw):
        return raw[16:32]+raw[:16]+raw[32:]

    def another_triangle(raw):
        # Both local triangles use the same material. Keep the RGBA image intact.
        result = bytearray(raw)
        code, = struct.unpack_from("<I", raw, start)
        struct.pack_into("<I", result, start, code ^ 1)
        return bytes(result)

    with tempfile.TemporaryDirectory() as tmp:
        for case in ("full", "zero", "culled", before):
            folder = Path(tmp) / case
            shutil.copytree(root / case, folder)

            def fault(file, change, reason):
                damage(folder, reports[case]["launch"], reader, oracle, {file: change}, reason)

            if case == "zero":
                fault("storage.bin", flip, "placeholder")
            elif case == "culled":
                fault("arguments.bin", flip, "commands")
            elif case == before:
                fault("visibility.rgba", another_triangle, "identity (38, 32)")
            else:
                for name, reason in (("arguments.bin", "commands"), ("counts.bin", "work counts"),
                                     ("header.bin", "header publication"), ("bucket.bin", "work bucket"),
                                     ("instances.bin", "instances table"), ("materials.bin", "materials table"),
                                     ("geometries.bin", "geometries table"), ("geometryData.bin", "geometry directory"),
                                     ("materialMaps.bin", "materialMaps table"), ("color.rgba", "composite handoff")):
                    if name == "header.bin":
                        fault(name, lambda b: b[:8]+flip(b[8:]), reason)
                    else:
                        fault(name, flip, reason)
                fault("items.bin", swap, "published list order")
                first = next(code >> LOCAL_BITS for code, in struct.iter_unpack(
                    "<I", (folder / "mesh/visibility.rgba").read_bytes()) if code != BACKGROUND)

                def wrong_group(raw):
                    index = (first // 2)*32
                    return raw[:index]+swap(raw[index:])

                fault("groups.bin", wrong_group, "identity")
                fault("arguments.bin", lambda b: b[:-1], "arguments.bin length")
                fault("groups.bin", None, "groups.bin")
                other = reports["restore"]["tickets"]
                fault("submission.json", lambda j: j["copies"].update({
                    "color.rgba": other["copies"]["color.rgba"]}), "color.rgba.source.execution")
                fault("submission.json", lambda j: j.update(output=other["output"]), "submission.output")
                fault("submission.json", lambda j: j.update(schemaVersion=2), "schemaVersion")
                fault("submission.json", lambda j: set_graph_owner(j, 2**64), "graph token owner")
                fault("submission.json", lambda j: j["copies"]["visibility.rgba"]["source"].update(
                    graphId=2 if j["source"]["graphId"] == 1 else 1), "visibility.rgba.source.graphId")
                fault("submission.json", lambda j: j["copies"]["arguments.bin"].update(
                    resource=j["copies"]["header.bin"]["resource"]), "arguments.bin.resource")
                fault("submission.json", lambda j: j["copies"]["visibility.rgba"].update(version=0),
                      "visibility.rgba.version")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("root", type=Path)
    parser.add_argument("reader", type=Path)
    parser.add_argument("support", type=Path)
    args = parser.parse_args()
    exercise(args.root, args.reader, reference_reader(args.support))
