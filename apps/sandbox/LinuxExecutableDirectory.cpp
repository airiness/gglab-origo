#include "ExecutableDirectory.h"

namespace origo::sandbox
{
    std::filesystem::path GetExecutableDirectory(std::error_code& error)
    {
        return std::filesystem::read_symlink("/proc/self/exe", error).parent_path();
    }
}
