#pragma once

#include <origo/core/Require.h>

#include <array>
#include <cstddef>
#include <format>
#include <vector>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <bcrypt.h>

namespace consumer
{
    inline std::string Digest(std::vector<std::byte>& bytes)
    {
        std::array<UCHAR, 32> hash{};
        origo::core::Require(bytes.size() <= ULONG_MAX &&
                                 BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0,
                                            reinterpret_cast<PUCHAR>(bytes.data()),
                                            static_cast<ULONG>(bytes.size()), hash.data(),
                                            static_cast<ULONG>(hash.size())) == 0,
                             "Cannot verify shader program");
        std::string result;
        for (auto value : hash)
        {
            result += std::format("{:02x}", value);
        }
        return result;
    }
}
