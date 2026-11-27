import argparse
import json
from pathlib import Path
import shutil
import subprocess
import tempfile


def run(arguments, diagnostic=None):
    result = subprocess.run(arguments, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                            encoding="utf-8", errors="replace", check=False)
    success = result.returncode == 0
    if diagnostic is None:
        if not success:
            raise RuntimeError(result.stdout)
    elif success or diagnostic not in result.stdout:
        raise RuntimeError(f"Expected failure containing {diagnostic!r}\n{result.stdout}")
    return result.stdout


def read(path):
    return path.read_text(encoding="utf-8")


def write(path, text):
    path.write_text(text, encoding="utf-8")


def change(text, old, new):
    if text.count(old) != 1:
        raise RuntimeError(f"Expected one instance of {old!r} in the fixture")
    return text.replace(old, new)


def compile_shader(args, source, output, program, expected):
    command = [str(args.shaderc), "--manifest", str(source / "programs.json"), "--program", program,
               "--output-directory", str(output), "--stamp", str(output / "check.stamp"),
               "--configuration", args.configuration]
    if args.spirv:
        command.append("--spirv")
    if args.dxil:
        command.append("--dxil")
    diagnostic = run(command, expected)
    if output.exists():
        raise RuntimeError("Failed reflection published shader outputs")
    return diagnostic


def check_offset_mismatch(args, scratch):
    source = scratch / "offset"
    source.mkdir()
    shutil.copy2(args.source / "SharedLayout.h", source)
    write(source / "OffsetProbe.slang", """
#include "SharedLayout.h"
namespace ToolchainAbi
{
    [OrigoShared("ToolchainAbi::OffsetProbe")]
    struct OffsetProbe { float values[2]; uint afterArray; };
}
ConstantBuffer<ToolchainAbi::OffsetProbe> input;
[shader("compute")]
[numthreads(1,1,1)]
void offsetProbe() {}
""")
    manifest = {"namespace": "LayoutTests", "programs": [
        {"name": "OffsetProbe", "source": "OffsetProbe.slang", "sharedHeaders": ["SharedLayout.h"]}]}
    write(source / "programs.json", json.dumps(manifest))
    diagnostic = compile_shader(args, source, scratch / "offset-out", "LayoutTests::OffsetProbe",
                                "ToolchainAbi::OffsetProbe.afterArray offset 32 vs 20")
    if "spirv_1_6" not in diagnostic or "sm_6_6" not in diagnostic:
        raise RuntimeError(diagnostic)


def write_compute_probe(source, declarations):
    source.mkdir()
    write(source / "Probe.slang", f"""\
[__AttributeUsage(_AttributeTargets.Struct)]
struct OrigoSharedAttribute {{ string cppType; }};

{declarations}

[shader("compute")]
[numthreads(1, 1, 1)]
void probe() {{}}
""")
    manifest = {"namespace": "LayoutTests", "programs": [
        {"name": "Probe", "source": "Probe.slang"}]}
    write(source / "programs.json", json.dumps(manifest))


def check_duplicate_use_mismatch(args, scratch):
    source = scratch / "duplicate-use"
    write_compute_probe(source, """\
[OrigoShared("LayoutTests::DuplicateValue")]
struct FloatValue { float value; };
[OrigoShared("LayoutTests::DuplicateValue")]
struct UintValue { uint value; };
RWStructuredBuffer<FloatValue> first;
RWStructuredBuffer<UintValue> second;
""")
    diagnostic = compile_shader(args, source, scratch / "duplicate-use-out", "LayoutTests::Probe",
                                "LayoutTests::DuplicateValue.value scalar 1 vs 3")
    if "Shared layout LayoutTests::DuplicateValue (StructuredBuffer) [" not in diagnostic:
        raise RuntimeError(diagnostic)


def check_record_stride_mismatch(args, scratch):
    source = scratch / "record-stride"
    write_compute_probe(source, """\
[OrigoShared("LayoutTests::StrideValue")]
struct StrideValue { float4 color; float bias; };
RWStructuredBuffer<StrideValue> values;
""")
    diagnostic = compile_shader(args, source, scratch / "record-stride-out", "LayoutTests::Probe",
                                "Shared layout mismatch (StructuredBuffer): "
                                "LayoutTests::StrideValue record stride 32 vs 20")
    if "spirv_1_6" not in diagnostic or "sm_6_6" not in diagnostic:
        raise RuntimeError(diagnostic)


def check_variant_mismatch(args, scratch):
    source = scratch / "variant"
    shutil.copytree(args.source, source)
    header = source / "SharedLayout.h"
    write(header, change(read(header), "Transform values[2][2];",
                         "#ifdef ORIGO_SAMPLE_BOOSTED\n"
                         "        Transform values[3][2];\n"
                         "#else\n        Transform values[2][2];\n#endif"))
    diagnostic = compile_shader(args, source, scratch / "variant-out",
                                "ToolchainSample::WriteBuffer",
                                "ToolchainAbi::Nested.values array count 2 vs 3")
    if "variant 'default'" not in diagnostic or "variant 'Boosted'" not in diagnostic:
        raise RuntimeError(diagnostic)


def check_cpp_mismatch(args, scratch):
    source = scratch / "cpp"
    source.mkdir()
    write(source / "SharedLayout.h", change(read(args.source / "SharedLayout.h"),
                                           "::origo::shader::SharedVector<float, 3>",
                                           "::origo::shader::SharedVector<float, 4>"))
    write(source / "main.cpp", '#include "ToolchainSample/WriteBuffer.h"\nint main() {}\n')
    write(source / "CMakeLists.txt", """cmake_minimum_required(VERSION 3.24)
project(SharedLayoutMismatch LANGUAGES CXX)
add_executable(check_layout main.cpp)
target_compile_features(check_layout PRIVATE cxx_std_20)
target_include_directories(check_layout PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}" "${ORIGO_GENERATED}" "${ORIGO_SHADER_INCLUDE}")
""")
    build = scratch / "cpp-build"
    configure = [str(args.cmake), "-S", str(source), "-B", str(build), "-G", args.generator,
                 "-DORIGO_GENERATED=" + str(args.generated),
                 "-DORIGO_SHADER_INCLUDE=" + str(args.shader_include)]
    if args.platform:
        configure += ["-A", args.platform]
    if args.toolset:
        configure += ["-T", args.toolset]
    if args.configuration:
        configure += ["-DCMAKE_CONFIGURATION_TYPES=" + args.configuration]
    run(configure)
    command = [str(args.cmake), "--build", str(build)]
    if args.configuration:
        command += ["--config", args.configuration]
    run(command, "Shared ABI ToolchainAbi::Transform.weight offset")


def check_container_mismatch(args, scratch):
    container = bytearray((args.deployment / "WriteBuffer.orsc").read_bytes())
    # Version 1 stores the little-endian layout signature at byte offset 24.
    layout_signature_offset_v1 = 24
    container[layout_signature_offset_v1] ^= 1
    bad = scratch / "WriteBuffer.orsc"
    bad.write_bytes(container)
    run([str(args.sample), str(bad)], "shared data layout signature does not match")


def main():
    parser = argparse.ArgumentParser()
    for name in ("shaderc", "sample", "source", "generated", "deployment", "shader-include",
                 "cmake", "scratch"):
        parser.add_argument("--" + name, required=True, type=Path)
    for name in ("generator", "platform", "toolset", "configuration"):
        parser.add_argument("--" + name, required=True)
    parser.add_argument("--spirv", action="store_true")
    parser.add_argument("--dxil", action="store_true")
    args = parser.parse_args()

    # Golden signatures are computed from the declared fixture's offsets, shapes and strides.
    expected = {"WriteBuffer": "0xca30f8bb3d0a806a", "DrawTriangle": "0xcf5f8884324e9078"}
    for program, signature in expected.items():
        output = run([str(args.shaderc), "--dump", str(args.deployment / (program + ".orsc"))])
        if "Layout signature: " + signature not in output.splitlines():
            raise RuntimeError(f"{program} expected {signature}\n{output}")
    with tempfile.TemporaryDirectory(prefix="abi-", dir=args.scratch) as directory:
        scratch = Path(directory)
        check_duplicate_use_mismatch(args, scratch)
        if args.spirv and args.dxil:
            check_offset_mismatch(args, scratch)
            check_record_stride_mismatch(args, scratch)
        check_variant_mismatch(args, scratch)
        check_cpp_mismatch(args, scratch)
        check_container_mismatch(args, scratch)


if __name__ == "__main__":
    main()
