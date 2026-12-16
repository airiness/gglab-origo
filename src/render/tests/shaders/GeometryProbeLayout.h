#pragma once

#include "../../shaders/SceneLayout.h"

#ifdef __cplusplus
#define ORIGO_PROBE_UINT std::uint32_t
#define ORIGO_PROBE_FLOAT4 ::origo::shader::SharedVector<float, 4>
#define ORIGO_PROBE_STRUCT(Name) struct alignas(16) Name
#else
#define ORIGO_PROBE_UINT uint
#define ORIGO_PROBE_FLOAT4 float4
#define ORIGO_PROBE_STRUCT(Name) [OrigoShared("SceneTestAbi::" #Name)] struct Name
#endif

namespace SceneTestAbi
{
    static const ORIGO_PROBE_UINT kSuccess = 0;
    static const ORIGO_PROBE_UINT kInvalidInstance = 1;
    static const ORIGO_PROBE_UINT kInvalidGeometry = 2;
    static const ORIGO_PROBE_UINT kInvalidSection = 3;
    static const ORIGO_PROBE_UINT kInvalidMaterial = 4;
    static const ORIGO_PROBE_UINT kInvalidIndex = 5;
    static const ORIGO_PROBE_UINT kInvalidPosition = 6;
    static const ORIGO_PROBE_UINT kInvalidNormal = 7;

    ORIGO_PROBE_STRUCT(GeometryProbeIndices)
    {
        ORIGO_PROBE_UINT geometryData;
        ORIGO_PROBE_UINT output;
        ORIGO_PROBE_UINT instanceSlot;
        ORIGO_PROBE_UINT sectionIndex;
    };

    ORIGO_PROBE_STRUCT(GeometryProbeResult)
    {
        SceneAbi::GeometryAddress address;
        ORIGO_PROBE_UINT firstTriangle;
        ORIGO_PROBE_UINT triangleCount;
        ORIGO_PROBE_UINT materialSlot;
        ORIGO_PROBE_UINT materialGeneration;
        ORIGO_PROBE_UINT index0;
        ORIGO_PROBE_UINT index1;
        ORIGO_PROBE_UINT index2;
        ORIGO_PROBE_UINT status;
        ORIGO_PROBE_FLOAT4 position;
        ORIGO_PROBE_FLOAT4 normal;
        ORIGO_PROBE_FLOAT4 baseColor;
    };
}

#undef ORIGO_PROBE_UINT
#undef ORIGO_PROBE_FLOAT4
#undef ORIGO_PROBE_STRUCT
