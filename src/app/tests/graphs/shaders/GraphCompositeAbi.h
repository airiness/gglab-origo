#pragma once

#ifdef __cplusplus
#include <cstddef>
#include <cstdint>
#define ORIGO_GRAPH_CHECK_SHARED(Name, QualifiedName) struct alignas(16) Name
#else
// clang-format off
[__AttributeUsage(_AttributeTargets.Struct)]
struct OrigoSharedAttribute { string cppType; };
// clang-format on
#define ORIGO_GRAPH_CHECK_SHARED(Name, QualifiedName) [OrigoShared(QualifiedName)] struct Name
#endif

namespace GraphChecksAbi
{
#ifdef __cplusplus
    using Uint = std::uint32_t;
#else
    typedef uint Uint;
#endif

    ORIGO_GRAPH_CHECK_SHARED(CompositePush, "GraphChecksAbi::CompositePush")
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

#undef ORIGO_GRAPH_CHECK_SHARED
