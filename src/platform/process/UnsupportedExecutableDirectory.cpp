#include <origo/platform/ExecutableDirectory.h>

namespace origo::platform
{
    std::variant<std::filesystem::path, std::error_code> GetExecutableDirectory()
    {
        return std::make_error_code(std::errc::operation_not_supported);
    }
}
