#pragma once

#ifdef __cplusplus
#include <origo/shader/SharedTypes.h>

#include <cstdint>
#define ORIGO_PROBE_SHARED(Name, QualifiedName) struct alignas(16) Name
#define ORIGO_PROBE_UINT std::uint32_t
#define ORIGO_PROBE_UINT4 ::origo::shader::SharedVector<std::uint32_t, 4>
#else
[__AttributeUsage(_AttributeTargets.Struct)] struct OrigoSharedAttribute { string cppType; };
#define ORIGO_PROBE_SHARED(Name, QualifiedName) [OrigoShared(QualifiedName)] struct Name
#define ORIGO_PROBE_UINT uint
#define ORIGO_PROBE_UINT4 uint4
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
}

#undef ORIGO_PROBE_UINT4
#undef ORIGO_PROBE_UINT
#undef ORIGO_PROBE_SHARED
