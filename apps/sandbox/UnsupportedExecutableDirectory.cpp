#include "ExecutableDirectory.h"

namespace origo::sandbox
{
    std::filesystem::path GetExecutableDirectory(std::error_code& error)
    {
        error = std::make_error_code(std::errc::operation_not_supported);
        return {};
    }
}
