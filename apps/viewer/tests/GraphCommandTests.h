#pragma once

#include <origo/rendergraph/Execution.h>

namespace origo::viewer::tests
{
    [[nodiscard]] bool SameCommand(const rendergraph::RecordedCommand& a,
                                   const rendergraph::RecordedCommand& b);
    void CheckGraphCommands();
}
