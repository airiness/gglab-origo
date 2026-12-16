#include "SceneShaders.h"

#include <origo/core/BinaryFile.h>

#include <stdexcept>
#include <utility>

namespace origo::viewer
{
    namespace
    {
        std::vector<std::byte> ReadSceneShader(const std::filesystem::path& path)
        {
            auto loaded = core::ReadBinaryFile(path);
            if (auto* bytes = std::get_if<std::vector<std::byte>>(&loaded);
                bytes && !bytes->empty())
            {
                return std::move(*bytes);
            }
            if (const auto* error = std::get_if<core::BinaryFileError>(&loaded))
            {
                switch (*error)
                {
                case core::BinaryFileError::Open:
                    throw std::runtime_error("cannot open required scene shader: " + path.string());
                case core::BinaryFileError::Read:
                    throw std::runtime_error("cannot read required scene shader: " + path.string());
                case core::BinaryFileError::Size:
                    break;
                }
            }
            throw std::runtime_error("missing shader contents: " + path.string());
        }
    }

    SceneShaders SceneShaders::Load(const std::filesystem::path& directory, bool includeView,
                                    std::optional<render::GeometryWorkInspection> inspection)
    {
        SceneShaders result{ReadSceneShader(directory / "ClearSceneTable.orsc"),
                            ReadSceneShader(directory / "ScatterSceneTable.orsc"),
                            ReadSceneShader(directory / "ProbeScene.orsc")};
        if (includeView)
        {
            result.geometry = ReadSceneShader(directory / "Geometry.orsc");
            result.clearGeometry = ReadSceneShader(directory / "ClearGeometry.orsc");
            result.composite = ReadSceneShader(directory / "Composite.orsc");
            if (inspection)
            {
                result.clearCompactWork = ReadSceneShader(directory / "ClearCompactWork.orsc");
                result.appendWork = ReadSceneShader(directory / "AppendWork.orsc");
                result.finalizeWork = ReadSceneShader(directory / "FinalizeWork.orsc");
                if (*inspection == render::GeometryWorkInspection::Detailed)
                {
                    result.clearFixed = ReadSceneShader(directory / "ClearFixedWork.orsc");
                    result.buildFixed = ReadSceneShader(directory / "BuildFixedWork.orsc");
                    result.clearChecks = ReadSceneShader(directory / "ClearWorkChecks.orsc");
                    result.consume = ReadSceneShader(directory / "ConsumeWork.orsc");
                }
            }
        }
        return result;
    }
}
