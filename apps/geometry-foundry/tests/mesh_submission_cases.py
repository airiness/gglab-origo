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
from mesh_backend import SCENE, check_host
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


def backend_controls():
    """Synthetic native logs test the join only. No hardware qualification."""
    luid = "0123456789abcdef"
    run = 2**63 + 17
    root = "C:/test/Release/"
    core = root + "D3D12/D3D12Core.dll"
    limits = ("invocations=128 vertices=256 primitives=256 outputBytes=32768 sharedBytes=28672 "
              "groups=65535,65535,65535 total=4194304")
    local = ("local=128,128,128 invocations=128 vertices=256 primitives=256 "
             "output=32768 shared=28672 grid=65535,65535,65535 total=4194304")
    mesh_names = ("ClearMeshGroups", "ExpandMeshGroups", "FinalizeMeshDraw", "MeshVisibility",
                  "ResolveVisibility")
    programs = {name: hashlib.sha256(name.encode()).hexdigest() for name in sorted(SCENE)}
    inputs = dict(backend="d3d12", windows=True, adapter="sample", luid=luid, uuid=None,
                  run="qualification", hashes={f"SceneShaders/{n}.orsc": h for n, h in programs.items()})
    request = "mesh inputs " + json.dumps(inputs)
    runtime = "D3D12 sdk=619 loaded=619 core=C:/qualifier/D3D12/D3D12Core.dll"
    selected, actual = f"selected luid={luid}", f"luid={luid}"
    adapter = "D3D12 adapter=sample"
    device = "validation checkpoint device"
    qualification = "\n".join(["mesh session " + "a"*32 + " pid=12", request, runtime, selected,
                               adapter, actual, "D3d12DirectV1 resources=256 samplers=8 storageBytes=2147483648",
                               local, device, "validation checkpoint probes", "mesh exit 0"])
    kwargs = dict(adapter="sample", luid=luid, sdk=619, programs=programs, qualification=qualification)
    pressure = (f"Storm run={run} thread=7 backend=D3D12 adapter=sample luid={luid}\n"
                f"Requested D3D12SDKVersion: 619\nLoaded D3D12SDKVersion: 619\nD3D12Core path: {core}\n")
    shutdown = f"Storm shutdown run={run} device=closed tick=1 sequence=8 collected=8\n"
    window = dict(pressure_run=run, executable=root+"origo-foundry.exe", **kwargs)
    check_host(pressure+shutdown, mesh=False, **window)
    pressure += f"Mesh local=128,128,128 {limits}\nMesh enabled resources=1024 samplers=16\n"
    pressure += "".join(f"{n}.orsc sha256={programs[n]}\n" for n in mesh_names) + shutdown
    work = (f"adapter=sample request=luid:{luid} luid={luid}\nrequestedSdkVersion=619\n"
            f"sdkVersion=619\ncorePath={core}\nmeshShader=enabled localX=128 {limits}\n"
            "sm_6_6 D3d12DirectV1\n")
    host = dict(executable=root+"origo-foundry-offscreen.exe", **kwargs)
    compact = work + "".join(f"{n}.orsc {h}\n" for n, h in programs.items() if n not in
                             ("ClearFixedWork", "BuildFixedWork", "ClearWorkChecks", "ConsumeWork"))
    check_host(compact+"shutdown=ok\n", detailed=False, **host)
    rejected(lambda: check_host(compact+"shutdown=ok\n", **host), "loaded programs")
    check_host(compact+"shutdown=ok\n", detailed=False, **host)
    work += "".join(f"{n}.orsc {h}\n" for n, h in programs.items())
    missing = dict(host, programs={n: h for n, h in programs.items() if n != "ConsumeWork"})
    rejected(lambda: check_host(work+"shutdown=ok\n", **missing), "program inventory")
    check_host(work+"shutdown=ok\n", **host)
    observed = work+"Observed D3d12DirectV1 resources=512 samplers=8\nshutdown=ok\n"
    rejected(lambda: check_host(observed, **host), "observer binding")
    check_host(work+"shutdown=ok\n", **host)

    # Two adapters can share the name, programs and limits. Change only the qualification.
    other = "fedcba9876543210"
    changes = [(local, "checkpoints"),
               (qualification.replace(luid, other), "qualification request"),
               (qualification.replace(request, request.replace(luid, other)), "qualification request"),
               (qualification.replace(request, request.replace("d3d12", "vulkan")), "qualification request"),
               (qualification.replace("luid="+luid, "luid="+other), "qualification adapter"),
               (qualification.replace(selected, "selected luid="+other), "qualification adapter"),
               (qualification.replace("\n"+actual, "\nluid="+other), "qualification adapter"),
               (qualification.replace(adapter, "D3D12 adapter=other"), "qualification adapter"),
               (qualification.replace("sdk=619", "sdk=618"), "qualification SDK"),
               (qualification.replace("loaded=619", "loaded=618"), "qualification SDK"),
               (qualification.replace(runtime, runtime.replace("619", "620")), "qualification SDK"),
               (qualification.replace(programs["Geometry"], "0"*64), "qualification programs"),
               (qualification.replace(local+"\n"+device, device+"\n"+local), "late qualification")]
    for line in (request, runtime, selected, actual, adapter):
        original = "\n"+line+"\n"
        changes.append((qualification.replace(original, "\n"), "missing or duplicate"))
        changes.append((qualification.replace(original, original+line+"\n"), "missing or duplicate"))
    for source, args in ((pressure, window), (observed, dict(host, observer=True))):
        for bad, reason in changes:
            rejected(lambda: check_host(source, **dict(args, qualification=bad)), reason)
            check_host(source, **args)

    for source, args, changes in (
        (pressure, window, [(core, "D:/other/D3D12/D3D12Core.dll", "runtime root"),
                            ("Loaded D3D12SDKVersion: 619", "Loaded D3D12SDKVersion: 618", "version"),
                            (str(run), "17", "adapter or Run"), (shutdown, shutdown+"shutdown=ok\n", "foreign host"),
                            ("1024", "256", "Mesh limits"),
                            ("65535", "1", "Mesh limits"), (shutdown, "", "shutdown"),
                            (programs["MeshVisibility"], programs["ResolveVisibility"], "loaded programs")]),
        (observed, dict(host, observer=True), [(luid, "0"*16, "Work adapter"),
                                               ("512", "256", "observer binding"),
                                               ("D3d12DirectV1", "VulkanMutableV1", "binding strategy"),
                                               ("128", "1", "Mesh limits"),
                                               ("sdkVersion=619", "sdkVersion=619\nsdkVersion=619", "duplicate")])):
        check_host(source, **args)
        for old, new, reason in changes:
            rejected(lambda: check_host(source.replace(old, new, 1), **args), reason)
            check_host(source, **args)


def script_controls(folder, reader):
    """Exercise the join without a GPU, a Render test tree or an external archive."""
    data = read_json(folder / "replay.json")
    if folder.name == "full":
        backend_controls()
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
