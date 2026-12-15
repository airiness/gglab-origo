"""Require the offscreen Viewer itself to reject self-consistent but incomplete courtyard work."""

import argparse
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

from run_courtyard_capture import offscreen
from viewer_test_support import PREFIX, require, validation_environment, validation_evidence

sys.path.insert(0, str(Path(__file__).resolve().parents[3]))
from src.render.tests.support.invalid_append import compile_invalid_append


def check_rejection(cmd, env, root, device, fault, expected, strict):
    image = root / f"{fault}.ppm"
    result = subprocess.run([*cmd, "--capture-offscreen", image], cwd=root, env=env,
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=40,
                            encoding="utf-8", errors="replace")
    text = result.stdout
    require(result.returncode == 1 and "Invalid courtyard statistics" in text,
            f"{fault}: expected a statistics rejection, got {result.returncode}\n{text[-2000:]}")
    require(not image.exists() and not any(message in text for message in
            ("Viewer cleanup:", "Scene cleanup:", "timeout settling")),
            f"{fault}: unexpected image or cleanup failure\n{text[-2000:]}")
    records = [json.loads(line[len(PREFIX):]) for line in text.splitlines() if line.startswith(PREFIX)]
    require([r["event"] for r in records] == ["device", "geometry-work"] and records[0] == device,
            f"{fault}: expected rejection on the first observation, without a successful capture")
    work = records[1]
    counts = tuple(work[key] for key in ("testedInstances", "passedInstances", "requestedCount",
                                         "effectiveCount", "droppedCount", "overflow"))
    require(counts == expected and work["frustumCulling"] and work["materialMapCapacity"] == 25
            and work["capacity"] == 8 and work["observedSequence"] == work["sequence"] == 1
            and not work["invalidInputs"] and not work["invalidWorkItems"] and not work["numericFallbacks"],
            f"{fault}: unexpected GPU observation {work}")
    validation = validation_evidence(text, device["backend"], strict)
    print(f'{device["backend"]} {fault}: Viewer rejected {counts} (exit 1), validation={validation}')


def run(args, root):
    viewer = args.viewer.resolve()
    executable = shutil.copy2(viewer, root)
    shaders = Path("shaders/SceneShaders")
    deployment = shutil.copytree(viewer.parent / shaders, root / shaders)
    if (viewer.parent / "D3D12").is_dir():
        shutil.copytree(viewer.parent / "D3D12", root / "D3D12")
    env = validation_environment(args.backend, args.strict_validation)
    cmd = [executable, "--backend", args.backend, "--courtyard-shot", "overview",
           "--geometry-work", args.geometry_work]
    control = offscreen(cmd, env, root, root, "overview", args)
    if control is None:
        return 77
    device = control[1]["device"]
    print(f'{args.backend} control: {device["adapter"]["name"]}, C=8, both captures passed')
    for fault, expected in (("missing-pass", (9, 8, 25, 8, 17, 1)),
                            ("missing-section", (9, 9, 24, 8, 16, 1)),
                            ("skip-slot-zero", (9, 8, 24, 8, 16, 1))):
        program = compile_invalid_append(args.shaderc, args.backend, device["configuration"], fault, root)
        shutil.copy2(program, deployment / "AppendWork.orsc")
        check_rejection(cmd, env, root, device, fault, expected, args.strict_validation)
    return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--viewer", required=True, type=Path)
    parser.add_argument("--shaderc", required=True, type=Path)
    parser.add_argument("--backend", required=True, choices=("vulkan", "d3d12"))
    parser.add_argument("--strict-validation", action="store_true")
    parser.set_defaults(geometry_work="8")
    args = parser.parse_args()
    try:
        with tempfile.TemporaryDirectory(prefix="origo-invalid-courtyard-") as directory:
            return run(args, Path(directory))
    except (OSError, ValueError, KeyError, subprocess.SubprocessError) as error:
        print(f"Invalid courtyard work test failed: {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
