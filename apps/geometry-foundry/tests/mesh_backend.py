"""Join a D3D12 Foundry log to a separately qualified adapter and pinned deployment.

The launcher owns process identity, Debug Layer diagnostics and file digests.
This reader compares the fields the hosts actually emit. A successful join
alone cannot authenticate a process or establish any GPU invocation count.
"""

import json
from pathlib import PureWindowsPath
import re

from mesh_replay import check, unique


MESH = ("ClearMeshGroups", "ExpandMeshGroups", "FinalizeMeshDraw", "MeshVisibility",
        "ResolveVisibility")
DETAIL = ("ClearFixedWork", "BuildFixedWork", "ClearWorkChecks", "ConsumeWork")
SCENE = {"ClearSceneTable", "ScatterSceneTable", "ProbeScene", "Geometry", "Composite",
         "ClearGeometry", "ClearCompactWork", "AppendWork", "FinalizeWork", *DETAIL, *MESH}


def field(lines, prefix):
    values = [line[len(prefix):] for line in lines if line.startswith(prefix)]
    check(len(values) == 1, "missing or duplicate " + prefix)
    return values[0]


def qualified_limits(qualification, adapter, luid, sdk, programs):
    """Bind the request and the device checkpoint to the same host expectations."""
    lines = qualification.splitlines()
    checkpoints = [line for line in lines if line.startswith("validation checkpoint ")]
    check(checkpoints == ["validation checkpoint device", "validation checkpoint probes"] and
          field(lines, "mesh exit ") == "0" and lines[-1] == "mesh exit 0", "qualification checkpoints")
    boundary = lines.index(checkpoints[0])

    def device_field(prefix):
        # Check uniqueness across the transcript, including the post-checkpoint tail.
        value = field(lines, prefix)
        check(lines.index(prefix + value) < boundary, "late qualification " + prefix)
        return value

    request = json.loads(device_field("mesh inputs "), object_pairs_hook=unique)
    check(re.fullmatch(r"[0-9a-f]{32} pid=[1-9]\d*", device_field("mesh session ")) and
          lines[0].startswith("mesh session ") and lines[1].startswith("mesh inputs "),
          "qualification session")
    check(isinstance(request, dict) and request.get("backend") == "d3d12" and
          request.get("windows") is True and "uuid" in request and request["uuid"] is None and
          request.get("adapter") == adapter and request.get("luid") == luid, "qualification request")
    hashes = request.get("hashes")
    check(isinstance(hashes, dict) and all(hashes.get(f"SceneShaders/{n}.orsc") == h
                                           for n, h in programs.items()), "qualification programs")
    check(device_field("selected luid=") == device_field("luid=") == luid and
          device_field("D3D12 adapter=") == adapter, "qualification adapter")
    runtime = re.fullmatch(r"(\d+) loaded=(\d+) core=(.+)", device_field("D3D12 sdk="))
    check(runtime and runtime[1] == runtime[2] == str(sdk), "qualification SDK")
    core = PureWindowsPath(runtime[3])
    check(core.is_absolute() and ".." not in core.parts and
          PureWindowsPath(*core.parts[-2:]) == PureWindowsPath("D3D12/D3D12Core.dll"),
          "qualification runtime")
    check(device_field("D3d12DirectV1 ").startswith("resources=256 samplers=8 "),
          "qualification binding")
    value = device_field("local=")
    match = re.fullmatch(r"(\d+),(\d+),(\d+) invocations=(\d+) vertices=(\d+) primitives=(\d+) "
                         r"output=(\d+) shared=(\d+) grid=(\d+,\d+,\d+) total=(\d+)", value)
    check(match, "qualification limits")
    x, y, z, invocations, vertices, primitives, output, shared, grid, total = match.groups()
    common = (f" invocations={invocations} vertices={vertices} primitives={primitives}"
              f" outputBytes={output} sharedBytes={shared} groups={grid} total={total}")
    return f"{x},{y},{z}" + common, x + common


def check_host(log, *, adapter, luid, sdk, executable, qualification, programs,
               pressure_run=None, mesh=True, detailed=True, observer=False):
    """Use the original absolute executable path even when replaying a relocated log."""
    lines = log.splitlines()
    pressure = pressure_run is not None
    check(adapter and re.fullmatch("[0-9a-f]{16}", luid) and int(luid, 16), "adapter identity")
    check(type(sdk) is int and sdk > 0, "requested SDK")
    check(programs.keys() == SCENE and all(re.fullmatch("[0-9a-f]{64}", v)
                                           for v in programs.values()), "pinned program inventory")
    path = PureWindowsPath(executable)
    name = "origo-foundry.exe" if pressure else "origo-foundry-offscreen.exe"
    check(path.is_absolute() and path.name == name and ".." not in path.parts, "host path")
    runtime = (("Requested D3D12SDKVersion: ", "Loaded D3D12SDKVersion: ", "D3D12Core path: ")
               if pressure else ("requestedSdkVersion=", "sdkVersion=", "corePath="))
    requested, loaded, core = (field(lines, prefix) for prefix in runtime)
    check(requested == loaded == str(sdk), "runtime version")
    check(PureWindowsPath(core) == path.parent / "D3D12/D3D12Core.dll", "runtime root")
    foreign = ("adapter=", "Observed ", "shutdown=") if pressure else ("Storm run=", "Storm shutdown ")
    check(not any(line.startswith(("Vulkan", "spirv_1_6", *foreign)) for line in lines),
          "foreign host or backend")
    window_limits, work_limits = qualified_limits(qualification, adapter, luid, sdk, programs)
    reported = [s for s in lines if ".orsc " in s]
    if pressure:
        check(not observer and type(pressure_run) is int and 0 < pressure_run < 2**64,
              "pressure identity")
        device = field(lines, "Storm run=")
        check(re.fullmatch(fr"{pressure_run} thread=\d+ backend=D3D12 adapter={re.escape(adapter)}"
                           fr" luid={luid}(?: driver=.+)?", device), "pressure adapter or Run")
        check(field(lines, "Storm shutdown run=").startswith(f"{pressure_run} device=closed "),
              "pressure shutdown")
        expected = []
        if mesh:
            expected = ["Mesh local=" + window_limits, "Mesh enabled resources=1024 samplers=16"]
        check([s for s in lines if s.startswith("Mesh ")] == expected, "pressure Mesh limits")
        wanted = [f"{n}.orsc sha256={programs[n]}" for n in MESH] if mesh else []
    else:
        check(mesh and (not observer or detailed), "expected Work Mesh replay")
        device = field(lines, "adapter=")
        check(re.fullmatch(fr"{re.escape(adapter)} request=luid:{luid} luid={luid}(?: driver=.+)?",
                           device), "Work adapter")
        check(field(lines, "shutdown=") == "ok", "Work shutdown")
        check(field(lines, "sm_6_6 ") == "D3d12DirectV1", "Work binding strategy")
        check(field(lines, "meshShader=enabled localX=") == work_limits, "Work Mesh limits")
        observed = [s for s in lines if s.startswith("Observed ")]
        check(observed == (["Observed D3d12DirectV1 resources=512 samplers=8"] if observer else []),
              "Work observer binding")
        wanted = [f"{n}.orsc {value}" for n, value in programs.items() if detailed or n not in DETAIL]
    check(sorted(reported) == sorted(wanted), "loaded programs")
