"""Check the compiled container and inspect native ABI details independently of Slang reflection."""

import argparse
import json
from pathlib import Path
import re
import subprocess
import tempfile


def run(*command, expected_error=None):
    result = subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                            encoding="utf-8", errors="replace", check=False)
    if expected_error is None:
        if result.returncode:
            raise RuntimeError(result.stdout)
    elif result.returncode != 1 or expected_error not in result.stdout:
        raise RuntimeError(f"Expected diagnostic {expected_error!r}\n{result.stdout}")
    return result.stdout


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def check_spirv(binary, validator, disassembler):
    run(validator, "--target-env", "vulkan1.4", binary)
    asm = run(disassembler, binary)
    sets = dict(re.findall(r"OpDecorate (%\S+) DescriptorSet (\d+)", asm))
    bindings = dict(re.findall(r"OpDecorate (%\S+) Binding (\d+)", asm))
    variables = dict(re.findall(r"(%\S+) = OpVariable %\S+ (\w+)", asm))
    require(sets.keys() == bindings.keys(), "Unexpected SPIR-V binding decorations")
    placements = sorted((sets[key], bindings[key], variables[key]) for key in sets)
    require(placements == [("0", "0", "UniformConstant")] + [("0", "2", "StorageBuffer")] * 5
            + [("0", "2", "UniformConstant"), ("1", "0", "Uniform")],
            f"Unexpected SPIR-V bindings: {placements}")
    runtime_arrays = dict(re.findall(r"(%\S+) = OpTypeRuntimeArray (%\S+)", asm))
    pointers = dict(re.findall(r"(%\S+) = OpTypePointer \w+ (%\S+)", asm))
    variable_types = dict(re.findall(r"(%\S+) = OpVariable (%\S+) \w+", asm))
    for slot, instruction in [("0", "OpTypeSampler"), ("2", "OpTypeImage %float 2D")]:
        variable = next(key for key in sets if sets[key] == "0" and bindings[key] == slot
                        and variables[key] == "UniformConstant")
        element = runtime_arrays[pointers[variable_types[variable]]]
        require(f"{element} = {instruction}" in asm, f"Unexpected descriptor type at {slot}")
    require(variables.get("%pushData") == "PushConstant", "Missing Vulkan push block")
    for name, packing in [("PassData", "std140"), ("PushData", "std430")]:
        offsets = re.findall(rf"OpMemberDecorate %BindlessProbeAbi_{name}_{packing} \d+ Offset (\d+)",
                             asm)
        require(offsets == ["0", "4", "8", "12"], f"Unexpected offsets for {name}: {offsets}")
    strides = dict(re.findall(r"OpDecorate (%_runtimearr_\w+) ArrayStride (\d+)", asm))
    for name, stride in [("uint", "4"), ("BindlessProbeAbi_Material_std430", "16"),
                         ("BindlessProbeAbi_Values_std430", "16"),
                         ("BindlessProbeAbi_Record_std430", "32")]:
        require(strides.get(f"%_runtimearr_{name}") == stride, f"Unexpected stride for {name}")
    for capability in ["RuntimeDescriptorArray", "ShaderNonUniform",
                       "SampledImageArrayNonUniformIndexing",
                       "StorageBufferArrayNonUniformIndexing"]:
        require(f"OpCapability {capability}\n" in asm, f"Missing capability {capability}")
    require(re.search(r"OpDecorate %\S+ NonUniform\n", asm), "Missing NonUniform decorations")
    print("SPIR-V validated bindings, push storage, constant offsets, strides and NonUniform")


def check_dxil(binary, dxc, dxv):
    run(dxv, binary)
    asm = run(dxc, "-dumpbin", binary)
    slots = re.findall(r"^;\s+\w+\s+cbuffer\s+NA\s+NA\s+CB\d+\s+(cb\d+,space\d+)\s+1$",
                       asm, re.MULTILINE)
    require(slots == ["cb0,space1", "cb1,space1"], f"Unexpected DXIL bindings: {slots}")
    offsets = re.findall(r"^;\s+uint \w+;\s+; Offset:\s+(\d+)$", asm, re.MULTILINE)
    require(offsets == ["0", "4", "8", "12"] * 2, f"Unexpected DXIL offsets: {offsets}")
    flags = dict((handle, (sampler, nonuniform)) for handle, sampler, nonuniform in re.findall(
        r"(%\d+) = call %dx.types.Handle @dx.op.createHandleFromHeap"
        r"\(i32 218, i32 [^,]+, i1 (\w+), i1 (\w+)\)", asm))
    views = re.findall(
        r"@dx.op.annotateHandle\(i32 216, %dx.types.Handle (%\d+),[^\n]+resource: (\S+)", asm)
    actual = sorted((view, *flags[handle]) for handle, view in views if handle in flags)
    expected = sorted([
        ("StructuredBuffer<stride=4>", "false", "false"),
        ("StructuredBuffer<stride=16>", "false", "false"),
        ("StructuredBuffer<stride=16>", "false", "true"),
        ("Texture2D<4xF32>", "false", "true"),
        ("SamplerState", "true", "true"),
        ("ByteAddressBuffer", "false", "true"),
        ("RWStructuredBuffer<stride=32>", "false", "false"),
    ])
    require(actual == expected, f"Unexpected DXIL descriptor heap accesses: {actual}")
    print("DXIL validated CBVs, constant offsets, descriptor heaps, strides and nonuniform flags")


def check_pipeline_artifact(options, scratch):
    source = Path(options.container).with_name("PipelineStages.orsc")
    dump = run(options.shaderc, "--dump", source, "--extract", scratch)
    vertex = dict(re.findall(r'^\[(\d+)\] (\w+) .* stage=vertex entry="makeVertex" ',
                             dump, re.MULTILINE))
    indices = {profile: index for index, profile in vertex.items()}
    if options.spirv_tools:
        binary = scratch / (indices["spirv_1_6"] + ".spv")
        validator, disassembler = options.spirv_tools
        run(validator, "--target-env", "vulkan1.4", binary)
        asm = run(disassembler, binary)
        require("OpCapability DrawParameters" in asm, "Missing DrawParameters capability")
        builtins = dict(re.findall(r"OpDecorate (%\S+) BuiltIn (\w+)", asm))
        values = {}
        differences = set()
        for line in asm.splitlines():
            instruction = re.match(r"\s*(%\S+) = (Op\w+) %\S+ (%\S+)(?: (%\S+))?", line)
            if instruction:
                result, op, left, right = instruction.groups()
                if op == "OpLoad" and left in builtins:
                    values[result] = builtins[left]
                elif op in ("OpBitcast", "OpCopyObject") and left in values:
                    values[result] = values[left]
                elif op == "OpISub":
                    differences.add((values.get(left), values.get(right)))
        require({("VertexIndex", "BaseVertex"), ("InstanceIndex", "BaseInstance")} <= differences,
                f"Missing relative vertex or instance index in SPIR-V: {differences}")
    if options.dxc_tools:
        binary = scratch / (indices["sm_6_6"] + ".dxil")
        dxc, validator = options.dxc_tools
        run(validator, binary)
        asm = run(dxc, "-dumpbin", binary)
        inputs = dict(re.findall(r"^; SV_(?:Vertex|Instance)ID\s+0\s+x\s+(\d+)\s+(VERTID|INSTID)",
                                 asm, re.MULTILINE))
        reads = re.findall(r"call i32 @dx.op.loadInput.i32\(i32 4, i32 (\d+),", asm)
        require({inputs.get(index) for index in reads} >= {"VERTID", "INSTID"},
                "DXIL did not read both vertex and instance system values")


def check_pass_tail(options, scratch):
    directory = scratch / "pass-tail"
    directory.mkdir()
    manifest = {"namespace": "BindlessProbe", "programs": [{
        "name": "Padded", "source": "Padded.slang", "binding": "bindless",
        "bindlessStructuredTypes": ["uint"], "sharedHeaders": ["PaddedShared.h"]}]}
    (directory / "programs.json").write_text(json.dumps(manifest), encoding="utf-8")
    (directory / "PaddedShared.h").write_text("""
[__AttributeUsage(_AttributeTargets.Struct)] struct OrigoSharedAttribute { string cppType; };
[OrigoShared("Padded")] struct Padded { column_major float4x4 matrix; float weight; };
""", encoding="utf-8")
    (directory / "Padded.slang").write_text("""
#include "PaddedShared.h"
#include "origo/shader/Bindless.slangh"
[[vk::binding(0, 1)]] ConstantBuffer<Padded> passData : register(b0, space1);
[shader("compute")]
[numthreads(1, 1, 1)]
void main() {
    let output = OrigoBindless::ResolveStructuredUavUniform<uint>(1);
    output[0] = asuint(passData.matrix[0][0] + passData.weight);
}
""", encoding="utf-8")
    profiles = (["--spirv"] if options.spirv else []) + (["--dxil"] if options.dxc_tools else [])
    modes = [[profile] for profile in profiles]
    if len(profiles) > 1:
        modes.append(profiles)
    for mode in modes:
        output = directory / "-".join(flag[2:] for flag in mode)
        run(options.shaderc, "--program", "BindlessProbe::Padded", "--manifest",
            directory / "programs.json", "--configuration", "Develop", "--include-directory",
            options.include, "--output-directory", output, "--stamp", output / "Padded.stamp", *mode)
        header = (output / "Padded.h").read_text(encoding="utf-8")
        require("kDefaultComputePassSizeBytes = 80u;" in header, f"Unexpected pass size for {mode}")
        print(f"80-byte matrix and scalar pass block verified for {' '.join(mode)}")


def check_rejections(options, scratch):
    source_dir = Path(__file__).resolve().parent / "shaders"
    manifest = json.loads((source_dir / "programs.json").read_text())
    source = (source_dir / "ReadBindings.slang").read_text() + """
[shader("compute")]
[numthreads(1, 1, 1)]
void otherEntry() {}
"""
    header = (source_dir / "BindlessProbeShared.h").read_text()
    program = manifest["programs"][0]
    manifest["programs"] = [program]
    program["entryPoints"] = ["main"]
    manifest_path = scratch / "programs.json"
    command = [options.shaderc, "--manifest", manifest_path, "--program",
               "BindlessProbe::ReadBindings", "--output-directory", scratch,
               "--stamp", scratch / "probe.stamp", "--configuration", "Develop",
               "--include-directory", options.include]
    command.append("--spirv" if options.spirv else "--dxil")
    manifest_path.write_text(json.dumps(manifest), encoding="utf-8")
    (scratch / "ReadBindings.slang").write_text(source, encoding="utf-8")
    (scratch / "BindlessProbeShared.h").write_text(header, encoding="utf-8")
    run(*command)
    dump = run(options.shaderc, "--dump", scratch / "ReadBindings.orsc")
    entries = [line for line in dump.splitlines() if line.startswith("[")]
    require(len(entries) == 1 and 'stage=compute entry="main"' in entries[0],
            "Bindless explicit selection should emit only the requested entry")

    cases = [
        ("wrong Vulkan slot", source.replace("vk::binding(0, 1)", "vk::binding(2, 1)"),
         header, [], "occupies a binding outside the ABI"),
        ("wrong DXIL slot", source.replace("register(b1, space1)", "register(b2, space1)"),
         header, [], "occupies a binding outside the ABI"),
        ("unexpected resource", source + "\nTexture2D<float4> traditional : register(t0);\n",
         header, [], "Unexpected traditional binding"),
        ("implicit push padding", source, header.replace(
            "output;\n        ORIGO_PROBE_UINT value;\n        ORIGO_PROBE_UINT padding;",
            "output;\n        ORIGO_PROBE_UINT value;\n        uint2 padding;"),
         [], "Bindless push block"),
        ("bare vector structured type", source, header, ["uint4"],
         "Bindless structured type 'uint4' is missing OrigoShared"),
        ("unknown structured type", source, header, ["MissingRecord"], "MissingRecord"),
        ("unmarked structured type", source + "\nstruct Unmarked { uint value; };\n",
         header, ["Unmarked"], "Unmarked"),
        ("structured stride mismatch", source, header.replace("ORIGO_PROBE_UINT4 data;",
                                                               "uint3 data;"),
         [], "structured record stride"),
    ]
    full_types = program["bindlessStructuredTypes"]
    for name, shader_source, shared_header, extra_types, diagnosis in cases:
        program["bindlessStructuredTypes"] = full_types + extra_types
        manifest_path.write_text(json.dumps(manifest), encoding="utf-8")
        (scratch / "ReadBindings.slang").write_text(shader_source, encoding="utf-8")
        (scratch / "BindlessProbeShared.h").write_text(shared_header, encoding="utf-8")
        run(*command, expected_error=diagnosis)
        if extra_types == ["uint4"] and options.spirv and options.dxc_tools:
            run(*command[:-1], "--dxil", expected_error=diagnosis)
        print(f"Rejected {name}")


def check_resource_uses(options, scratch):
    profiles = []
    if options.spirv:
        profiles.append("--spirv")
    if options.dxc_tools:
        profiles.append("--dxil")
    command = [options.shaderc, "--program", "BindlessProbe::ResourceUses",
               "--configuration", "Develop", "--include-directory", options.include]
    helper = '#include "origo/shader/Bindless.slangh"\nusing namespace OrigoBindless;\n'
    cases = [
        ("storage image", """
[shader("compute")]
[numthreads(1, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    let image = *DescriptorHandle<RWTexture2D<float4>>(uint2(1, 0));
    image[id.xy] = float4(1, 0, 0, 1);
}
""", [], "Resource type is outside the bindless v1 ABI"),
        ("vertex UAV write", """
[shader("vertex")]
float4 main(uint vertex : SV_VertexID) : SV_Position
{
    let output = ResolveStructuredUavUniform<uint>(1);
    output[vertex] = vertex + 1;
    return float4(float(vertex), 0, 0, 1);
}
""", ["uint"], "Bindless structured UAV access requires a compute entry"),
        ("unlisted structured record", """
struct Payload { uint3 words; };

[shader("compute")]
[numthreads(1, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    let input = ResolveStructuredBufferUniform<Payload>(1);
    let output = ResolveStructuredUavUniform<uint>(2);
    output[id.x] = input[id.x + 1].words.x;
}
""", ["uint"], "Bindless structured record 'Payload' is missing from bindlessStructuredTypes"),
        ("uint-only without a shared header", """
[shader("vertex")]
float4 draw(uint vertex : SV_VertexID) : SV_Position
{
    let input = ResolveStructuredBufferUniform<uint>(1);
    return float4(float(input[vertex]), 0, 0, 1);
}

[shader("fragment")]
float4 color() : SV_Target
{
    return float4(1, 0, 0, 1);
}

[shader("compute")]
[numthreads(1, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    let input = ResolveStructuredBufferUniform<uint>(1);
    let output = ResolveStructuredUavUniform<uint>(2);
    output[id.x] = input[id.x + 1];
}
""", ["uint"], None),
    ]
    for index, (name, source, types, diagnosis) in enumerate(cases):
        directory = scratch / f"resource-uses-{index}"
        directory.mkdir()
        manifest_path = directory / "programs.json"
        manifest_path.write_text(json.dumps({
            "namespace": "BindlessProbe",
            "programs": [{"name": "ResourceUses", "source": "ResourceUses.slang",
                          "binding": "bindless", "bindlessStructuredTypes": types}],
        }), encoding="utf-8")
        (directory / "ResourceUses.slang").write_text(helper + source, encoding="utf-8")
        compile_args = [*command, "--manifest", manifest_path, "--output-directory", directory,
                        "--stamp", directory / "ResourceUses.stamp"]
        container = directory / "ResourceUses.orsc"
        if diagnosis:
            for profile in profiles:
                run(*compile_args, profile, expected_error=diagnosis)
                require(not container.exists(), f"Signed rejected program {name}")
                print(f"Rejected {name} ({profile})")
        else:
            run(*compile_args, *profiles)
            dump = run(options.shaderc, "--dump", container)
            for stage in ("vertex", "fragment", "compute"):
                require(dump.count(f" stage={stage} ") == len(profiles),
                        f"Missing uint-only {stage} code")
            header = (directory / "ResourceUses.h").read_text(encoding="utf-8")
            require("sizeof(std::uint32_t) == 4" in header, "Missing uint stride assertion")
            print(f"Accepted {name}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--shaderc", required=True)
    parser.add_argument("--container", required=True)
    parser.add_argument("--include", required=True)
    parser.add_argument("--scratch", required=True, type=Path)
    parser.add_argument("--spirv", action="store_true")
    parser.add_argument("--spirv-tools", nargs=2, metavar=("VAL", "DIS"))
    parser.add_argument("--dxc-tools", nargs=2, metavar=("DXC", "DXV"))
    options = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="abi-", dir=options.scratch) as tmp:
        scratch = Path(tmp)
        dump = run(options.shaderc, "--dump", options.container, "--extract", scratch)
        require("Format version: 1\n" in dump, "Unexpected container version")
        entries = re.findall(r"^\[\d+\] (\w+) binding=([\w-]+) .* stage=compute .+ threads=\(4, 1, 1\)$",
                             dump, re.MULTILINE)
        expected = []
        if options.spirv:
            expected.append(("spirv_1_6", "vulkan-mutable-v1"))
            if options.spirv_tools:
                check_spirv(scratch / "0.spv", *options.spirv_tools)
            else:
                print("SPIR-V tools unavailable, checked the container key")
        if options.dxc_tools:
            expected.append(("sm_6_6", "d3d12-direct-v1"))
            check_dxil(scratch / ("1.dxil" if options.spirv else "0.dxil"), *options.dxc_tools)
        require(entries == expected, f"Unexpected container keys: {entries}")
        check_pipeline_artifact(options, scratch)
        check_pass_tail(options, scratch)
        check_rejections(options, scratch)
        check_resource_uses(options, scratch)


if __name__ == "__main__":
    main()
