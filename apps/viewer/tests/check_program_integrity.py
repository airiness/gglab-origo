"""Verify Viewer publication using private copies of this build's programs and records."""

import hashlib
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def run(args, error=None):
    result = subprocess.run(args, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=20)
    if error is None:
        require(result.returncode == 0, result.stdout)
    else:
        require(result.returncode != 0 and error.encode() in result.stdout, result.stdout)


def replace(path, data):
    before = path.stat()
    path.write_bytes(data)
    os.utime(path, ns=(before.st_atime_ns, before.st_mtime_ns))
    require(path.stat().st_mtime_ns == before.st_mtime_ns, path)


def check(root, cmake, deploy, tool, generated, digests):
    source, records, launch = root / "source", root / "digests", root / "launch"
    source.mkdir()
    records.mkdir()
    manifest = root / "ViewerPrograms.h"
    programs = ("MeshVisibility", "ResolveVisibility")
    for program in programs:
        name = program + ".orsc"
        digest = program + ".sha256"
        shutil.copy2(generated / name, source)
        shutil.copy2(digests / digest, records)
        require(hashlib.sha256((source / name).read_bytes()).hexdigest()
                == (records / digest).read_text(encoding="ascii"), name)

    script = Path(__file__).resolve().parents[1] / "ViewerPrograms.cmake"
    publish = [cmake, f"-DTOOL={tool}", f"-DSOURCE={source}", f"-DDESTINATION={launch}",
               f"-DDIGEST_DIRECTORY={records}", f"-DDEPLOY={deploy}", f"-DMANIFEST={manifest}",
               "-DPROGRAMS=" + ";".join(programs), "-P", script]
    run(publish)
    header = manifest.read_bytes()
    path = source / "ResolveVisibility.orsc"
    output = launch / path.name
    digest = records / "ResolveVisibility.sha256"
    original = path.read_bytes()
    recorded = digest.read_bytes()
    damaged = original[:-1] + bytes([original[-1] ^ 1])
    wrong = (source / "MeshVisibility.orsc").read_bytes()
    require(output.read_bytes() == original and header, "incomplete deployment")
    snapshot = [p.stat().st_mtime_ns for p in (manifest, output)]
    run(publish)
    require([p.stat().st_mtime_ns for p in (manifest, output)] == snapshot, "rewrote valid outputs")

    for replacement in (damaged, wrong):
        replace(path, replacement)
        run(publish, "Shader digest mismatch")
        require(output.read_bytes() == original and manifest.read_bytes() == header
                and digest.read_bytes() == recorded, "accepted damaged generator output")
        # Exercise the final copy guard separately from the whole-set preflight.
        run([cmake, f"-DINPUT={path}", f"-DOUTPUT={output}", f"-DDIGEST={digest}",
             "-P", deploy], "Shader digest mismatch")
        require(output.read_bytes() == original, "replaced a good launch program")
        replace(path, original)
        replace(output, replacement)
        run(publish)
        require(output.read_bytes() == original and manifest.read_bytes() == header,
                "did not restore the original program and manifest")

    replace(digest, b"")
    run(publish, "Shader digest mismatch")
    digest.unlink()
    run(publish, "ResolveVisibility.sha256")
    require(not digest.exists(), "deployment recreated its own trust record")
    digest.write_bytes(recorded)
    output.unlink()
    (launch / (path.name + ".tmp")).write_bytes(damaged)
    run(publish)
    require(output.read_bytes() == original and manifest.read_bytes() == header,
            "stale staging file survived recovery")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as temp:
        check(Path(temp), *map(Path, sys.argv[1:]))
