#pragma once

#ifdef __cplusplus
#include <origo/shader/SharedTypes.h>

#include <cstdint>
#define ORIGO_REVERSE_Z_RECORD(Name, QualifiedName) struct alignas(16) Name
#define ORIGO_REVERSE_Z_UINT std::uint32_t
#define ORIGO_REVERSE_Z_FLOAT4 ::origo::shader::SharedVector<float, 4>
#define ORIGO_REVERSE_Z_MATRIX ::origo::shader::ColumnMajorFloat4x4
#else
// clang-format off
[__AttributeUsage(_AttributeTargets.Struct)]
struct OrigoSharedAttribute
{
    string cppType;
};
// clang-format on
#define ORIGO_REVERSE_Z_RECORD(Name, QualifiedName) [OrigoShared(QualifiedName)] struct Name
#define ORIGO_REVERSE_Z_UINT uint
#define ORIGO_REVERSE_Z_FLOAT4 float4
#define ORIGO_REVERSE_Z_MATRIX column_major float4x4
#endif

namespace BindlessProbeAbi
{
    ORIGO_REVERSE_Z_RECORD(ReverseZPass, "BindlessProbeAbi::ReverseZPass")
    {
        ORIGO_REVERSE_Z_MATRIX projection;
    };

    ORIGO_REVERSE_Z_RECORD(ReverseZVertex, "BindlessProbeAbi::ReverseZVertex")
    {
        ORIGO_REVERSE_Z_FLOAT4 position;
    };

    ORIGO_REVERSE_Z_RECORD(ReverseZDraw, "BindlessProbeAbi::ReverseZDraw")
    {
        ORIGO_REVERSE_Z_UINT vertexSrv;
        ORIGO_REVERSE_Z_UINT firstRecord;
        ORIGO_REVERSE_Z_UINT packedColor;
        ORIGO_REVERSE_Z_UINT encodeDepth;
    };
}

#undef ORIGO_REVERSE_Z_RECORD
#undef ORIGO_REVERSE_Z_UINT
#undef ORIGO_REVERSE_Z_FLOAT4
#undef ORIGO_REVERSE_Z_MATRIX
