#include <origo/platform/ExecutableDirectory.h>

namespace origo::platform
{
    std::variant<std::filesystem::path, std::error_code> GetExecutableDirectory()
    {
        std::error_code error;
        auto path = std::filesystem::read_symlink("/proc/self/exe", error);
        if (error)
        {
            return error;
        }
        return path.parent_path();
    }
}
