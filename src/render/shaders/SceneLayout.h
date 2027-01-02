#pragma once

#ifdef __cplusplus
#include <origo/shader/SharedTypes.h>

#include <cstdint>
#define ORIGO_SCENE_UINT std::uint32_t
#define ORIGO_SCENE_FLOAT float
#define ORIGO_SCENE_FLOAT4 ::origo::shader::SharedVector<float, 4>
#define ORIGO_SCENE_MATRIX ::origo::shader::ColumnMajorFloat4x4
#define ORIGO_SCENE_SHARED(Name) struct alignas(16) Name
#else
// clang-format off
[__AttributeUsage(_AttributeTargets.Struct)]
struct OrigoSharedAttribute
{
    string cppType;
};
// clang-format on
#define ORIGO_SCENE_UINT uint
#define ORIGO_SCENE_FLOAT float
#define ORIGO_SCENE_FLOAT4 float4
#define ORIGO_SCENE_MATRIX column_major float4x4
#define ORIGO_SCENE_TYPE(Name) "SceneAbi::" #Name
#define ORIGO_SCENE_SHARED(Name) [OrigoShared(ORIGO_SCENE_TYPE(Name))] struct Name
#endif

namespace SceneAbi
{
    static const ORIGO_SCENE_UINT kTableGroupSize = 64;
    static const ORIGO_SCENE_UINT kGeometryClearGroupSize = 64;
    static const ORIGO_SCENE_UINT kWorkGroupSize = 64;
    static const ORIGO_SCENE_UINT kMeshTrianglesPerGroup = 16;
    static const ORIGO_SCENE_UINT kMeshVerticesPerGroup = 48;
    static const ORIGO_SCENE_UINT kMeshRowWidth = 32768;
    static const ORIGO_SCENE_UINT kVisibilityTriangleBits = 7;
    static const ORIGO_SCENE_UINT kVisibilityBackground = 0xffffffffu;
    static const ORIGO_SCENE_UINT kRasterEnabled = 1;
    static const ORIGO_SCENE_UINT kAddressValid = 1;
    static const ORIGO_SCENE_UINT kAddressHasNormals = 2;

    static const ORIGO_SCENE_UINT kWorkUnwritten = 0;
    static const ORIGO_SCENE_UINT kWorkSuccess = 1;
    static const ORIGO_SCENE_UINT kWorkDirectoryGeneration = 2;
    static const ORIGO_SCENE_UINT kWorkInvalidAddress = 3;
    static const ORIGO_SCENE_UINT kWorkDirectoryOverlap = 4;
    static const ORIGO_SCENE_UINT kWorkPositionRange = 5;
    static const ORIGO_SCENE_UINT kWorkSectionRange = 6;
    static const ORIGO_SCENE_UINT kWorkInvalidInstance = 7;
    static const ORIGO_SCENE_UINT kWorkInvalidGeometry = 8;
    static const ORIGO_SCENE_UINT kWorkBlockRange = 9;
    static const ORIGO_SCENE_UINT kWorkInvalidMaterial = 10;
    static const ORIGO_SCENE_UINT kWorkIndexRange = 11;
    static const ORIGO_SCENE_UINT kWorkNonFinitePosition = 12;

    // Byte layout of the raw geometry view. The directory precedes aligned mesh blocks.
    static const ORIGO_SCENE_UINT kGeometryAddressStrideBytes = 32;
    static const ORIGO_SCENE_UINT kGeometryStreamsOffsetBytes = 16;
    static const ORIGO_SCENE_UINT kGeometryBlockAlignmentBytes = 16;
    static const ORIGO_SCENE_UINT kGeometryWordBytes = 4;
    static const ORIGO_SCENE_UINT kGeometrySectionStrideBytes = 2 * kGeometryWordBytes;
    static const ORIGO_SCENE_UINT kGeometryVectorStrideBytes = 3 * kGeometryWordBytes;
    static const ORIGO_SCENE_UINT kGeometryIndexStrideBytes = kGeometryWordBytes;
    static const ORIGO_SCENE_UINT kTriangleCorners = 3;

    ORIGO_SCENE_SHARED(InstanceRecord)
    {
        ORIGO_SCENE_UINT generation;
        ORIGO_SCENE_UINT geometrySlot;
        ORIGO_SCENE_UINT geometryGeneration;
        ORIGO_SCENE_UINT flags;
        ORIGO_SCENE_MATRIX objectToWorld;
        ORIGO_SCENE_UINT materialMapBase;
        ORIGO_SCENE_UINT padding0;
        ORIGO_SCENE_UINT padding1;
        ORIGO_SCENE_UINT padding2;
    };

    ORIGO_SCENE_SHARED(GeometryRecord)
    {
        ORIGO_SCENE_UINT generation;
        ORIGO_SCENE_UINT vertexCount;
        ORIGO_SCENE_UINT triangleCount;
        ORIGO_SCENE_UINT sectionCount;
        ORIGO_SCENE_FLOAT4 boundsMin;
        ORIGO_SCENE_FLOAT4 boundsMax;
    };

    ORIGO_SCENE_SHARED(WorkItem)
    {
        ORIGO_SCENE_UINT instanceSlot;
        ORIGO_SCENE_UINT sectionIndex;
        ORIGO_SCENE_UINT instanceGeneration;
        ORIGO_SCENE_UINT geometryGeneration;
    };

    ORIGO_SCENE_SHARED(MeshGroup)
    {
        ORIGO_SCENE_UINT workIndex;
        ORIGO_SCENE_UINT firstTriangleOffset;
        ORIGO_SCENE_UINT triangleCount;
        ORIGO_SCENE_UINT reservedZero;
    };

    ORIGO_SCENE_SHARED(MeshDrawHeader)
    {
        ORIGO_SCENE_UINT groupCount;
        ORIGO_SCENE_UINT errorFlags;
        ORIGO_SCENE_UINT serialLow;
        ORIGO_SCENE_UINT serialHigh;
    };

    ORIGO_SCENE_SHARED(ClearMeshIndices)
    {
        ORIGO_SCENE_UINT groups;
        ORIGO_SCENE_UINT counter;
        ORIGO_SCENE_UINT groupCapacity;
        ORIGO_SCENE_UINT padding;
    };

    ORIGO_SCENE_SHARED(ExpandMeshIndices)
    {
        ORIGO_SCENE_UINT geometryData;
        ORIGO_SCENE_UINT items;
        ORIGO_SCENE_UINT bucket;
        ORIGO_SCENE_UINT groups;
        ORIGO_SCENE_UINT counter;
        ORIGO_SCENE_UINT capacity;
        ORIGO_SCENE_UINT groupCapacity;
        ORIGO_SCENE_UINT padding;
    };

    ORIGO_SCENE_SHARED(FinalizeMeshIndices)
    {
        ORIGO_SCENE_UINT counts;
        ORIGO_SCENE_UINT bucket;
        ORIGO_SCENE_UINT counter;
        ORIGO_SCENE_UINT header;
        ORIGO_SCENE_UINT arguments;
        ORIGO_SCENE_UINT capacity;
        ORIGO_SCENE_UINT groupCapacity;
        ORIGO_SCENE_UINT padding;
    };

    ORIGO_SCENE_SHARED(MeshDrawIndices)
    {
        ORIGO_SCENE_UINT geometryData;
        ORIGO_SCENE_UINT items;
        ORIGO_SCENE_UINT bucket;
        ORIGO_SCENE_UINT groups;
        ORIGO_SCENE_UINT header;
        ORIGO_SCENE_UINT capacity;
        ORIGO_SCENE_UINT groupCapacity;
        ORIGO_SCENE_UINT visibility;
    };

    ORIGO_SCENE_SHARED(ResolveVisibilityIndices)
    {
        MeshDrawIndices draw;
        ORIGO_SCENE_FLOAT4 clearColor;
    };

    ORIGO_SCENE_SHARED(WorkCounts)
    {
        ORIGO_SCENE_UINT testedInstances;
        ORIGO_SCENE_UINT passedInstances;
        ORIGO_SCENE_UINT requestedCount;
        ORIGO_SCENE_UINT invalidInputs;
    };

    ORIGO_SCENE_SHARED(WorkBucket)
    {
        ORIGO_SCENE_UINT requestedCount;
        ORIGO_SCENE_UINT effectiveCount;
        ORIGO_SCENE_UINT droppedCount;
        ORIGO_SCENE_UINT overflow;
    };

    ORIGO_SCENE_SHARED(WorkDiagnostics)
    {
        ORIGO_SCENE_UINT numericFallbacks;
        ORIGO_SCENE_UINT invalidWorkItems;
        ORIGO_SCENE_UINT observedSequenceLow;
        ORIGO_SCENE_UINT observedSequenceHigh;
    };

    ORIGO_SCENE_SHARED(WorkCheck)
    {
        ORIGO_SCENE_UINT instanceSlot;
        ORIGO_SCENE_UINT instanceGeneration;
        ORIGO_SCENE_UINT sectionIndex;
        ORIGO_SCENE_UINT mapSlot;
        ORIGO_SCENE_UINT geometrySlot;
        ORIGO_SCENE_UINT geometryGeneration;
        ORIGO_SCENE_UINT materialSlot;
        ORIGO_SCENE_UINT materialGeneration;
        ORIGO_SCENE_UINT firstTriangle;
        ORIGO_SCENE_UINT triangleCount;
        ORIGO_SCENE_UINT index0;
        ORIGO_SCENE_UINT index1;
        ORIGO_SCENE_UINT index2;
        ORIGO_SCENE_UINT status;
        ORIGO_SCENE_UINT padding0;
        ORIGO_SCENE_UINT padding1;
        ORIGO_SCENE_FLOAT4 localPosition;
        ORIGO_SCENE_FLOAT4 worldPosition;
    };

    ORIGO_SCENE_SHARED(GeometryAddress)
    {
        ORIGO_SCENE_UINT generation;
        ORIGO_SCENE_UINT blockBaseBytes;
        ORIGO_SCENE_UINT blockBytes;
        ORIGO_SCENE_UINT flags;
        ORIGO_SCENE_UINT positionOffsetBytes;
        ORIGO_SCENE_UINT indexOffsetBytes;
        ORIGO_SCENE_UINT normalOffsetBytes;
        ORIGO_SCENE_UINT sectionOffsetBytes;
    };

    ORIGO_SCENE_SHARED(GeometryClearRecord)
    {
        ORIGO_SCENE_UINT x;
        ORIGO_SCENE_UINT y;
        ORIGO_SCENE_UINT z;
        ORIGO_SCENE_UINT w;
    };

    ORIGO_SCENE_SHARED(MaterialRecord)
    {
        ORIGO_SCENE_UINT generation;
        ORIGO_SCENE_UINT padding0;
        ORIGO_SCENE_UINT padding1;
        ORIGO_SCENE_UINT padding2;
        ORIGO_SCENE_FLOAT4 baseColor;
    };

    ORIGO_SCENE_SHARED(MaterialMapRecord)
    {
        ORIGO_SCENE_UINT materialSlot;
        ORIGO_SCENE_UINT materialGeneration;
        ORIGO_SCENE_UINT padding0;
        ORIGO_SCENE_UINT padding1;
    };

#define ORIGO_SCENE_UPDATE(Name, Record)                                                           \
    ORIGO_SCENE_SHARED(Name)                                                                       \
    {                                                                                              \
        ORIGO_SCENE_UINT slot;                                                                     \
        ORIGO_SCENE_UINT padding0;                                                                 \
        ORIGO_SCENE_UINT padding1;                                                                 \
        ORIGO_SCENE_UINT padding2;                                                                 \
        Record record;                                                                             \
    }

    ORIGO_SCENE_UPDATE(InstanceUpdate, InstanceRecord);
    ORIGO_SCENE_UPDATE(GeometryUpdate, GeometryRecord);
    ORIGO_SCENE_UPDATE(MaterialUpdate, MaterialRecord);
    ORIGO_SCENE_UPDATE(MaterialMapUpdate, MaterialMapRecord);
#undef ORIGO_SCENE_UPDATE

    ORIGO_SCENE_SHARED(SceneRoot)
    {
        ORIGO_SCENE_UINT instances;
        ORIGO_SCENE_UINT geometries;
        ORIGO_SCENE_UINT materials;
        ORIGO_SCENE_UINT materialMaps;
        ORIGO_SCENE_UINT instanceCapacity;
        ORIGO_SCENE_UINT geometryCapacity;
        ORIGO_SCENE_UINT materialCapacity;
        ORIGO_SCENE_UINT materialMapCapacity;
        ORIGO_SCENE_UINT revisionLow;
        ORIGO_SCENE_UINT revisionHigh;
        ORIGO_SCENE_UINT serialLow;
        ORIGO_SCENE_UINT serialHigh;
    };

    ORIGO_SCENE_SHARED(ClearIndices)
    {
        ORIGO_SCENE_UINT table;
        ORIGO_SCENE_UINT capacity;
        ORIGO_SCENE_UINT padding0;
        ORIGO_SCENE_UINT padding1;
    };

    ORIGO_SCENE_SHARED(FixedWorkIndices)
    {
        ORIGO_SCENE_UINT output;
        ORIGO_SCENE_UINT frustumCulling;
        ORIGO_SCENE_UINT padding0;
        ORIGO_SCENE_UINT padding1;
    };

    ORIGO_SCENE_SHARED(ClearCompactIndices)
    {
        ORIGO_SCENE_UINT items;
        ORIGO_SCENE_UINT counts;
        ORIGO_SCENE_UINT diagnostics;
        ORIGO_SCENE_UINT capacity;
    };

    ORIGO_SCENE_SHARED(AppendWorkIndices)
    {
        ORIGO_SCENE_UINT items;
        ORIGO_SCENE_UINT counts;
        ORIGO_SCENE_UINT diagnostics;
        ORIGO_SCENE_UINT frustumCulling;
        ORIGO_SCENE_UINT capacity;
        ORIGO_SCENE_UINT padding0;
        ORIGO_SCENE_UINT padding1;
        ORIGO_SCENE_UINT padding2;
    };

    ORIGO_SCENE_SHARED(FinalizeWorkIndices)
    {
        ORIGO_SCENE_UINT counts;
        ORIGO_SCENE_UINT bucket;
        ORIGO_SCENE_UINT capacity;
        ORIGO_SCENE_UINT padding;
    };

    ORIGO_SCENE_SHARED(ClearWorkChecksIndices)
    {
        ORIGO_SCENE_UINT checks;
        ORIGO_SCENE_UINT capacity;
        ORIGO_SCENE_UINT padding0;
        ORIGO_SCENE_UINT padding1;
    };

    ORIGO_SCENE_SHARED(ConsumeWorkIndices)
    {
        ORIGO_SCENE_UINT geometryData;
        ORIGO_SCENE_UINT items;
        ORIGO_SCENE_UINT bucket;
        ORIGO_SCENE_UINT checks;
        ORIGO_SCENE_UINT diagnostics;
        ORIGO_SCENE_UINT capacity;
        ORIGO_SCENE_UINT padding0;
        ORIGO_SCENE_UINT padding1;
    };

    ORIGO_SCENE_SHARED(SceneViewConstants)
    {
        SceneRoot scene;
        ORIGO_SCENE_MATRIX worldToClip;
        ORIGO_SCENE_FLOAT4 lightDirectionIntensity;
        ORIGO_SCENE_FLOAT ambientLight;
        ORIGO_SCENE_UINT lightEnabled;
        ORIGO_SCENE_UINT geometryStorageBytes;
        ORIGO_SCENE_UINT padding1;
    };

    ORIGO_SCENE_SHARED(GeometryDrawIndices)
    {
        ORIGO_SCENE_UINT geometryData;
        ORIGO_SCENE_UINT instanceSlot;
        ORIGO_SCENE_UINT sectionIndex;
        ORIGO_SCENE_UINT firstIndex;
        ORIGO_SCENE_FLOAT4 normalToWorldX;
        ORIGO_SCENE_FLOAT4 normalToWorldY;
        ORIGO_SCENE_FLOAT4 normalToWorldZ;
    };

    ORIGO_SCENE_SHARED(CompositeIndices)
    {
        ORIGO_SCENE_UINT color;
        ORIGO_SCENE_UINT encodeSrgb;
        ORIGO_SCENE_UINT sourceWidth;
        ORIGO_SCENE_UINT sourceHeight;
        ORIGO_SCENE_UINT left;
        ORIGO_SCENE_UINT top;
        ORIGO_SCENE_UINT width;
        ORIGO_SCENE_UINT height;
    };

    ORIGO_SCENE_SHARED(ScatterIndices)
    {
        ORIGO_SCENE_UINT input;
        ORIGO_SCENE_UINT table;
        ORIGO_SCENE_UINT count;
        ORIGO_SCENE_UINT padding;
    };

    ORIGO_SCENE_SHARED(ProbeIndices)
    {
        ORIGO_SCENE_UINT output;
        ORIGO_SCENE_UINT instanceSlot;
        ORIGO_SCENE_UINT sectionIndex;
        ORIGO_SCENE_UINT padding;
    };

    ORIGO_SCENE_SHARED(ProbeResult)
    {
        ORIGO_SCENE_UINT valid;
        ORIGO_SCENE_UINT revisionLow;
        ORIGO_SCENE_UINT revisionHigh;
        ORIGO_SCENE_UINT serialLow;
        ORIGO_SCENE_UINT serialHigh;
        ORIGO_SCENE_UINT instanceSlot;
        ORIGO_SCENE_UINT instanceGeneration;
        ORIGO_SCENE_UINT geometrySlot;
        ORIGO_SCENE_UINT geometryGeneration;
        ORIGO_SCENE_UINT materialSlot;
        ORIGO_SCENE_UINT materialGeneration;
        ORIGO_SCENE_UINT flags;
        ORIGO_SCENE_UINT vertexCount;
        ORIGO_SCENE_UINT triangleCount;
        ORIGO_SCENE_UINT sectionCount;
        ORIGO_SCENE_UINT materialMapBase;
        ORIGO_SCENE_FLOAT4 baseColor;
        ORIGO_SCENE_FLOAT4 boundsMin;
        ORIGO_SCENE_FLOAT4 boundsMax;
        ORIGO_SCENE_FLOAT4 transformedPoint;
    };
}

#undef ORIGO_SCENE_UINT
#undef ORIGO_SCENE_FLOAT
#undef ORIGO_SCENE_FLOAT4
#undef ORIGO_SCENE_MATRIX
#undef ORIGO_SCENE_SHARED
#ifndef __cplusplus
#undef ORIGO_SCENE_TYPE
#endif
