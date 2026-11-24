#include "sample_constants.slangh"

#ifdef ORIGO_SAMPLE_BOOSTED
#include "sample_boost.slangh"
#endif

public uint SampleValue(uint index)
{
    uint value = index * kSampleMultiplier;
#ifdef ORIGO_SAMPLE_BOOSTED
    value += kSampleBoost * ORIGO_SAMPLE_BOOSTED;
#endif
    return value;
}
