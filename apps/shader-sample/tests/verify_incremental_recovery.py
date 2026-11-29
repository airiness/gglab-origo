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


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build_directory", type=Path)
    parser.add_argument("--configuration", default="Develop")
    parser.add_argument("--cmake", default="cmake")
    args = parser.parse_args()

    build = args.build_directory.resolve()
    logs = build / "shader-recovery-evidence"
    logs.mkdir(exist_ok=True)
    app = build / "apps/shader-sample"
    generated = app / "generated/origo-toolchain-sample-shaders" / args.configuration / "ToolchainSample"
    runtime = app / "run" / args.configuration
    deployment = runtime / "shaders/ToolchainSample"
    paths = {"host": runtime / "origo-shader-sample.exe"}
    for program in ("DrawTriangle", "WriteBuffer"):
        for extension in ("stamp", "h", "orsc", "d"):
            name = f"{program}.{extension}"
            paths[name] = generated / name
        paths[f"{program}.deployed"] = deployment / f"{program}.orsc"

    command = [args.cmake, "--build", build, "--config", args.configuration,
               "--target", "origo-shader-sample", "--parallel", "3"]
    run(command, logs / "baseline.log")
    evidence = {}
    for extension in ("orsc", "h"):
        filename = f"WriteBuffer.{extension}"
        missing = paths[filename]
        before = snapshot(paths)
        with tempfile.TemporaryDirectory(dir=logs) as directory:
            backup = Path(directory) / filename
            shutil.copy2(missing, backup)
            missing.unlink()
            try:
                stamp = paths["WriteBuffer.stamp"]
                if stamp.stat().st_mtime_ns != before["WriteBuffer.stamp"]["mtime_ns"]:
                    raise RuntimeError("The completed stamp changed before the recovery build")
                recovered = run(command, logs / f"recover-{extension}.log")
            finally:
                if not missing.exists():
                    shutil.copy2(backup, missing)

        after = snapshot(paths)
        if actions(recovered) != (["WriteBuffer"], ["WriteBuffer"]):
            raise RuntimeError(recovered)
        for name, state in before.items():
            if name != "host" and after[name]["sha256"] != state["sha256"]:
                raise RuntimeError(f"Recovery changed the contents of {name}")
            unaffected = name.startswith("DrawTriangle.") or (
                extension == "orsc" and name in ("host", "WriteBuffer.h"))
            if unaffected and after[name] != state:
                raise RuntimeError(f"Recovery changed the timestamp of {name}")
        if after["WriteBuffer.stamp"] == before["WriteBuffer.stamp"]:
            raise RuntimeError("The shader compile did not refresh its stamp")
        run([paths["host"]], logs / f"sample-after-{extension}.log")
        noop = run(command, logs / f"noop-after-{extension}.log")
        if actions(noop) != ([], []) or snapshot(paths) != after:
            raise RuntimeError(noop)
        evidence[filename] = {"before": before, "after": after, "actions": actions(recovered),
                              "noop_actions": actions(noop)}
        print(f"{filename}: recovered original bytes and passed the following no-op build")

    (logs / "evidence.json").write_text(json.dumps(evidence, indent=2) + "\n", encoding="utf-8")


if __name__ == "__main__":
    main()
