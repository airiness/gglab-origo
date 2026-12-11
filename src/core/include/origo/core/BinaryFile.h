#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <limits>
#include <variant>
#include <vector>

namespace origo::core
{
    enum class BinaryFileError
    {
        Open,
        Size,
        Read
    };

    // An empty file is a successful read with no bytes.
    [[nodiscard]] inline std::variant<std::vector<std::byte>, BinaryFileError>
    ReadBinaryFile(const std::filesystem::path& path)
    {
        std::ifstream stream(path, std::ios::binary | std::ios::ate);
        if (!stream)
        {
            return BinaryFileError::Open;
        }
        const auto size = static_cast<std::streamoff>(stream.tellg());
        std::vector<std::byte> bytes;
        if (size < 0 || size > (std::numeric_limits<std::streamsize>::max)() ||
            static_cast<std::uintmax_t>(size) > bytes.max_size())
        {
            return BinaryFileError::Size;
        }
        if (size != 0)
        {
            if (!stream.seekg(0))
            {
                return BinaryFileError::Read;
            }
            bytes.resize(static_cast<std::size_t>(size));
            if (!stream.read(reinterpret_cast<char*>(bytes.data()),
                             static_cast<std::streamsize>(size)))
            {
                return BinaryFileError::Read;
            }
        }
        return bytes;
    }
}
