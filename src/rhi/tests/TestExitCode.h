#pragma once

namespace origo::rhi::tests
{
    enum class ExitCode
    {
        Success = 0,
        Failure = 1,
        InvalidArguments = 2,
        PresentModeRejected = 3,
        NoAdapter = 77
    };
}
