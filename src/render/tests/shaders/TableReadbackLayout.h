#pragma once

#ifdef __cplusplus
#include <cstdint>
#define ORIGO_TABLE_READBACK_UINT std::uint32_t
#define ORIGO_TABLE_READBACK_STRUCT struct alignas(16)
#else
// clang-format off
[__AttributeUsage(_AttributeTargets.Struct)]
struct OrigoSharedAttribute
{
    string cppType;
};
// clang-format on
#define ORIGO_TABLE_READBACK_UINT uint
#define ORIGO_TABLE_READBACK_STRUCT [OrigoShared("SceneTestAbi::TableWords")] struct
#endif

namespace SceneTestAbi
{
    ORIGO_TABLE_READBACK_STRUCT TableWords
    {
        ORIGO_TABLE_READBACK_UINT source;
        ORIGO_TABLE_READBACK_UINT destination;
        ORIGO_TABLE_READBACK_UINT wordCount;
        ORIGO_TABLE_READBACK_UINT padding;
    };
}

#undef ORIGO_TABLE_READBACK_UINT
#undef ORIGO_TABLE_READBACK_STRUCT
