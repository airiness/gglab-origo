#include "SceneTestSupport.h"

#include <origo/core/Require.h>

#include <algorithm>
#include <array>
#include <limits>

namespace origo::render::test
{
    namespace
    {
        using namespace detail;

        constexpr std::array<glm::vec3, 4> kPositions{{{0, 0, 0}, {1, 0, 0}, {1, 1, 0}, {0, 1, 0}}};
        constexpr std::array<uint32_t, 6> kIndices{0, 1, 2, 0, 2, 3};
        constexpr std::array<glm::vec3, 4> kNormals{{{0, 0, 1}, {0, 0, 1}, {0, 0, 1}, {0, 0, 1}}};

        void CheckValidation(RenderScene& scene, GeometryDesc desc, MaterialId material)
        {
            const auto& state = RenderSceneTestAccess::Read(scene);
            const auto revision = state.acceptedRevision;
            const auto geometries = state.geometries;
            const auto materials = state.materials;
            const auto instances = state.instances;
            const auto reject = [&](GeometryDesc invalidDesc, GeometryDataView invalidData,
                                    std::string_view field,
                                    SceneErrorKind kind = SceneErrorKind::InvalidGeometry)
            {
                const auto result = scene.CreateGeometry(invalidDesc, invalidData);
                const auto* error = std::get_if<SceneError>(&result);
                core::Require(error && error->kind == kind && error->field == field, field);
                core::Require(state.acceptedRevision == revision &&
                                  state.geometries == geometries && state.materials == materials &&
                                  state.instances == instances,
                              "Rejected geometry changed the accepted scene");
            };

            const GeometryDataView valid{kPositions, kIndices, kNormals};
            reject(desc, {}, "positions");
            reject(desc, {std::span{kPositions}.first(3), kIndices, {}}, "positions");
            auto positions = kPositions;
            positions[2].z = std::numeric_limits<float>::quiet_NaN();
            reject(desc, {positions, kIndices, {}}, "positions");
            positions[2].z = 1;
            reject(desc, {positions, kIndices, {}}, "bounds");
            reject(desc, {kPositions, std::span{kIndices}.first(5), {}}, "triangleIndices");
            auto indices = kIndices;
            indices.back() = desc.vertexCount;
            reject(desc, {kPositions, indices, {}}, "triangleIndices");
            reject(desc, {kPositions, kIndices, std::span{kNormals}.first(3)}, "normals");
            auto normals = kNormals;
            normals.back() = {0, 0, 0};
            reject(desc, {kPositions, kIndices, normals}, "normals");
            normals.back().y = std::numeric_limits<float>::infinity();
            reject(desc, {kPositions, kIndices, normals}, "normals");

            const std::array gap{GeometrySection{1, 1, material}};
            const std::array missingMaterial{GeometrySection{0, 2, {}}};
            auto invalid = desc;
            invalid.sections = gap;
            reject(invalid, valid, "sections");
            invalid.sections = missingMaterial;
            reject(invalid, valid, "defaultMaterial", SceneErrorKind::InvalidId);

            constexpr uint32_t maxCount = std::numeric_limits<uint32_t>::max();
            const std::array hugeSections{GeometrySection{0, maxCount, material}};
            invalid = desc;
            invalid.triangleCount = maxCount;
            invalid.sections = hugeSections;
            reject(invalid, valid, "triangleCount");
            invalid = desc;
            invalid.vertexCount = maxCount;
            reject(invalid, valid, "geometryBytes");
            // Each individual stream fits, but their combined byte range does not.
            invalid.vertexCount = maxCount / 12;
            reject(invalid, valid, "geometryBytes");
        }
    }

    void CheckGeometryData()
    {
        auto scene = Take(RenderScene::Create({2, 2, 1, 4}), "Scene creation failed");
        auto& state = RenderSceneTestAccess::Edit(scene);
        const auto material =
            Take(scene.CreateMaterial({{1, 0, 0, 1}}), "Material creation failed");
        const std::array sections{GeometrySection{0, 2, material}};
        const GeometryDesc desc{4, 2, {0, 0, 0}, {1, 1, 0}, sections};

        const GeometryId original = [&]
        {
            auto positions = kPositions;
            auto indices = kIndices;
            auto normals = kNormals;
            auto sourceSections = sections;
            auto sourceDesc = desc;
            sourceDesc.sections = sourceSections;
            auto id = Take(scene.CreateGeometry(sourceDesc, {positions, indices, normals}),
                           "Geometry with data must be accepted");
            positions[0] = {9, 9, 9};
            indices[0] = 3;
            normals[0] = {1, 0, 0};
            sourceSections[0].defaultMaterial = {};
            return id;
        }();

        const auto left = MakeInstance(scene, original);
        const auto right = MakeInstance(scene, original);
        CheckValidation(scene, desc, material);
        const auto candidate = Take(state.Freeze(), "Freeze of geometry data failed");
        const auto& geometryWrite = candidate.Get().geometries.front().record;
        const auto& stored = state.geometries[original.GetSlot()].value;
        core::Require(geometryWrite.data && stored->data == geometryWrite.data &&
                          stored->sections[0] == sections[0] &&
                          std::ranges::equal(geometryWrite.data->positions, kPositions) &&
                          std::ranges::equal(geometryWrite.data->triangleIndices, kIndices) &&
                          std::ranges::equal(geometryWrite.data->normals, kNormals),
                      "Frozen geometry must keep the original owned streams and copied sections");

        const GeometryDataView noNormals{kPositions, kIndices, {}};
        const auto replacement = Take(scene.CreateGeometry(desc, noNormals),
                                      "Geometry without optional normals must be accepted");
        core::Require(!scene.SetInstanceGeometry(left, replacement), "Left geometry rebind failed");
        const auto inUse = scene.DestroyGeometry(original);
        core::Require(inUse && inUse->kind == SceneErrorKind::InUse,
                      "Right must keep the shared original alive");
        core::Require(!scene.SetInstanceGeometry(right, replacement) &&
                          !scene.DestroyGeometry(original),
                      "Original geometry must be removable after both instances rebind");
        core::Require(!state.geometries[original.GetSlot()].value &&
                          std::ranges::equal(geometryWrite.data->positions, kPositions),
                      "Deleting the original must preserve its frozen data");
        core::Require(!state.Settle(candidate, {SceneSubmitStatus::Submitted, {1, 1}}),
                      "Original candidate settlement failed");

        const auto next = Take(state.Freeze(), "Replacement freeze failed");
        core::Require(
            next.Get().geometries.size() == 2 && !next.Get().geometries[0].record.data &&
                next.Get().geometries[1].record.data &&
                next.Get().geometries[1].record.data->normals.empty(),
            "Replacement publication must contain an empty tombstone and the new payload");
        core::Require(!state.Settle(next, {SceneSubmitStatus::Submitted, {1, 2}}),
                      "Replacement candidate settlement failed");
        const auto full = scene.CreateGeometry(desc, noNormals);
        const auto* capacity = std::get_if<SceneError>(&full);
        core::Require(capacity && capacity->kind == SceneErrorKind::OutOfCapacity,
                      "An in-flight geometry slot must remain unavailable");

        core::Require(!state.CollectCompleted([](SceneCompletionPoint)
                                              { return SceneCompletionStatus::Completed; }),
                      "Geometry slot retirement failed");
        const auto recycled = Take(scene.CreateGeometry(desc, noNormals), "Geometry reuse failed");
        core::Require(recycled.GetSlot() == original.GetSlot() &&
                          recycled.GetGeneration() == original.GetGeneration() + 1 &&
                          std::ranges::equal(geometryWrite.data->triangleIndices, kIndices),
                      "Slot reuse must advance its generation and preserve older frozen records");
    }
}
