#pragma once

#include <origo/shader/ShaderContainer.h>

#include <vector>

namespace origo::shader
{
    [[nodiscard]] std::variant<std::vector<std::byte>, ContainerError>
    EncodeShaderContainer(ShaderIdentity identity, ShaderProvenance provenance,
                          std::span<const ShaderEntry> entries);
}
