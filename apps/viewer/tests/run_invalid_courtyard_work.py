"""Exercise Viewer rejection and evidence delivery with isolated, faulty GPU programs."""

import argparse
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

from courtyard_reference import verify_courtyard_data
from run_courtyard_capture import offscreen
from viewer_test_support import (
    ARRAYS, PREFIX, UNKNOWN_STATUS, require, validation_environment, validation_evidence,
    verify_observation,
)

sys.path.insert(0, str(Path(__file__).resolve().parents[3]))
from src.render.tests.support.invalid_work import compile_invalid_append, compile_variant


def rejection(cmd, env, root, device, fault, strict):
    image = root / f"{fault}.ppm"
    result = subprocess.run([*cmd, "--capture-offscreen", image], cwd=root, env=env,
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=40,
                            encoding="utf-8", errors="replace")
    text = result.stdout
    require(result.returncode == 1,
            f"{fault}: expected a Viewer rejection, got {result.returncode}\n{text[-2000:]}")
    require(not image.exists() and not any(message in text for message in
            ("Viewer cleanup:", "Scene cleanup:", "timeout settling")),
            f"{fault}: unexpected image or cleanup failure\n{text[-2000:]}")
    records = [json.loads(line[len(PREFIX):]) for line in text.splitlines() if line.startswith(PREFIX)]
    require([r["event"] for r in records] == ["device", "geometry-work"] and records[0] == device,
            f"{fault}: expected rejection on the first observation, without a successful capture")
    work = records[1]
    require(work["queue"] == "graphics" and work["sequence"] == 1
            and work["frustumCulling"] and work["materialMapCapacity"] == 25,
            f"{fault}: wrong request or scene identity")
    validation = validation_evidence(text, device["backend"], strict)
    print(f'{device["backend"]} {fault}: Viewer rejected work (exit 1), validation={validation}')
    return work, text


def check_rejection(cmd, env, root, device, fault, expected, strict):
    work, text = rejection(cmd, env, root, device, fault, strict)
    require("Invalid courtyard statistics" in text and work["inspection"] == "Statistics"
            and not any(field in work for field in ARRAYS), f"{fault}: expected a statistics rejection")
    counts = tuple(work[key] for key in ("testedInstances", "passedInstances", "requestedCount",
                                         "effectiveCount", "droppedCount", "overflow"))
    require(counts == expected and work["capacity"] == 8 and work["observedSequence"] == 1
            and not work["invalidInputs"] and not work["invalidWorkItems"] and not work["numericFallbacks"],
            f"{fault}: unexpected GPU observation {work}")
    print(f"{fault}: {counts}")


def check_detailed(args, cmd, env, root, device, deployment, shaders):
    # Inject one bad section on the amber block. Append order is not part of its identity.
    section = "status = ReadWorkTriangle(storage, item.sectionIndex, query);"
    wrong_section = ("uint section = item.instanceSlot == 4 && item.sectionIndex == 4"
                     " ? query.directory.description.sectionCount : item.sectionIndex;\n"
                     "        status = ReadWorkTriangle(storage, section, query);")
    # Shorten only the consumer's view of the block. Indices 16 and 17 still fit,
    # but the address of index 18 is exactly the exclusive end.
    first = "let first = range.x * SceneAbi::kTriangleCorners;"
    short_block = first + """
    if (query.check.instanceSlot == 4 && query.check.sectionIndex == 4)
    {
        query.geometry.address.blockBytes = query.geometry.address.indexOffsetBytes +
            (first + 2) * SceneAbi::kGeometryIndexStrideBytes;
    }"""
    status = "query.check.status = status;"
    unknown = ("if (item.instanceSlot == 4 && item.sectionIndex == 4) { status = 0xf00du; }\n"
               "    query.check.status = status;")
    sequence = "diagnostics[0].observedSequenceHigh = scene.serialHigh;"
    mismatch = "diagnostics[0].observedSequenceHigh = scene.serialHigh ^ 1u;"
    faults = (
        ("bad-section", "ConsumeWork.slang", section, wrong_section, 6, "status", "6"),
        ("short-index-block", "ConsumeWork.slangh", first, short_block, 11, "status", "11"),
        ("unknown-status", "ConsumeWork.slang", status, unknown, UNKNOWN_STATUS, "unknownStatus", "61453"),
        ("wrong-sequence", "AppendWork.slangh", sequence, mismatch, None, "sequence", "4294967297"),
    )
    for fault, filename, original, replacement, expected, field, value in faults:
        program = compile_variant(args.shaderc, args.backend, device["configuration"], root / fault,
                                  filename, original, replacement)
        shutil.copy2(program, deployment / program.name)
        export = root / (fault + "-deliveries")
        work, _ = rejection([*cmd, "--export-detailed", export], env, root, device, fault,
                            args.strict_validation)
        require(work["inspection"] == "Detailed" and work["capacity"] == 25
                and field in work["error"] and value in work["error"]
                and not any(k in work for k in (*ARRAYS, "observedSequence", "requestedCount")),
                f"{fault}: wrong failure or evidence outside the rejected branch: {work}")
        if expected is None:
            require("evidence" not in work, "mismatched sequence exposed unverified evidence")
            require(not list(export.iterdir()), "mismatched sequence was exported")
        else:
            source, = export.iterdir()
            delivery = json.loads(source.read_bytes())
            require(delivery["work"] == work and delivery["device"] == device,
                    "export lost original failure evidence")
            if args.archive_tool:
                package = root / (fault + "-archive")
                subprocess.run([args.archive_tool, "pack-detailed", source, package], check=True)
                verified = subprocess.run([sys.executable, "-I", "-B", "-S", args.archive_reader,
                                           package], capture_output=True)
                require(verified.returncode == 3 and json.loads(verified.stdout)["failure"] == work["failure"],
                        f"{fault}: lost producer rejection: {verified.stderr}")
            data = verify_observation(work, "detailed:auto", {(4, 4): expected})
            verify_courtyard_data(data, "overview")
            index, = [i for i, check in enumerate(data["checks"]) if check["status"] == expected]
            print(f"{fault}: check[{index}] status={expected}, error={work['error']}")
        shutil.copy2(shaders / program.name, deployment / program.name)


def run(args, root, adapter):
    viewer = args.viewer.resolve()
    executable = shutil.copy2(viewer, root)
    shaders = Path("shaders/SceneShaders")
    deployment = shutil.copytree(viewer.parent / shaders, root / shaders)
    if (viewer.parent / "D3D12").is_dir():
        shutil.copytree(viewer.parent / "D3D12", root / "D3D12")
    env = validation_environment(args.backend, args.strict_validation)
    base = [executable, "--backend", args.backend, "--adapter", adapter,
            "--courtyard-shot", "overview", "--geometry-work"]
    args.geometry_work = "8"
    cmd = [*base, args.geometry_work]
    control = offscreen(cmd, env, root, root, "overview", args)
    require(control is not None, f"Missing control capture on {adapter}")
    device = control[1]["device"]
    require(adapter in (device["adapter"].get("luid"), device["adapter"].get("uuid")),
            f"Control selected a different adapter than {adapter}")
    print(f'{args.backend} control: {device["adapter"]["name"]}, C=8, both captures passed')
    for fault, expected in (("missing-pass", (9, 8, 25, 8, 17, 1)),
                            ("missing-section", (9, 9, 24, 8, 16, 1)),
                            ("skip-slot-zero", (9, 8, 24, 8, 16, 1))):
        program = compile_invalid_append(args.shaderc, args.backend, device["configuration"], fault, root)
        shutil.copy2(program, deployment / "AppendWork.orsc")
        check_rejection(cmd, env, root, device, fault, expected, args.strict_validation)
    shutil.copy2(viewer.parent / shaders / "AppendWork.orsc", deployment / "AppendWork.orsc")
    args.geometry_work = "detailed:auto"
    cmd = [*base, args.geometry_work]
    control = offscreen(cmd, env, root, root, "overview", args)
    require(control is not None and control[1]["device"] == device, "Detailed control changed devices")
    check_detailed(args, cmd, env, root, device, deployment, viewer.parent / shaders)


def eligible_adapters(args):
    # An optimized index load can fail on an integrated GPU while the default GPU passes.
    if args.adapter:
        return [args.adapter.lower()]
    output = subprocess.check_output([args.viewer.resolve(), "--backend", args.backend,
                                      "--list-adapters"], encoding="utf-8", timeout=40)
    return [entry.get("luid") or entry["uuid"] for entry in json.loads(output)
            if not entry["rejectionReasons"]]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--viewer", required=True, type=Path)
    parser.add_argument("--shaderc", required=True, type=Path)
    parser.add_argument("--backend", required=True, choices=("vulkan", "d3d12"))
    parser.add_argument("--adapter", help="Test one UUID or LUID instead of all eligible adapters")
    parser.add_argument("--strict-validation", action="store_true")
    parser.add_argument("--archive-tool", type=Path)
    parser.add_argument("--archive-reader", type=Path)
    parser.set_defaults(work_budget=None, work_poll_interval=None)
    args = parser.parse_args()
    if bool(args.archive_tool) != bool(args.archive_reader):
        parser.error("supply both archive tools or neither")
    try:
        adapters = eligible_adapters(args)
        if not adapters:
            require(not args.strict_validation, "No eligible adapter for strict validation")
            return 77
        for adapter in adapters:
            with tempfile.TemporaryDirectory(prefix="origo-invalid-courtyard-") as directory:
                run(args, Path(directory), adapter)
        return 0
    except (OSError, ValueError, KeyError, subprocess.SubprocessError) as error:
        print(f"Invalid courtyard work test failed: {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
