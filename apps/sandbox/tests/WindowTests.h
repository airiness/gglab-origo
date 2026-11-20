#pragma once

#include "../WindowHost.h"

namespace origo::sandbox::tests
{
    // Returns the window test requested on the command line, or an empty script.
    [[nodiscard]] WindowScript SelectWindowTest(const WindowOptions& options);
}
