#pragma once

namespace origo::sandbox
{
    // Process exit codes. The test runners and scripts check these values.
    enum class ExitCode
    {
        Success = 0,
        // A graphics API or Win32 error, a failed check, an unusable adapter or a backend this
        // build leaves out.
        Failure = 1,
        // Malformed arguments, including an adapter UUID or LUID.
        InvalidArguments = 2
    };
}
