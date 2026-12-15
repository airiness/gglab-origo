"""Build isolated, layout-compatible Append programs for negative integration tests."""

from pathlib import Path
import shutil
import subprocess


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


def compile_invalid_append(shaderc, backend, configuration, fault, scratch):
    output = scratch / fault
    inputs = shutil.copytree(RENDER / "shaders", output / "input")
    source = inputs / "AppendWork.slangh"
    text = source.read_text(encoding="utf-8")
    original, replacement = FAULTS[fault]
    if text.count(original) != 1:
        raise ValueError(f"{fault}: expected one injection site in {source.name}")
    source.write_bytes(text.replace(original, replacement).encode("utf-8"))
    target = {"vulkan": "--spirv", "d3d12": "--dxil"}[backend]
    subprocess.run([shaderc, target, "--manifest", inputs / "programs.json",
                    "--include-directory", RENDER.parent / "shader/include",
                    "--program", "SceneShaders::AppendWork", "--configuration", configuration,
                    "--output-directory", output, "--stamp", output / "AppendWork.stamp"],
                   check=True, timeout=30)
    return output / "AppendWork.orsc"
