#pragma once

#ifdef __cplusplus
#include <cstdint>
struct alignas(16) ColorInputs
{
    std::uint32_t source;
};
#else
// clang-format off
[__AttributeUsage(_AttributeTargets.Struct)]
struct OrigoSharedAttribute
{
    string cppType;
};
[OrigoShared("ColorInputs")]
struct ColorInputs
{
    uint source;
};
// clang-format on
#endif
