#pragma once

#ifdef __cplusplus
#include <cstddef>
#include <cstdint>
#define ORIGO_IMGUI_SHARED(Name, QualifiedName) struct alignas(16) Name
#else
// clang-format off
[__AttributeUsage(_AttributeTargets.Struct)]
struct OrigoSharedAttribute { string cppType; };
// clang-format on
#define ORIGO_IMGUI_SHARED(Name, QualifiedName) [OrigoShared(QualifiedName)] struct Name
#endif

namespace ImGuiAbi
{
#ifdef __cplusplus
    using Uint = std::uint32_t;
#else
    typedef uint Uint;
#endif

    // Packed element of the raw vertex buffer.
    struct PackedOverlayVertex
    {
        float x;
        float y;
        float u;
        float v;
        Uint rgba;
    };

    ORIGO_IMGUI_SHARED(OverlayPush, "ImGuiAbi::OverlayPush")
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

#ifdef __cplusplus
    static_assert(sizeof(PackedOverlayVertex) == 20);
    static_assert(offsetof(PackedOverlayVertex, rgba) == 16);
    static_assert(sizeof(OverlayPush) == 32);
#endif
}

#undef ORIGO_IMGUI_SHARED
