"""Build isolated, layout-compatible work kernels for negative integration tests."""

from pathlib import Path
import shutil
import subprocess
import sys
import tempfile


RENDER = Path(__file__).resolve().parents[2]

# Keep the bucket self-consistent: Finalize must see the actual reservation count.
FAULTS = {
    "missing-pass": (
        "InterlockedAdd(counts[0].passedInstances, 1);",
        "InterlockedAdd(counts[0].passedInstances, slot == 0 ? 0u : 1u);",
    ),
    "missing-section": (
        "let n = geometry.sectionCount;",
        "let n = geometry.sectionCount - (slot == 1 && geometry.sectionCount > 1 ? 1u : 0u);",
    ),
    "skip-slot-zero": (
        "if (decision == ObjectFrustum::Decision.Reject)",
        "if (slot == 0 || decision == ObjectFrustum::Decision.Reject)",
    ),
}


def compile_variant(shaderc, backend, configuration, output, filename, original, replacement):
    inputs = shutil.copytree(RENDER / "shaders", output / "input")
    source = inputs / filename
    program = source.stem
    text = source.read_text(encoding="utf-8")
    if text.count(original) != 1:
        raise ValueError(f"Expected one injection site in {source.name}")
    source.write_bytes(text.replace(original, replacement).encode("utf-8"))
    target = {"vulkan": "--spirv", "d3d12": "--dxil"}[backend]
    subprocess.run([shaderc, target, "--manifest", inputs / "programs.json",
                    "--include-directory", RENDER.parent / "shader/include",
                    "--program", f"SceneShaders::{program}", "--configuration", configuration,
                    "--output-directory", output, "--stamp", output / f"{program}.stamp"],
                   check=True, timeout=30)
    return output / f"{program}.orsc"


def compile_invalid_append(shaderc, backend, configuration, fault, scratch):
    return compile_variant(shaderc, backend, configuration, scratch / fault,
                           "AppendWork.slangh", *FAULTS[fault])


def check_visibility(shaderc, config, executable, backend, shaders):
    # Both faults preserve Success, every item key and all counts.
    with tempfile.TemporaryDirectory(prefix="origo-invalid-visibility-") as scratch:
        root = Path(scratch)
        isolated = shutil.copytree(shaders, root / "scene")
        site = "query.check.status = status;"
        # Keep section <= mapSlot < M so the independent reference must catch the wrong map.
        for field, change in (("mapSlot", "query.check.mapSlot = view.scene.materialMapCapacity - 1;"),
                              ("worldPosition", "query.check.worldPosition.x += 5;")):
            program = compile_variant(shaderc, backend, config, root / field, "ConsumeWork.slang",
                                      site, change + "\n    " + site)
            shutil.copyfile(program, isolated / program.name)
            result = subprocess.run([executable, "geometry-" + backend, isolated],
                                    timeout=45, stderr=subprocess.PIPE, text=True, errors="replace")
            print(result.stderr, end="")
            if result.returncode != 1 or "Sequence 2 check[" not in result.stderr or f"].{field}:" not in result.stderr:
                raise RuntimeError(f"Expected rejection of {field} in the delayed observation")


def check_consumer(shaderc, config, executable, backend, shaders):
    # First confirm that a single bad query is delivered with complete evidence.
    with tempfile.TemporaryDirectory(prefix="origo-invalid-consumer-") as scratch:
        root = Path(scratch)
        query = "status = ReadWorkTriangle(storage, item.sectionIndex, query);"
        bad_section = ("uint section = item.instanceSlot == 1 && item.sectionIndex == 4"
                       " ? query.directory.description.sectionCount : item.sectionIndex;\n"
                       "        status = ReadWorkTriangle(storage, section, query);")
        consumer = compile_variant(shaderc, backend, config, root / "section",
                                   "ConsumeWork.slang", query, bad_section)
        subprocess.run([executable, backend, shaders, "--invalid-consumer", consumer],
                       timeout=45, check=True)

        def expect_rejection(directory, kernel, diagnostic):
            result = subprocess.run([executable, backend, directory, "--invalid-consumer", kernel],
                                    timeout=45, stderr=subprocess.PIPE)
            if result.returncode != 1 or diagnostic not in result.stderr:
                raise RuntimeError(f"Expected {diagnostic!r}, got {result.returncode}: {result.stderr!r}")
            print(f"Detected mixed observation corruption: {result.stderr!r}")

        corrupted = compile_variant(shaderc, backend, config, root / "maps",
                                    "ConsumeWork.slang", query, bad_section + "\n        query.check.mapSlot = 0;")
        expect_rejection(shaders, corrupted, b".mapSlot:")
        fixed = compile_variant(shaderc, backend, config, root / "fallback",
                                "BuildFixedWork.slangh", "if (decision == ObjectFrustum::Decision.Reject)",
                                "if (decision != ObjectFrustum::Decision.Keep)")
        isolated = shutil.copytree(shaders, root / "scene")
        shutil.copyfile(fixed, isolated / fixed.name)
        expect_rejection(isolated, consumer, b"False cull:")


if __name__ == "__main__":
    if sys.argv[1] == "--visibility":
        check_visibility(*sys.argv[2:])
    else:
        check_consumer(*sys.argv[1:])
