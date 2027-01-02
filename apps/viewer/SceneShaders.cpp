#include "SceneShaders.h"

#include <ViewerPrograms.h>
#include <origo/core/BinaryFile.h>
#include <origo/core/Fnv1a.h>
#include <origo/core/Require.h>

#include <format>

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
                                    std::optional<render::GeometryWorkInspection> inspection,
                                    bool includeMesh)
    {
        core::Require(!includeMesh || includeView, "Mesh requires view programs");
        const auto read = [&](const programs::Program& program)
        {
            const auto path = directory / program.filename;
            auto bytes = ReadSceneShader(path);
            // Direct also supports explicit replacement programs for compute investigations.
            if (includeMesh)
            {
                auto actual = core::kFnv1aOffsetBasis;
                core::AppendFnv1aBytes(actual, bytes);
                if (actual != program.checksum)
                {
                    throw std::runtime_error(
                        std::format("Mesh scene shader {}: checksum {:016x} (expected {:016x})",
                                    path.string(), actual, program.checksum));
                }
            }
            return bytes;
        };
        SceneShaders result{read(programs::ClearSceneTable), read(programs::ScatterSceneTable),
                            read(programs::ProbeScene)};
        if (includeView)
        {
            result.geometry = read(programs::Geometry);
            result.clearGeometry = read(programs::ClearGeometry);
            result.composite = read(programs::Composite);
            if (includeMesh || inspection)
            {
                result.clearCompactWork = read(programs::ClearCompactWork);
                result.appendWork = read(programs::AppendWork);
                result.finalizeWork = read(programs::FinalizeWork);
                if (inspection == render::GeometryWorkInspection::Detailed)
                {
                    result.clearFixed = read(programs::ClearFixedWork);
                    result.buildFixed = read(programs::BuildFixedWork);
                    result.clearChecks = read(programs::ClearWorkChecks);
                    result.consume = read(programs::ConsumeWork);
                }
            }
        }
        if (includeMesh)
        {
            result.mesh =
                MeshPrograms{read(programs::ClearMeshGroups), read(programs::ExpandMeshGroups),
                             read(programs::FinalizeMeshDraw), read(programs::MeshVisibility),
                             read(programs::ResolveVisibility)};
        }
        return result;
    }
}
