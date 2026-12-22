#include "Archive.h"

#include <openssl/sha.h>

namespace origo::capture::detail
{
    Digest ComputeDigest(std::string_view bytes)
    {
        Digest digest{};
        static_assert(SHA256_DIGEST_LENGTH == digest.size());
        Check(SHA256(reinterpret_cast<const unsigned char*>(bytes.data()), bytes.size(),
                     digest.data()) != nullptr,
              "SHA-256 failed");
        return digest;
    }
}
