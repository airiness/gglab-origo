#pragma once

#include <origo/shader/ShaderContainer.h>

#include <vector>

namespace origo::shader
{
    // Offline authoring entry point. The runtime reads the same format via ShaderContainer.
    [[nodiscard]] std::variant<std::vector<std::byte>, ContainerError>
    EncodeShaderContainer(ShaderIdentity identity, ShaderProvenance provenance,
                          std::span<const ShaderEntry> entries);
}
