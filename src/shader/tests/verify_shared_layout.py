import argparse
import json
from pathlib import Path
import re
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


def compile_shader(args, source, output, program, expected=None):
    command = [str(args.shaderc), "--manifest", str(source / "programs.json"), "--program", program,
               "--output-directory", str(output), "--stamp", str(output / "check.stamp"),
               "--configuration", args.configuration, "--include-directory", str(args.shader_include)]
    if args.spirv:
        command.append("--spirv")
    if args.dxil:
        command.append("--dxil")
    diagnostic = run(command, expected)
    if expected is not None and output.exists():
        raise RuntimeError("Failed compilation published shader outputs")
    return diagnostic


def check_entry_selection(args, scratch):
    source = scratch / "entry-selection"
    source.mkdir()
    write(source / "Visibility.slang", """\
[shader("compute")]
[numthreads(4, 1, 1)]
void cull() {}

[shader("compute")]
[numthreads(8, 1, 1)]
void compact() {}
""")
    manifest = {"namespace": "Visibility", "programs": [
        {"name": "Cull", "source": "Visibility.slang", "entryPoints": ["cull"]},
        {"name": "Compact", "source": "Visibility.slang", "entryPoints": ["compact"]},
    ]}
    manifest_path = source / "programs.json"
    write(manifest_path, json.dumps(manifest))
    profiles = []
    if args.spirv:
        profiles.append("spirv_1_6")
    if args.dxil:
        profiles.append("sm_6_6")

    def check_program(program, entry, group_size, output):
        compile_shader(args, source, output, "Visibility::" + program)
        dump = run([str(args.shaderc), "--dump", str(output / (program + ".orsc"))])
        entry_lines = [line for line in dump.splitlines() if line.startswith("[")]
        entries = re.findall(r'^\[\d+\] (\w+) binding=default .* stage=compute entry="(\w+)"'
                             r'.* threads=\((\d+), 1, 1\)$', dump, re.MULTILINE)
        expected = [(profile, entry, str(group_size)) for profile in profiles]
        if "Format version: 1\n" not in dump or entries != expected or len(entry_lines) != len(expected):
            raise RuntimeError(f"Unexpected container for {program}\n{dump}")
        return dict(line.split(": ", 1) for line in dump.splitlines() if ": " in line)

    output = scratch / "entry-programs"
    cull = check_program("Cull", "cull", 4, output)
    compact = check_program("Compact", "compact", 8, output)
    if cull["Program ID"] == compact["Program ID"]:
        raise RuntimeError("Programs selecting different entries need independent IDs")
    manifest["programs"][0]["entryPoints"] = ["compact"]
    write(manifest_path, json.dumps(manifest))
    reselected = check_program("Cull", "compact", 8, scratch / "reselected-entry")
    if (reselected["Program ID"] != cull["Program ID"] or
            reselected["Source hash"] != cull["Source hash"] or
            reselected["Compiler options hash"] == cull["Compiler options hash"]):
        raise RuntimeError("Entry selection should change the compiler options hash")

    program = manifest["programs"][0]
    cases = [
        ("duplicate-stage", ["cull", "compact"], "Duplicate shader entries for the same stage"),
        ("automatic-duplicate-stage", None, "Duplicate shader entries for the same stage"),
        ("missing-entry", ["absent"], "Missing shader entry point 'absent' in program 'Visibility::Cull' variant 'default'"),
    ]
    for case, selected, diagnostic in cases:
        if selected is None:
            program.pop("entryPoints")
        else:
            program["entryPoints"] = selected
        write(manifest_path, json.dumps(manifest))
        compile_shader(args, source, scratch / case, "Visibility::Cull", diagnostic)


def check_constant_tail(args, scratch):
    source = scratch / "constant-tail"
    source.mkdir()
    shutil.copy2(args.source / "SharedLayout.h", source)
    write(source / "Tail.slang", '''\
#include "SharedLayout.h"
ConstantBuffer<ToolchainAbi::Tail> input;
RWStructuredBuffer<float> output;

[shader("compute")]
[numthreads(1, 1, 1)]
void copyTail()
{
    output[0] = input.color.x + input.bias;
}
''')
    manifest = {"namespace": "LayoutTests", "programs": [
        {"name": "Tail", "source": "Tail.slang", "sharedHeaders": ["SharedLayout.h"]}]}
    write(source / "programs.json", json.dumps(manifest))
    output = scratch / "constant-tail-out"
    compile_shader(args, source, output, "LayoutTests::Tail")
    dump = run([str(args.shaderc), "--dump", str(output / "Tail.orsc")])
    if "Layout signature: 0x316b59c70e30ecd7" not in dump.splitlines() or "binding=default" not in dump:
        raise RuntimeError(f"Unexpected constant-tail ABI\n{dump}")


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
    programs = [args.deployment / name for name in ("WriteBuffer.orsc", "DrawTriangle.orsc")]
    layout_signature_offset_v1 = 24
    for index, path in enumerate(programs):
        container = bytearray(path.read_bytes())
        container[layout_signature_offset_v1] ^= 1
        bad = scratch / path.name
        bad.write_bytes(container)
        inputs = programs.copy()
        inputs[index] = bad
        run([args.host, *inputs], "shared data layout signature does not match")


def main():
    parser = argparse.ArgumentParser()
    for name in ("shaderc", "host", "source", "generated", "deployment", "shader-include",
                 "cmake", "scratch"):
        parser.add_argument("--" + name, required=True, type=Path)
    for name in ("generator", "platform", "toolset", "configuration"):
        parser.add_argument("--" + name, required=True)
    parser.add_argument("--spirv", action="store_true")
    parser.add_argument("--dxil", action="store_true")
    args = parser.parse_args()

    # Golden signatures are computed from the declared fixture's offsets, shapes and strides.
    expected = {"WriteBuffer": "0x13127acba7cfbcd4", "DrawTriangle": "0xcf5f8884324e9078"}
    for program, signature in expected.items():
        output = run([str(args.shaderc), "--dump", str(args.deployment / (program + ".orsc"))])
        if "Layout signature: " + signature not in output.splitlines():
            raise RuntimeError(f"{program} expected {signature}\n{output}")
    with tempfile.TemporaryDirectory(prefix="abi-", dir=args.scratch) as directory:
        scratch = Path(directory)
        check_entry_selection(args, scratch)
        check_constant_tail(args, scratch)
        check_duplicate_use_mismatch(args, scratch)
        if args.spirv and args.dxil:
            check_offset_mismatch(args, scratch)
            check_record_stride_mismatch(args, scratch)
        check_variant_mismatch(args, scratch)
        check_cpp_mismatch(args, scratch)
        check_container_mismatch(args, scratch)


if __name__ == "__main__":
    main()
