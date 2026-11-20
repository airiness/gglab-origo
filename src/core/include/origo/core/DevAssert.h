#pragma once

#if ORIGO_DEVELOPMENT_BUILD
#include <cstdio>
#include <cstdlib>

namespace origo::core
{
    [[noreturn]] inline void FailDevAssert(const char* expression, const char* file,
                                           int line) noexcept
    {
        std::fprintf(stderr, "%s(%d): ORIGO_DEV_ASSERT(%s) failed\n", file, line, expression);
        std::fflush(stderr);
        std::abort();
    }
}

#define ORIGO_DEV_ASSERT(expression)                                                               \
    ((expression) ? static_cast<void>(0)                                                           \
                  : ::origo::core::FailDevAssert(#expression, __FILE__, __LINE__))
#else
#define ORIGO_DEV_ASSERT(expression) static_cast<void>(0)
#endif
