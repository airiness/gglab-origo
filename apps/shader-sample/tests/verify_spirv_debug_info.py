"""Check the deployed WriteBuffer variants without requiring a GPU or SPIR-V tools."""

from pathlib import Path
import re
import struct
import subprocess
import sys


def check_module(code, configuration):
    words = struct.unpack(f"<{len(code) // 4}I", code)
    if len(words) < 5 or words[0] != 0x07230203:
        raise RuntimeError("Expected a SPIR-V module")
    debug_sets = set()
    strings = {}
    names = {}
    local_names = {}
    offset = 5
    while offset < len(words):
        count, opcode = divmod(words[offset], 65536)
        end = offset + count
        if not count or end > len(words):
            raise RuntimeError("Invalid SPIR-V instruction length")
        inst = words[offset:end]
        if opcode in (5, 7, 11):  # OpName, OpString, OpExtInstImport
            text = code[(offset + 2) * 4:end * 4].rstrip(b"\0")
            if opcode == 5:
                names[inst[1]] = text
            elif opcode == 7:
                strings[inst[1]] = text
            elif text == b"NonSemantic.Shader.DebugInfo.100":
                debug_sets.add(inst[1])
        elif opcode == 12 and inst[3] in debug_sets and inst[4] == 26:  # DebugLocalVariable
            local_names[inst[2]] = strings[inst[5]]
        offset = end

    named_locals = names.keys() & local_names.keys()
    if named_locals:
        raise RuntimeError(f"OpName targets DebugLocalVariable IDs {sorted(named_locals)}")
    # 'index' also names an ordinary value. Removing names by spelling would lose it.
    if not {b"writeBuffer", b"index"}.issubset(names.values()):
        raise RuntimeError("Missing ordinary SPIR-V names")
    if configuration in ("Debug", "Develop"):
        if not {b"thread", b"index"}.issubset(local_names.values()):
            raise RuntimeError("Missing local variable debug information")
    elif local_names:
        raise RuntimeError("Unexpected local variable debug information in Release")


def main(shaderc, path, configuration):
    dump = subprocess.check_output([shaderc, "--dump", path], encoding="utf-8")
    entries = re.findall(r"^\[\d+\] spirv_1_6 .* offset=(\d+) bytes=(\d+) ", dump, re.MULTILINE)
    if len(entries) != 2:
        raise RuntimeError(f"Expected both WriteBuffer SPIR-V variants\n{dump}")
    container = Path(path).read_bytes()
    for offset, size in entries:
        check_module(container[int(offset):int(offset) + int(size)], configuration)


if __name__ == "__main__":
    main(*sys.argv[1:])
