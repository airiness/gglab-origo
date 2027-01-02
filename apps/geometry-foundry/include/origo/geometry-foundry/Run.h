#pragma once

#include <origo/app/Run.h>

namespace origo::foundry
{
    [[nodiscard]] app::RunResult Run(int argc, const char* const* argv);
}
