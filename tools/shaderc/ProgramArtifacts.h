#pragma once

#include <filesystem>

namespace origo::shaderc
{
    class CompiledProgram;
    struct ShaderProgram;

    void WriteProgramArtifacts(const ShaderProgram& declaration, const CompiledProgram& compiled,
                               const std::filesystem::path& outputDirectory,
                               const std::filesystem::path& stamp);
}
