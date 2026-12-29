"""Check mesh artifacts with the public compiler and reader, without a device."""

import argparse
import json
from pathlib import Path
import re
import shutil
import struct
import tempfile

from verify_shared_layout import compile_shader, read, run, write


SOURCE = """\
struct Vertex
{
    float4 position : SV_Position;
};

[shader("mesh")]
[numthreads(THREADS, 1, 1)]
[outputtopology("triangle")]
void emitMesh(out vertices Vertex verts[4], out indices uint3 tris[2])
{
    SetMeshOutputCounts(3, 1);
    float x = VALUE;
    verts[0].position = float4(x, 0, 0, 1);
    verts[1].position = float4(0, 1, 0, 1);
    verts[2].position = float4(1, 0, 0, 1);
    tris[0] = uint3(0, 1, 2);
}

[shader("fragment")]
float4 shade() : SV_Target { return float4(1, 0, 0, 1); }

[shader("fragment")]
float4 alternate() : SV_Target { return float4(0, 1, 0, 1); }

[shader("vertex")]
float4 control() : SV_Position { return float4(0, 0, 0, 1); }

[shader("compute")]
[numthreads(1, 1, 1)]
void prepare() {}
"""

BOUND = """\
#include "SharedLayout.h"
#include "origo/shader/Bindless.slangh"
[[vk::binding(0, 1)]]
ConstantBuffer<ToolchainAbi::Transform> transform : register(b0, space1);
[[vk::push_constant]]
ConstantBuffer<ToolchainAbi::WriteBufferIndices> indices : register(b1, space1);
"""


def fits_reference(group):
    # Frozen RTX 3060 mesh limits. No platform or adapter policy in the compiler.
    max_axis = (128, 128, 128)
    max_invocations = 128
    return (all(0 < size <= cap for size, cap in zip(group, max_axis))
            and group[0] * group[1] * group[2] <= max_invocations)


def payload_stage(code, spirv):
    # Read the target's own stage tag independently of the container directory.
    if len(code) % 4 or len(code) < 32:
        raise RuntimeError("Incomplete shader payload")
    words = struct.unpack(f"<{len(code) // 4}I", code)
    stages = []
    if spirv:
        if words[0] != 0x07230203:
            raise RuntimeError("Expected SPIR-V")
        offset = 5  # SPIR-V header words
        while offset < len(words):
            length, opcode = divmod(words[offset], 1 << 16)
            if length == 0 or length > len(words) - offset:
                raise RuntimeError("Invalid SPIR-V instruction")
            if opcode == 15 and length >= 4:  # OpEntryPoint, Fragment or MeshEXT
                stages.append({4: "fragment", 5365: "mesh"}.get(words[offset + 1]))
            offset += length
    else:
        # A DXBC container stores byte offsets to parts after the part count.
        if code[:4] != b"DXBC" or words[6] != len(code) or words[7] > len(words) - 8:
            raise RuntimeError("Invalid DXIL container")
        for offset in words[8:8 + words[7]]:
            if code[offset:offset + 4] == b"DXIL":
                # The high word of DxilProgramHeader.ProgramVersion is ShaderKind.
                version, = struct.unpack_from("<I", code, offset + 8)
                stages.append({0: "fragment", 13: "mesh"}.get(version >> 16))
    if len(stages) != 1 or not stages[0]:
        raise RuntimeError("Expected a single mesh or fragment payload")
    return stages[0]


def verify_stages(payloads, spirv):
    actual = [payload_stage(code, spirv) for code in payloads]
    if actual != ["fragment", "mesh"]:
        raise RuntimeError(f"Unexpected bytecode stages: {actual}")


def verify_output(args, output, threads, bound, expected_fit):
    artifact = output / "Sample.orsc"
    dump = run([args.shaderc, "--dump", artifact, "--extract", output / "code"])
    if "Format version: 2" not in dump.splitlines():
        raise RuntimeError(dump)
    lines = [line for line in dump.splitlines() if line.startswith("[")]
    if len(lines) != 2:
        raise RuntimeError(dump)
    profile = "spirv_1_6" if args.spirv else "sm_6_6"
    binding = ("vulkan-mutable-v1" if args.spirv else "d3d12-direct-v1") if bound else "default"
    sizes = "passBytes=80 pushBytes=16" if bound else "passBytes=0 pushBytes=0"
    payloads = []
    for index, stage, entry in [(0, "fragment", "shade"), (1, "mesh", "emitMesh")]:
        line = lines[index]
        if (f"{profile} binding={binding} " not in line or not line.endswith(sizes)
                or f'stage={stage} entry="{entry}"' not in line):
            raise RuntimeError(dump)
        suffix = "spv" if args.spirv else "dxil"
        payloads.append((output / "code" / f"{index}.{suffix}").read_bytes())
    verify_stages(payloads, args.spirv)
    if not bound:
        try:
            verify_stages(reversed(payloads), args.spirv)
        except RuntimeError as error:
            if str(error) != "Unexpected bytecode stages: ['mesh', 'fragment']":
                raise
            print(profile, "rejected swapped stages")
        else:
            raise RuntimeError("Same-profile bytecode swap went undetected")
        verify_stages(payloads, args.spirv)
    # The declared bounds must survive even though the shader emits just one triangle.
    match = re.search(r"threads=\((\d+), (\d+), (\d+)\) maxVertices=4 maxPrimitives=2 ", lines[1])
    if not match or "threads=" in lines[0]:
        raise RuntimeError(dump)
    group = tuple(map(int, match.groups()))
    if group != (threads, 1, 1) or fits_reference(group) != expected_fit:
        raise RuntimeError(f"Unexpected mesh group or device model verdict: {group}")
    if bound:
        header = read(output / "Sample.h")
        for stage in ("Fragment", "Mesh"):
            for slot, size in (("Pass", 80), ("Push", 16)):
                if f"kDefault{stage}{slot}SizeBytes = {size}u;" not in header:
                    raise RuntimeError("Missing generated block size")
    print(profile, binding, group, "fits reference:", expected_fit)
    return artifact.read_bytes()


def verify_profile(args, scratch):
    source = scratch / "input"
    source.mkdir()
    shutil.copy2(args.source / "SharedLayout.h", source)
    entries = ["emitMesh", "shade"]
    program = {"name": "Sample", "source": "Sample.slang", "entryPoints": entries}

    def compile_case(name, diagnostic=None):
        write(source / "programs.json", json.dumps({"namespace": "Probe", "programs": [program]}))
        output = scratch / name
        compile_shader(args, source, output, "Probe::Sample", diagnostic)
        return output

    shader = source / "Sample.slang"
    write(shader, SOURCE.replace("THREADS", "1").replace("VALUE", "0.0"))
    verify_output(args, compile_case("default"), 1, False, True)
    for name, selected, reason in [
            ("missing", ["absent", "shade"], "Missing shader entry point"),
            ("alone", ["emitMesh"], "require exactly mesh and fragment"),
            ("duplicate", entries + ["alternate"], "Duplicate shader entries"),
            ("vertex", entries + ["control"], "require exactly mesh and fragment"),
            ("compute", entries + ["prepare"], "require exactly mesh and fragment")]:
        program["entryPoints"] = selected
        compile_case(name, reason)

    program.update(entryPoints=entries, binding="bindless", sharedHeaders=["SharedLayout.h"],
                   bindlessStructuredTypes=["uint"])
    value = "transform.weight + OrigoBindless::ResolveStructuredBufferUniform<uint>(indices.records)[0]"
    bound = BOUND + SOURCE.replace("VALUE", value)
    for label, threads, fits in [("initial", 1, True), ("oversize", 129, False), ("restored", 1, True)]:
        write(shader, bound.replace("THREADS", str(threads)))
        if args.dxil and label == "oversize":
            compile_case(label, "Declared Thread Group X size 129 outside valid range [1..128]")
            print("sm_6_6 rejected 129 threads during code generation")
            continue
        data = verify_output(args, compile_case(label), threads, True, fits)
        if label == "initial":
            original = data
        elif label == "restored" and original != data:
            raise RuntimeError("Restoring the shader changed the container")
    damaged = bytearray(original)
    damaged[-1] ^= 1
    corrupt = scratch / "corrupt.orsc"
    corrupt.write_bytes(damaged)
    run([args.shaderc, "--dump", corrupt], "container checksum mismatch")


def main():
    parser = argparse.ArgumentParser()
    for name in ("shaderc", "source", "shader-include", "scratch"):
        parser.add_argument("--" + name, required=True, type=Path)
    parser.add_argument("--configuration", required=True)
    parser.add_argument("--spirv", action="store_true")
    parser.add_argument("--dxil", action="store_true")
    args = parser.parse_args()
    if not args.spirv and not args.dxil:
        parser.error("at least one profile is required")
    if not fits_reference((16, 8, 1)) or fits_reference((16, 8, 2)):
        raise RuntimeError("Mesh invocation limit must apply to the whole group")
    for spirv, enabled in [(True, args.spirv), (False, args.dxil)]:
        if enabled:
            profile = argparse.Namespace(**vars(args))
            profile.spirv, profile.dxil = spirv, not spirv
            with tempfile.TemporaryDirectory(prefix="mesh-", dir=args.scratch) as directory:
                verify_profile(profile, Path(directory))


if __name__ == "__main__":
    main()
