#pragma once

#include <origo/rhi/AdapterInfo.h>

namespace origo::sandbox
{
    int RunWindow(std::optional<rhi::AdapterUuid> requestedAdapter);
}
