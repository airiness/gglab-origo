#include "Archive.h"

#include <limits>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <bcrypt.h>

namespace origo::capture::detail
{
    Digest ComputeDigest(std::string_view bytes)
    {
        Digest digest{};
        Check(bytes.size() <= std::numeric_limits<ULONG>::max(),
              "Digest input exceeds the platform limit");
        const auto status = BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0,
                                       reinterpret_cast<PUCHAR>(const_cast<char*>(bytes.data())),
                                       static_cast<ULONG>(bytes.size()), digest.data(),
                                       static_cast<ULONG>(digest.size()));
        Check(BCRYPT_SUCCESS(status), "SHA-256 failed");
        return digest;
    }
}
