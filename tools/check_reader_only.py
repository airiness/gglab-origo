"""Build and test the shader reader without graphics, math or shader compiler dependencies."""

import json
from pathlib import Path
import re
import subprocess
import sys
import tempfile


ROOT = Path(__file__).resolve().parents[1]

REJECT_DEPENDENCIES = """\
macro(reject_reader_dependency method dependency)
    message(FATAL_ERROR "Reader-only requested a dependency: ${method} ${dependency}")
endmacro()
cmake_language(SET_DEPENDENCY_PROVIDER reject_reader_dependency
               SUPPORTED_METHODS FIND_PACKAGE FETCHCONTENT_MAKEAVAILABLE_SERIAL)
"""

# Check direct paths, tool invocations and library flags outside CMake's package APIs.
FORBIDDEN_BUILD_INPUT = re.compile(
    r"""(?<![\w.-])(?:-l)?(?:lib)?(?:src/rhi|src/math|tools/shaderc|_deps|glm|"""
    r"""vulkansdk|vulkan(?:-1|[-_](?:sdk|headers|loader))?|volk|vma|"""
    r"""d3d12(?:core|sdklayers|ma)?|d3dcompiler(?:_\d+)?|dxgi|dxguid|"""
    r"""agility[-_]?sdk|origo-shaderc|slang(?:c|-compiler|-glslang)?|"""
    r"""dxcompiler|dxil|dxc|dxv|glslang(?:validator)?|glslc|spirv[-_](?:tools|headers|val|opt|dis|as))"""
    r"""(?=$|[./\s"':;&,)])"""
)


def read_json(path):
    return json.loads(path.read_text(encoding="utf-8"))


def check_references(references, build):
    for reference in references:
        normalized = reference.replace("\\", "/").lower().replace(ROOT.as_posix().lower(), ".")
        if FORBIDDEN_BUILD_INPUT.search(normalized):
            raise ValueError(f"{build.name}: forbidden dependency in build rule: {reference}")


def check_build_graph(build, executable):
    replies = build / ".cmake/api/v1/reply"
    (index_path,) = replies.glob("index-*.json")
    index = read_json(index_path)
    model = read_json(replies / index["reply"]["codemodel-v2"]["jsonFile"])
    (configuration,) = model["configurations"]
    targets = {target["name"]: target for target in configuration["targets"]}
    required = {executable, "origo_shader"}
    if not required <= targets.keys() <= required | {"origo_core"}:
        raise ValueError(f"{build.name}: unexpected targets {', '.join(sorted(targets))}")

    for target in targets.values():
        details = read_json(replies / target["jsonFile"])
        for group in details.get("compileGroups", []):
            check_references((item["path"] for item in group.get("includes", [])), build)
        # The codemodel exposes link inputs even when the generator uses response files.
        link = details.get("link", {})
        check_references((item["fragment"] for item in link.get("commandFragments", [])), build)

    commands = subprocess.check_output(
        ["ninja", "-C", build, "-t", "commands"], text=True, errors="replace",
    )
    check_references(commands.splitlines(), build)
    print(f"{build.name}: checked build graph ({', '.join(sorted(targets))})", flush=True)


def run_check(source, build, provider, executable, test, option):
    query = build / ".cmake/api/v1/query"
    query.mkdir(parents=True)
    (query / "codemodel-v2").touch()
    subprocess.run(
        ["cmake", "-S", source, "-B", build, "-G", "Ninja",
         "-DCMAKE_BUILD_TYPE=Release", "-DFETCHCONTENT_FULLY_DISCONNECTED=ON",
         f"-DCMAKE_PROJECT_TOP_LEVEL_INCLUDES={provider.as_posix()}",
         "-DORIGO_ENABLE_VULKAN=OFF", "-DORIGO_ENABLE_D3D12=OFF",
         "-DORIGO_BUILD_SANDBOX=OFF", "-DORIGO_BUILD_SHADERC=OFF",
         "-DORIGO_BUILD_SHADER_SAMPLE=OFF", "-DORIGO_SHADER_PROFILES=",
         "-DORIGO_SHADERC_EXECUTABLE=", option],
        check=True,
    )
    check_build_graph(build, executable)
    subprocess.run(["cmake", "--build", build, "--parallel"], check=True)
    subprocess.run(
        ["ctest", "--test-dir", build, "--output-on-failure", "--no-tests=error", "-R", f"^{test}$"],
        check=True,
    )


def main():
    build_root = ROOT / "build"
    build_root.mkdir(exist_ok=True)
    work = Path(tempfile.mkdtemp(prefix="reader-only-", dir=build_root))
    print(f"Reader-only builds: {work}", flush=True)
    provider = work / "RejectDependencies.cmake"
    provider.write_text(REJECT_DEPENDENCIES, encoding="utf-8")
    run_check(ROOT / "apps/shader-sample/tests/consumer", work / "consumer", provider,
              "consumer", "use-container-reader", "-Dconsumer=reader")
    run_check(ROOT, work / "container-tests", provider,
              "origo-shader-container-tests", "origo-shader-container", "-DBUILD_TESTING=ON")


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        sys.exit(f"Reader-only check failed: {error}")
