#include "SpirvDebugInfo.h"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <stdexcept>
#include <unordered_set>
#include <vector>

namespace origo::shaderc
{
    namespace
    {
        constexpr std::uint32_t kMagic = 0x07230203;
        constexpr std::size_t kHeaderBytes = 5 * sizeof(std::uint32_t);
        constexpr std::uint32_t kOpName = 5;
        constexpr std::uint32_t kOpExtInstImport = 11;
        constexpr std::uint32_t kOpExtInst = 12;
        constexpr std::size_t kImportNameOffset = 2 * sizeof(std::uint32_t);
        constexpr char kDebugSet[] = "NonSemantic.Shader.DebugInfo.100";
        constexpr std::uint32_t kDebugLocalVariable = 26;

        // A Slang blob provides bytes without a word alignment guarantee.
        std::uint32_t ReadWord(std::span<const std::byte> bytes, std::size_t index)
        {
            std::uint32_t value;
            std::memcpy(&value, bytes.data() + index * sizeof(value), sizeof(value));
            return value;
        }
    }

    void RemoveSpirvDebugLocalNames(Slang::ComPtr<slang::IBlob>& code)
    {
        // Some AMD Vulkan drivers crash during pipeline creation when OpName targets a
        // DebugLocalVariable. The debug instruction already carries its name via OpString.
        const std::span bytes(static_cast<const std::byte*>(code->getBufferPointer()),
                              code->getBufferSize());
        if (bytes.size() < kHeaderBytes || bytes.size() % sizeof(std::uint32_t) != 0 ||
            ReadWord(bytes, 0) != kMagic)
        {
            throw std::runtime_error("Invalid SPIR-V module from Slang");
        }

        // Imports precede their uses, but OpName can precede the ID it names.
        std::unordered_set<std::uint32_t> debugSets;
        std::unordered_set<std::uint32_t> locals;
        std::vector<std::span<const std::byte>> names;
        auto remaining = bytes.subspan(kHeaderBytes);
        while (!remaining.empty())
        {
            const auto header = ReadWord(remaining, 0);
            const auto count = header >> 16;
            const auto opcode = header & 0xffff;
            const auto size = count * sizeof(std::uint32_t);
            if (size == 0 || size > remaining.size())
            {
                throw std::runtime_error("Invalid SPIR-V instruction length from Slang");
            }
            const auto inst = remaining.first(size);
            remaining = remaining.subspan(size);
            if (opcode == kOpExtInstImport && size >= kImportNameOffset + sizeof(kDebugSet) &&
                std::memcmp(inst.data() + kImportNameOffset, kDebugSet, sizeof(kDebugSet)) == 0)
            {
                debugSets.insert(ReadWord(inst, 1));
            }
            else if (opcode == kOpExtInst && count >= 5 &&
                     ReadWord(inst, 4) == kDebugLocalVariable &&
                     debugSets.contains(ReadWord(inst, 3)))
            {
                locals.insert(ReadWord(inst, 2));
            }
            else if (opcode == kOpName && count >= 3)
            {
                names.push_back(inst);
            }
        }

        std::vector<std::byte> filtered;
        const auto* begin = bytes.data();
        for (const auto name : names)
        {
            if (locals.contains(ReadWord(name, 1)))
            {
                filtered.insert(filtered.end(), begin, name.data());
                begin = name.data() + name.size();
            }
        }
        if (!filtered.empty())
        {
            filtered.insert(filtered.end(), begin, bytes.data() + bytes.size());
            auto* blob = slang_createBlob(filtered.data(), filtered.size());
            if (!blob)
            {
                throw std::runtime_error("Cannot create filtered SPIR-V blob");
            }
            code = Slang::ComPtr<slang::IBlob>(Slang::INIT_ATTACH, blob);
        }
    }
}
