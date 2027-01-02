#pragma once

#ifdef __cplusplus
#include <origo/shader/SharedTypes.h>

#include <cstdint>
#define ORIGO_PROBE_SHARED(Name, QualifiedName) struct alignas(16) Name
#define ORIGO_PROBE_UINT std::uint32_t
#define ORIGO_PROBE_UINT4 ::origo::shader::SharedVector<std::uint32_t, 4>
#define ORIGO_PROBE_FLOAT4 ::origo::shader::SharedVector<float, 4>
#else
[__AttributeUsage(_AttributeTargets.Struct)] struct OrigoSharedAttribute { string cppType; };
#define ORIGO_PROBE_SHARED(Name, QualifiedName) [OrigoShared(QualifiedName)] struct Name
#define ORIGO_PROBE_UINT uint
#define ORIGO_PROBE_UINT4 uint4
#define ORIGO_PROBE_FLOAT4 float4
#endif

namespace BindlessProbeAbi
{
    ORIGO_PROBE_SHARED(PassData, "BindlessProbeAbi::PassData")
    {
        ORIGO_PROBE_UINT workTable;
        ORIGO_PROBE_UINT materialTable;
        ORIGO_PROBE_UINT value;
        ORIGO_PROBE_UINT padding;
    };

    ORIGO_PROBE_SHARED(PushData, "BindlessProbeAbi::PushData")
    {
        ORIGO_PROBE_UINT firstWork;
        ORIGO_PROBE_UINT output;
        ORIGO_PROBE_UINT value;
        ORIGO_PROBE_UINT padding;
    };

    ORIGO_PROBE_SHARED(Material, "BindlessProbeAbi::Material")
    {
        ORIGO_PROBE_UINT textureIndex;
        ORIGO_PROBE_UINT samplerIndex;
        ORIGO_PROBE_UINT rawIndex;
        ORIGO_PROBE_UINT structuredIndex;
    };

    ORIGO_PROBE_SHARED(Values, "BindlessProbeAbi::Values")
    {
        ORIGO_PROBE_UINT4 data;
    };

    ORIGO_PROBE_SHARED(Record, "BindlessProbeAbi::Record")
    {
        ORIGO_PROBE_UINT4 rgba;
        ORIGO_PROBE_UINT raw;
        ORIGO_PROBE_UINT structured;
        ORIGO_PROBE_UINT pass;
        ORIGO_PROBE_UINT push;
    };

    ORIGO_PROBE_SHARED(MeshWorkPush, "BindlessProbeAbi::MeshWorkPush")
    {
        ORIGO_PROBE_UINT sceneIndex;
        ORIGO_PROBE_UINT listIndex;
        ORIGO_PROBE_UINT argumentIndex;
        ORIGO_PROBE_UINT mask;
        ORIGO_PROBE_UINT capacity;
        ORIGO_PROBE_UINT groupLimit;
        ORIGO_PROBE_UINT marker;
        ORIGO_PROBE_UINT countWord;
    };

    ORIGO_PROBE_SHARED(GeneratedVertex, "BindlessProbeAbi::GeneratedVertex")
    {
        ORIGO_PROBE_FLOAT4 positionAndColor;
    };

    ORIGO_PROBE_SHARED(GeneratedVerticesPush, "BindlessProbeAbi::GeneratedVerticesPush")
    {
        ORIGO_PROBE_UINT descriptorIndex;
        ORIGO_PROBE_UINT triangleIndex;
        ORIGO_PROBE_UINT padding0;
        ORIGO_PROBE_UINT padding1;
    };

    ORIGO_PROBE_SHARED(AttachmentBlendDraw, "BindlessProbeAbi::AttachmentBlendDraw")
    {
        ORIGO_PROBE_FLOAT4 colorAndDepth;
    };

    ORIGO_PROBE_SHARED(SampledTextureIndices, "BindlessProbeAbi::SampledTextureIndices")
    {
        ORIGO_PROBE_UINT textureIndex;
        ORIGO_PROBE_UINT samplerIndex;
        ORIGO_PROBE_UINT padding0;
        ORIGO_PROBE_UINT padding1;
    };
}

#undef ORIGO_PROBE_FLOAT4
#undef ORIGO_PROBE_UINT4
#undef ORIGO_PROBE_UINT
#undef ORIGO_PROBE_SHARED
