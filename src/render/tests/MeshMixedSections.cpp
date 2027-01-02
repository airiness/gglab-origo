#include "MeshEvidence.h"

#include <array>
#include <numeric>

namespace origo::render::test::mesh
{
    MixedSections::MixedSections(bool dynamic)
        : EvidenceScene(dynamic ? SceneDesc{2, 2, 2, 12} : kScene)
    {
        // Reverse the 64-pixel viewport at z = -2. Centers stay clear of all
        // edges, including the sloped edge of each 5 by 6 pixel triangle.
        constexpr uint32_t grid = 6;
        constexpr uint32_t triangles = grid * grid;
        constexpr uint32_t vertices = 3 * triangles;
        constexpr uint32_t pitch = 8;
        const auto point = [](uint32_t x, uint32_t y)
        {
            constexpr float scale = 4.0f / kSide;
            return glm::vec3{float(x) * scale - 2, 2 - float(y) * scale, 0};
        };
        std::array<glm::vec3, vertices> positions;
        std::array<uint32_t, vertices> indices;
        for (uint32_t i = 0; i < triangles; ++i)
        {
            const auto x = (1 + i % grid) * pitch;
            const auto y = (1 + i / grid) * pitch;
            positions[3 * i] = point(x, y);
            positions[3 * i + 1] = point(x, y + 6);
            positions[3 * i + 2] = point(x + 5, y);
        }
        std::iota(indices.begin(), indices.end(), 0u);
        const std::array sections{GeometrySection{0, 1, red}, GeometrySection{1, 33, green},
                                  GeometrySection{34, 2, red}};
        const auto create = [&]
        {
            return Take(scene.CreateGeometry({vertices, triangles, point(pitch, grid * pitch + 6),
                                              point(grid * pitch + 5, pitch), sections},
                                             {positions, indices, {}}));
        };
        geometry = create();
        if (dynamic)
        {
            // Both faces are red. Only identity changes at full capacity.
            for (uint32_t i = 0; i < 3; ++i)
            {
                std::swap(indices[i], indices[3 * sections.back().firstTriangle + i]);
            }
            alternate = create();
            Require(geometry.GetSlot() != alternate->GetSlot() &&
                        geometry.GetGeneration() == alternate->GetGeneration(),
                    "Expected two live geometries of the same generation");
        }
        a = Take(scene.CreateInstance({alternate.value_or(geometry)}));
        view.worldToView[3] = {0, 0, -2, 1};
    }

    void CheckMixedBudget(const SceneShaderArtifacts& shaders)
    {
        // One instance fits exactly. A second instance doubles demand even if
        // the experiment retains only a single section of the shared geometry.
        auto limits = kLimits;
        limits.totalGroupCount = MixedSections::kGroups;
        rhi::test::TestDevice script(kHeap, false, 64 * 1024, limits);
        auto& device = script.GetDevice();
        MixedSections sample;
        auto session = Take(SceneSession::Create(device, sample.scene, shaders, kBytes));
        try
        {
            SceneViewRequest request{.view = sample.view, .includeGraphDiagnostics = true};
            request.mesh.emplace().experimentalCapacity = MixedSections::kSections;
            const auto accept = [&]
            {
                const auto before = session->GetState();
                const auto frame = Take(session->SubmitView(request));
                const auto& publication = frame.publication;
                Complete(device, publication.point, &script);
                Require(publication.sequence == before.sequence + 1 && frame.mesh &&
                            frame.mesh->indirectDraws == 1 && !frame.mesh->mayTruncate &&
                            frame.mesh->capacity == MixedSections::kSections,
                        "Mixed budget recovery switched paths or lost work");
                CheckBindings(*std::get<std::shared_ptr<const SceneGraphDiagnostics>>(
                                  publication.graphDiagnostics),
                              MixedSections::kSections, MixedSections::kGroups);
                static_cast<void>(session->Poll());
                std::cout << "mixed budget accepted sequence=" << publication.sequence << '\n';
            };
            accept();
            const auto extra = Take(sample.scene.CreateInstance({sample.geometry}));
            for (const auto capacity : {2 * MixedSections::kSections, 1u})
            {
                request.mesh->experimentalCapacity = capacity;
                const auto before = session->GetState();
                const auto submissions = script.GetObservationCounts().submissions;
                const auto draws = script.GetRecordedMeshDraws().size();
                const auto result = std::get<SceneSessionError>(session->SubmitView(request));
                const auto& failure = std::get<GeometryWorkError>(result.cause);
                const auto after = session->GetState();
                Require(result.kind == SceneSessionErrorKind::InvalidWork &&
                            failure.resource == "mesh" && failure.field == "totalGroupCount" &&
                            failure.actual == 2 * MixedSections::kGroups &&
                            failure.expected == MixedSections::kGroups &&
                            after.sequence == before.sequence &&
                            after.publishedRevision == before.publishedRevision &&
                            script.GetObservationCounts().submissions == submissions &&
                            script.GetRecordedMeshDraws().size() == draws,
                        "Insufficient group budget must reject before publication");
                std::cout << "mixed budget rejected capacity=" << capacity
                          << " required=" << failure.actual << " limit=" << failure.expected
                          << " sequence=" << after.sequence << '\n';
            }
            Require(!sample.scene.SetRasterEnabled(extra, false), "Cannot restore demand");
            request.mesh->experimentalCapacity = MixedSections::kSections;
            accept();
            Require(session->Close().canDestroy, "Mixed budget session still busy");
        }
        catch (...)
        {
            if (auto point = session->Close().settlement.pendingPoint)
            {
                script.Complete(*point);
            }
            static_cast<void>(session->Close());
            throw;
        }
        Require(!script.HasBackendViolations(), "Mixed budget lifetime violation");
    }
}
