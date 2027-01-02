#pragma once

#include "../../shaders/SceneLayout.h"

#ifdef __cplusplus
#include <cstdint>
namespace SceneTestAbi
{
    struct alignas(16) ColorSource
    {
        std::uint32_t source;
        std::uint32_t padding[3];
    };
    struct alignas(16) MeshProbe
    {
        std::uint32_t arguments, groups, width, padding;
    };
}
#else
namespace SceneTestAbi
{
    [OrigoShared("SceneTestAbi::ColorSource")] struct ColorSource { uint source; };
    [OrigoShared("SceneTestAbi::MeshProbe")] struct MeshProbe
    {
        uint arguments;
        uint groups;
        uint width;
        uint padding;
    };
}
#endif
