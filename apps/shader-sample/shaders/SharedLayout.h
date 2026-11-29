#pragma once

#ifdef __cplusplus
#include <origo/shader/SharedTypes.h>
#include <cstdint>
#define ORIGO_SAMPLE_UINT std::uint32_t
#define ORIGO_SAMPLE_SHARED(Name, QualifiedName) struct alignas(16) Name
#define ORIGO_SAMPLE_FLOAT3 ::origo::shader::SharedVector<float, 3>
#define ORIGO_SAMPLE_FLOAT4 ::origo::shader::SharedVector<float, 4>
#define ORIGO_SAMPLE_FLOAT4X4 ::origo::shader::ColumnMajorFloat4x4
#else
// clang-format off
[__AttributeUsage(_AttributeTargets.Struct)]
struct OrigoSharedAttribute
{
    string cppType;
};
// clang-format on
#define ORIGO_SAMPLE_UINT uint
#define ORIGO_SAMPLE_SHARED(Name, QualifiedName) [OrigoShared(QualifiedName)] struct Name
#define ORIGO_SAMPLE_FLOAT3 float3
#define ORIGO_SAMPLE_FLOAT4 float4
#define ORIGO_SAMPLE_FLOAT4X4 column_major float4x4
#endif

namespace ToolchainAbi
{
    ORIGO_SAMPLE_SHARED(Transform, "ToolchainAbi::Transform")
    {
        ORIGO_SAMPLE_FLOAT3 translation;
        float weight;
        ORIGO_SAMPLE_FLOAT4X4 matrix;
    };

    ORIGO_SAMPLE_SHARED(Tail, "ToolchainAbi::Tail")
    {
        ORIGO_SAMPLE_FLOAT4 color;
        float bias;
    };

    ORIGO_SAMPLE_SHARED(WriteBufferIndices, "ToolchainAbi::WriteBufferIndices")
    {
        ORIGO_SAMPLE_UINT output;
        ORIGO_SAMPLE_UINT records;
        ORIGO_SAMPLE_UINT nested;
        ORIGO_SAMPLE_UINT padding;
    };

    ORIGO_SAMPLE_SHARED(Nested, "ToolchainAbi::Nested")
    {
        Transform values[2][2];
    };
}

#undef ORIGO_SAMPLE_UINT
#undef ORIGO_SAMPLE_SHARED
#undef ORIGO_SAMPLE_FLOAT3
#undef ORIGO_SAMPLE_FLOAT4
#undef ORIGO_SAMPLE_FLOAT4X4
