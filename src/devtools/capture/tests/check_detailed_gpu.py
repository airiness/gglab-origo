"""Run the fixed Viewer path, then check the original deliveries after relocation."""

import argparse
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[4]
sys.path.insert(0, str(ROOT / "apps/viewer/tests"))

from courtyard_reference import SHOTS
from run_courtyard_capture import offscreen
from viewer_test_support import require, validation_environment, verify_device, work_options


def archive(args, output, shot, source, work, device, reader):
    report = json.loads(source.read_bytes())
    require(report["work"] == work and report["shot"] == shot and report["device"] == device,
            "export differs from the original delivery")
    stage = source.parent / "package"
    subprocess.run([args.tool, "pack-detailed", source, stage], check=True, timeout=20)
    package = output / ("scene-" + str(work["sequence"]))
    stage.rename(package)
    source = source.rename(output / "originals" / source.name)
    require((package / "detailed.json").read_bytes() == source.read_bytes(), "payload bytes changed")
    result = subprocess.check_output([args.tool, "inspect", package], cwd=output, timeout=20)
    require(b"content=unverified" in result, "inspect unexpectedly certified consumption")
    verified = json.loads(subprocess.check_output(
        [sys.executable, "-I", "-B", "-S", reader, package], cwd=output, timeout=20))
    for field in ("point", "sequence", "scene", "revision", "outputSubmissionPoint", "colorRevision"):
        require(verified[field] == str(work[field]), "wrong archived " + field)
    for field in ("requestedCount", "effectiveCount", "droppedCount", "capacity", "materialMapCapacity"):
        require(verified[field] == work[field], "wrong archived " + field)
    require(verified["success"] and verified["backend"] == args.backend and verified["shot"] == shot
            and verified["device"] == device["adapter"]["name"], "wrong source or verdict")
    return verified


def run(args, root):
    reader = shutil.copyfile(args.reader, root / "standalone.pyz")
    env = validation_environment(args.backend, args.strict_validation)
    results = []
    # Compare each mode with direct rendering. Each call also checks the unchanged repeat.
    cases = {"direct": None, "statistics": "0", "full": "detailed:auto", "zero": "detailed:0",
             "truncated": "detailed:8", "deferred": "detailed:auto"}
    minimal = {"overview": ("direct", "statistics", "zero"), "reverse": ("direct", "truncated"),
               "reverse-edited": ("direct", "full", "deferred")}
    for shot in SHOTS:
        base = [args.viewer, "--backend", args.backend, "--courtyard-shot", shot]
        if args.adapter:
            base.extend(["--adapter", args.adapter])
        for name in (cases if args.matrix else minimal[shot]):
            args.geometry_work = cases[name]
            args.work_budget = 3248 if name == "deferred" else None
            args.work_poll_interval = 2 if name == "deferred" else None
            cmd = [*base, *work_options(args)]
            output = root / (shot + "-" + name)
            output.mkdir()
            directory = output / "deliveries"
            detailed = (args.geometry_work or "").startswith("detailed:")
            if detailed:
                cmd.extend(["--export-detailed", directory])
            with tempfile.TemporaryDirectory() as cwd:
                captured = offscreen(cmd, env, cwd, output, shot, args)
            if captured is None:
                require(args.ctest and not results and not args.adapter, "device unavailable during explicit check")
                return 77
            rgb, evidence = captured
            if name == "direct":
                reference = rgb
                device = evidence["device"]
                if args.adapter:
                    verify_device(device, args.backend, args.adapter)
            require(device == evidence["device"] and reference == rgb, "device or business pixels changed")
            reports = []
            if detailed:
                by_sequence = {str(w["sequence"]) + ".json": w for w in evidence["work"]}
                require({p.name for p in directory.iterdir()} == set(by_sequence),
                        "missing, duplicate or unsolicited export")
                (output / "originals").mkdir()
                for filename, work in by_sequence.items():
                    reports.append(archive(args, output, shot, directory / filename, work, device, reader))
            else:
                # An export request must never silently enable or upgrade an observation.
                invalid = subprocess.run([*cmd, "--export-detailed", directory, "--capture-offscreen",
                                          output / "unexpected.ppm"], capture_output=True, timeout=20)
                require(invalid.returncode == 1 and b"--export-detailed requires" in invalid.stderr,
                        "Viewer accepted export without Detailed")
                require(not directory.exists(), "unrequested export")
            results.append(dict(shot=shot, mode=name, rgb=hashlib.sha256(rgb).hexdigest(),
                                device=device, validation=evidence["validation"],
                                status=[f["geometryWorkStatus"] for f in evidence["frames"]],
                                reports=reports))
    (root / "results.json").write_text(json.dumps(results, indent=2), encoding="utf-8")
    print(f'{len(results)} shots, {sum(len(r["reports"]) for r in results)} relocated deliveries')
    return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("viewer", "tool", "reader"):
        parser.add_argument("--" + name, required=True, type=Path)
    parser.add_argument("--backend", required=True, choices=("vulkan", "d3d12"))
    parser.add_argument("--adapter")
    parser.add_argument("--strict-validation", action="store_true")
    parser.add_argument("--matrix", action="store_true")
    parser.add_argument("--ctest", action="store_true")
    parser.add_argument("--output", type=Path)
    args = parser.parse_args()
    args.viewer, args.tool = args.viewer.resolve(), args.tool.resolve()
    with tempfile.TemporaryDirectory() as temp:
        root = (args.output or Path(temp) / "results").resolve()
        root.mkdir()
        return run(args, root)


if __name__ == "__main__":
    sys.exit(main())
