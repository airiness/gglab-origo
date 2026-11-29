#pragma once

#ifdef __cplusplus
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

    ORIGO_OVERLAY_SHARED(OverlayPush, "SandboxOverlayAbi::OverlayPush")
    {
        Uint vertices;
        Uint textureIndex;
        Uint samplerIndex;
        Uint vertexBase;
        float scaleX;
        float scaleY;
        Uint decodeSrgb;
        Uint padding;
    };

    ORIGO_OVERLAY_SHARED(CompositePush, "SandboxOverlayAbi::CompositePush")
    {
        Uint textureIndex;
        Uint samplerIndex;
        Uint padding0;
        Uint padding1;
    };

#ifdef __cplusplus
    static_assert(sizeof(OverlayPush) == 32);
    static_assert(sizeof(CompositePush) == 16);
#endif
}

#undef ORIGO_OVERLAY_SHARED
