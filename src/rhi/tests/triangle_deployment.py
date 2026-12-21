"""Check isolated triangle shader deployments with a decoy in the working directory."""

import argparse
from pathlib import Path
import shutil
import subprocess

from src.rhi.tests import offscreen_recipe as recipe
from src.rhi.tests import readback
from tools.rhi_diagnostics import check_teardown
from tools.vulkan_layers import check_diagnostics


ROOT = Path(__file__).resolve().parents[3]
SHADER = Path("shaders/ToolchainSample/DrawTriangle.orsc")


def other_profile(args, root):
    output = root / "other-profile"
    command = [args.shaderc.resolve(), "--dxil" if args.backend == "vulkan" else "--spirv",
               "--manifest", ROOT / "apps/shader-sample/shaders/programs.json",
               "--include-directory", ROOT / "src/shader/include", "--program", "ToolchainSample::DrawTriangle",
               "--output-directory", output, "--stamp", output / "DrawTriangle.stamp",
               "--configuration", args.configuration]
    result = subprocess.run(command, cwd=root, capture_output=True, timeout=60)
    (root / "shaderc.log").write_bytes(result.stdout + result.stderr)
    if result.returncode:
        raise ValueError(f"Compiling the other profile failed: {result.stderr.decode(errors='replace')}")
    return (output / SHADER.name).read_bytes()


def expect_failure(args, exe, execution, cwd, case, reason):
    unavailable = case == "unavailable"
    backend = args.backend
    if unavailable:
        backend = "d3d12" if backend == "vulkan" else "vulkan"
    cmd = [exe, "--backend", backend]
    if args.adapter:
        cmd.extend(["--adapter", args.adapter])
    _, env = readback.environment(backend, args.strict_validation)
    result = subprocess.run(cmd, cwd=cwd, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=30)
    (cwd / f"{execution}-{case}.log").write_bytes(result.stdout)
    text = result.stdout.decode("utf-8", errors="replace")
    check_teardown(text)
    check_diagnostics(text)
    if unavailable:
        expected = f"DrawTriangle: {backend} is unavailable in this build"
        matched = result.returncode == 2 and readback.PREFIX not in text
    else:
        expected = f"load {SHADER.name}: {reason}"
        matched = result.returncode == 1 and readback.PREFIX + "path " + execution in text
        if args.strict_validation:
            validation = recipe.validation_evidence(backend, text)
            if validation["status"] != "passed":
                raise ValueError(validation["error"])
    if not matched or expected not in text or readback.PREFIX + "frame " in text:
        raise ValueError(f"{execution} {case}: expected '{expected}', exit {result.returncode}: {text[-1200:]}")
    print(f"{execution} {case}: {expected}")


def run(args, root):
    root = root.resolve()
    bin_dir = root / "isolated programs"
    bin_dir.mkdir()
    source = args.manual.resolve().parent
    if args.backend == "d3d12":
        shutil.copytree(source / "D3D12", bin_dir / "D3D12")
    deployed = bin_dir / SHADER
    deployed.parent.mkdir(parents=True)
    programs = {"manual": args.manual}
    if args.graph:
        programs["graph"] = args.graph
    original = (source / SHADER).read_bytes()
    deployed.write_bytes(original)
    # First prove that the isolated programs work with only the intended container.
    for execution, path in programs.items():
        exe = bin_dir / path.name
        shutil.copy2(path, exe)
        capture = argparse.Namespace(output=root / execution, exe=exe, backend=args.backend,
            adapter=args.adapter, ctest=args.ctest and execution == "manual", row_alignment=None,
            strict_validation=args.strict_validation, recipe=recipe.RECIPES / "draw-triangle.json")
        if readback.capture(capture, execution=execution)["status"] == "skipped":
            return readback.NO_ADAPTER

    cwd = root / "working directory"
    (cwd / SHADER).parent.mkdir(parents=True)
    deployed.rename(cwd / SHADER)
    # A basic clear has no sample or shader dependency.
    clear = bin_dir / args.clear.name
    shutil.copy2(args.clear, clear)
    readback.capture(argparse.Namespace(output=root / "clear", exe=clear, backend=args.backend,
        adapter=args.adapter, ctest=False, row_alignment=None, strict_validation=args.strict_validation,
        recipe=recipe.RECIPES / "red-cyan.json"))
    cases = [("missing", None, "cannot open"), ("truncated", original[:4], "container is truncated")]
    if args.shaderc:
        profile = "spirv_1_6" if args.backend == "vulkan" else "sm_6_6"
        cases.append(("wrong-profile", other_profile(args, root),
                      f"{profile} vertex: requested shader entry was not found"))
    if args.check_unavailable:
        cases.append(("unavailable", original, None))
    for case, data, reason in cases:
        if data is not None:
            deployed.write_bytes(data)
        for execution, path in programs.items():
            expect_failure(args, bin_dir / path.name, execution, cwd, case, reason)
    return 0
