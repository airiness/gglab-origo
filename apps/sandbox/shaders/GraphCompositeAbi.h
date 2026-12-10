#pragma once

#ifdef __cplusplus
#include <cstddef>
#include <cstdint>
#define ORIGO_OVERLAY_SHARED(Name, QualifiedName) struct alignas(16) Name
#else
// clang-format off
[__AttributeUsage(_AttributeTargets.Struct)]
struct OrigoSharedAttribute { string cppType; };
// clang-format on
#define ORIGO_OVERLAY_SHARED(Name, QualifiedName) [OrigoShared(QualifiedName)] struct Name
#endif

namespace SandboxOverlayAbi
{
#ifdef __cplusplus
    using Uint = std::uint32_t;
#else
    typedef uint Uint;
#endif

    ORIGO_OVERLAY_SHARED(CompositePush, "SandboxOverlayAbi::CompositePush")
    {
        Uint textureIndex;
        Uint halfWidth;
        Uint halfHeight;
        Uint padding;
    };

#ifdef __cplusplus
    static_assert(sizeof(CompositePush) == 16);
#endif
}

#undef ORIGO_OVERLAY_SHARED
