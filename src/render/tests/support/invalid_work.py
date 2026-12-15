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


if __name__ == "__main__":
    shaderc, config, executable, backend, shaders = sys.argv[1:]
    # Change one consumer input, never its output or the geometry visible to direct draws.
    with tempfile.TemporaryDirectory(prefix="origo-invalid-consumer-") as scratch:
        consumer = compile_variant(
            shaderc, backend, config, Path(scratch), "ConsumeWork.slang",
            "status = ReadWorkTriangle(storage, item.sectionIndex, query);",
            "uint section = item.instanceSlot == 1 && item.sectionIndex == 4"
            " ? query.directory.description.sectionCount : item.sectionIndex;\n"
            "        status = ReadWorkTriangle(storage, section, query);")
        sys.exit(subprocess.run([executable, backend, shaders, "--invalid-consumer", consumer],
                                timeout=45).returncode)
