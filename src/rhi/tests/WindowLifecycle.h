#pragma once

#include <origo/rhi/Instance.h>

#include <string_view>

namespace origo::rhi::tests
{
    using WindowPipeline = OwnedGraphicsPipeline (*)(Device&, TextureFormat);

    int RunWindow(BackendKind backend, const std::optional<AdapterRequest>& request,
                  std::string_view desktop, std::optional<BindlessDesc> bindings = {},
                  WindowPipeline triangle = nullptr);
}
