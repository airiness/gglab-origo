#pragma once

namespace origo::sandbox
{
    // Process exit codes. The test runners and scripts check these values.
    enum class ExitCode
    {
        Success = 0,
        // A Vulkan or Win32 error, a failed check, a terminal injected fault or an unusable
        // adapter.
        Failure = 1,
        // Malformed arguments, including an adapter UUID.
        InvalidArguments = 2
    };
}
