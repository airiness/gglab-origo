"""Exercise missing generated shader outputs in an isolated Visual Studio build."""

import argparse
import hashlib
import json
from pathlib import Path
import re
import shutil
import subprocess
import tempfile


def run(command, log):
    result = subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                            encoding="utf-8", errors="replace", check=False)
    log.write_text(result.stdout, encoding="utf-8")
    if result.returncode:
        raise RuntimeError(result.stdout)
    return result.stdout


def snapshot(paths):
    return {name: {"sha256": hashlib.sha256(path.read_bytes()).hexdigest(),
                   "mtime_ns": path.stat().st_mtime_ns}
            for name, path in paths.items()}


def actions(log):
    return (re.findall(r"Compiling ToolchainSample::(\w+) shader", log),
            re.findall(r"Deploying ToolchainSample::(\w+)\.orsc", log))


def recover(program, extension, paths, command, logs):
    filename = f"{program}.{extension}"
    missing = paths[filename]
    before = snapshot(paths)
    with tempfile.TemporaryDirectory(dir=logs) as directory:
        backup = Path(directory) / filename
        shutil.copy2(missing, backup)
        missing.unlink()
        try:
            stamp = paths[f"{program}.stamp"]
            if stamp.stat().st_mtime_ns != before[f"{program}.stamp"]["mtime_ns"]:
                raise RuntimeError("The completed stamp changed before the recovery build")
            recovered = run(command, logs / f"recover-{filename}.log")
        finally:
            if not missing.exists():
                shutil.copy2(backup, missing)

    after = snapshot(paths)
    compile_programs = [] if extension == "deployed" else [program]
    if actions(recovered) != (compile_programs, [program]):
        raise RuntimeError(recovered)
    for name, state in before.items():
        if name != "host" and after[name]["sha256"] != state["sha256"]:
            raise RuntimeError(f"Recovery changed the contents of {name}")
        unaffected = (extension == "deployed" and name != filename
                      or name != "host" and not name.startswith(program + ".")
                      or extension == "orsc" and name in ("host", f"{program}.h"))
        if unaffected and after[name] != state:
            raise RuntimeError(f"Recovery changed the timestamp of {name}")
    if compile_programs and after[f"{program}.stamp"] == before[f"{program}.stamp"]:
        raise RuntimeError("The shader compile did not refresh its stamp")
    run([paths["host"], paths["WriteBuffer.deployed"], paths["DrawTriangle.deployed"]],
        logs / f"host-after-{filename}.log")
    noop = run(command, logs / f"noop-after-{filename}.log")
    if actions(noop) != ([], []) or snapshot(paths) != after:
        raise RuntimeError(noop)
    print(f"{filename}: recovered original bytes and passed the following no-op build")
    return {"before": before, "after": after, "actions": actions(recovered), "noop_actions": actions(noop)}


def check_manifest(args, logs, compiler, generator, platform, profiles):
    # Exercise changes within one manifest without modifying the checkout.
    root = Path(__file__).resolve().parents[3]
    with tempfile.TemporaryDirectory(dir=logs) as directory:
        source = Path(directory)
        build = source / "build"
        assets = source / "shaders"
        shutil.copytree(root / "src/shader/tests/shaders", assets, ignore=shutil.ignore_patterns("CMakeLists.txt"))
        triangle = root / "src/rhi/tests/triangle/shaders"
        shutil.copy2(triangle / "DrawTriangle.slang", assets)
        manifest = assets / "programs.json"
        programs = json.loads(manifest.read_text(encoding="utf-8"))
        (source / "CMakeLists.txt").write_text("""cmake_minimum_required(VERSION 3.24)
project(ShaderDependencies LANGUAGES CXX)
add_subdirectory("${ORIGO_ROOT}" origo)
add_library(fixture INTERFACE)
origo_add_shaders(fixture MANIFEST shaders/programs.json)
""", encoding="utf-8")
        alternate = "Release" if args.configuration != "Release" else "Debug"
        run([args.cmake, "-S", source, "-B", build, "-G", generator, "-A", platform,
             "-DORIGO_ROOT=" + root.as_posix(), "-DORIGO_ENABLE_VULKAN=OFF", "-DORIGO_ENABLE_D3D12=OFF",
             "-DORIGO_SHADERC_EXECUTABLE=" + compiler, "-DORIGO_SHADER_PROFILES=" + profiles,
             "-DCMAKE_CONFIGURATION_TYPES=" + args.configuration + ";" + alternate], logs / "configure.log")

        def compile_fixture(name, expected, config=args.configuration):
            log = run([args.cmake, "--build", build, "--config", config, "--target", "fixture"],
                      logs / f"{name}.log")
            compiled, deployed = actions(log)
            if sorted(compiled) != sorted(expected) or sorted(deployed) != sorted(expected):
                raise RuntimeError(log)

        compile_fixture("initial", ["WriteBuffer"])
        programs["programs"].extend(json.loads((triangle / "programs.json").read_text(encoding="utf-8"))["programs"])
        manifest.write_text(json.dumps(programs), encoding="utf-8")
        compile_fixture("add-program", ["WriteBuffer", "DrawTriangle"])
        output = build / args.configuration / "ToolchainSample"
        generated = build / "generated/fixture" / args.configuration / "ToolchainSample"
        paths = {str(path): path for folder in (output, generated) for path in folder.glob("*") if path.is_file()}
        before = snapshot(paths)
        compile_fixture("alternate", ["WriteBuffer", "DrawTriangle"], alternate)
        if before != snapshot(paths):
            raise RuntimeError("Building the other configuration changed the first one")
        for filename, old, new in (("sample_value.slang", "index * kSampleMultiplier", "index * 9"),
                                   ("sample_boost.slangh", "= 11;", "= 19;")):
            include = assets / filename
            text = include.read_text(encoding="utf-8")
            if text.count(old) != 1:
                raise RuntimeError(f"Missing input in {filename}")
            include.write_text(text.replace(old, new), encoding="utf-8")
            compile_fixture(filename, ["WriteBuffer"])
            after = snapshot(paths)
            if any(state != after[p] for p, state in before.items() if "DrawTriangle." in p):
                raise RuntimeError("An unrelated triangle output changed")
            compute = str(output / "WriteBuffer.orsc")
            if after[compute]["sha256"] == before[compute]["sha256"]:
                raise RuntimeError(f"No change to deployed compute shader after {filename}")
            before = after
        programs["programs"].pop()
        manifest.write_text(json.dumps(programs), encoding="utf-8")
        compile_fixture("remove-program", ["WriteBuffer"])
        (assets / "DrawTriangle.slang").write_text("invalid shader", encoding="utf-8")
        compile_fixture("removed-source", [])
        print("Manifest edits, per-program dependencies and configuration isolation passed")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("build_directory", type=Path)
    parser.add_argument("--configuration", default="Develop")
    parser.add_argument("--cmake", default="cmake")
    args = parser.parse_args()

    build = args.build_directory.resolve()
    logs = build / "shader-recovery-evidence" / args.configuration
    logs.mkdir(parents=True, exist_ok=True)
    inputs = build / "src/shader/tests" / f"recovery-{args.configuration}.txt"
    host, compute, graphics, deployment, compiler, generator, platform, profiles = (
        inputs.read_text(encoding="utf-8").splitlines())
    paths = {"host": Path(host)}
    programs = {"WriteBuffer": Path(compute), "DrawTriangle": Path(graphics)}
    for program, generated in programs.items():
        for extension in ("stamp", "h", "orsc", "d"):
            name = f"{program}.{extension}"
            paths[name] = generated / name
        paths[f"{program}.deployed"] = Path(deployment) / f"{program}.orsc"

    command = [args.cmake, "--build", build, "--config", args.configuration,
               "--target", "origo-shader-toolchain-tests", "--parallel", "3"]
    run(command, logs / "baseline.log")
    evidence = {}
    for program in programs:
        for extension in ("orsc", "h", "deployed"):
            evidence[f"{program}.{extension}"] = recover(program, extension, paths, command, logs)
    check_manifest(args, logs, compiler, generator, platform, profiles)
    (logs / "evidence.json").write_text(json.dumps(evidence, indent=2) + "\n", encoding="utf-8")


if __name__ == "__main__":
    main()
