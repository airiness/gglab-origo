#pragma once

// Test the target platform with `#if ORIGO_PLATFORM(WINDOWS)`. A misspelled platform name or a
// missing include of this header fails to compile instead of selecting the other branch.
#define ORIGO_PLATFORM(name) ORIGO_PLATFORM_PRIVATE_##name()

#if defined(_WIN32)
#define ORIGO_PLATFORM_PRIVATE_WINDOWS() 1
#else
#define ORIGO_PLATFORM_PRIVATE_WINDOWS() 0
#endif
