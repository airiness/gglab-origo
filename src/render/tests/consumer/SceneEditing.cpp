#include "SceneTestSupport.h"

#include <origo/core/Require.h>

#include <array>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string_view>
#include <tuple>

namespace
{
    using namespace origo::render;
    using namespace origo::render::test;
    using detail::RenderSceneTestAccess;

    auto Snapshot(const RenderScene& scene)
    {
        const auto& state = RenderSceneTestAccess::Read(scene);
        return std::tuple{state.acceptedRevision, state.instances, state.geometries,
                          state.materials, state.materialMaps};
    }

    RenderScene MakeScene(uint32_t materialMapCapacity)
    {
        return Take(RenderScene::Create({.instanceCapacity = 8,
                                         .geometryCapacity = 4,
                                         .materialCapacity = 3,
                                         .materialMapCapacity = materialMapCapacity}),
                    "Scene creation failed");
    }

    void CheckSharedEdits()
    {
        auto scene = MakeScene(8);
        const auto red = Take(scene.CreateMaterial({{1, 0, 0, 1}}), "Red material creation failed");
        const auto green =
            Take(scene.CreateMaterial({{0, 1, 0, 1}}), "Green material creation failed");
        const auto blue = Take(scene.CreateMaterial({}), "Default material creation failed");
        const auto& state = RenderSceneTestAccess::Read(scene);
        const auto& blueSlot = state.materials[blue.GetSlot()];
        origo::core::Require(blueSlot.value->linearRgba == glm::vec4{0.0f},
                             "Every default material channel must be zero");
        constexpr glm::vec4 wideColor{2.0f, -0.25f, 0.5f, 1.25f};
        origo::core::Require(!scene.SetMaterialColor(blue, wideColor) &&
                                 blueSlot.value->linearRgba == wideColor,
                             "A finite linear color must preserve every channel without clamping");
        const auto colorRevision = state.acceptedRevision;
        origo::core::Require(!scene.SetMaterialColor(blue, wideColor) &&
                                 state.acceptedRevision == colorRevision,
                             "An identical color edit must preserve the accepted revision");
        origo::core::Require(!scene.SetMaterialColor(blue, {0, 0, 1, 1}),
                             "Blue material update failed");
        const auto shared = MakeGeometry(scene, {red, green});
        const auto single = MakeGeometry(scene, {green});
        const auto left = MakeInstance(scene, shared);
        const auto right = MakeInstance(scene, shared);
        origo::core::Require(!scene.SetMaterialOverride(right, 1, blue), "Override on R failed");

        const auto& leftSlot = state.instances[left.GetSlot()];
        const auto& rightSlot = state.instances[right.GetSlot()];
        const auto leftBefore = leftSlot;
        origo::core::Require(leftSlot.value->geometry == shared &&
                                 rightSlot.value->geometry == shared &&
                                 leftSlot.value->sections[0].material == red &&
                                 leftSlot.value->sections[1].material == green &&
                                 rightSlot.value->sections[0].material == red &&
                                 rightSlot.value->sections[1].material == blue,
                             "L and R must share geometry and resolve red/green and red/blue");
        const auto& sharedGeometry = state.geometries[shared.GetSlot()];
        origo::core::Require(sharedGeometry.value->boundsMin == glm::vec3{0.0f} &&
                                 sharedGeometry.value->boundsMax == glm::vec3{1, 1, 0},
                             "The CPU geometry must retain the planar bounds supplied by the host");
        const auto& redSlot = state.materials[red.GetSlot()];
        const auto& greenSlot = state.materials[green.GetSlot()];
        origo::core::Require(
            sharedGeometry.value->references == 2 && redSlot.value->references == 3 &&
                greenSlot.value->references == 3 && blueSlot.value->references == 1,
            "Geometry defaults and instance mappings must both hold material references");

        const auto revisionBeforeOverride = state.acceptedRevision;
        const auto originalStamp = rightSlot.value->sections[0].dirtyRevision;
        std::optional<SceneOverrideEdit> edit;
        origo::core::Require(
            !scene.SetMaterialOverride(right, 0, red, &edit) && edit &&
                edit->revision == state.acceptedRevision && !edit->previousOverride &&
                edit->binding == SceneSectionBinding{{right, 0}, shared, red, red, red} &&
                state.acceptedRevision == revisionBeforeOverride + 1 &&
                rightSlot.value->sections[0].overrideMaterial == red &&
                rightSlot.value->sections[0].dirtyRevision == originalStamp &&
                redSlot.value->references == 3,
            "An explicit default must only change the CPU edit state");
        const auto beforeRepeat = Snapshot(scene);
        origo::core::Require(!scene.SetMaterialOverride(right, 0, red, &edit) && !edit &&
                                 Snapshot(scene) == beforeRepeat,
                             "An identical override must be a no-op");
        origo::core::Require(
            !scene.SetMaterialOverride(right, 0, std::nullopt, &edit) && edit &&
                edit->revision == revisionBeforeOverride + 2 && edit->previousOverride == red &&
                edit->binding == SceneSectionBinding{{right, 0}, shared, red, {}, red} &&
                !rightSlot.value->sections[0].overrideMaterial &&
                rightSlot.value->sections[0].dirtyRevision == originalStamp,
            "Clearing an explicit default must preserve the pending write");
        const auto rejected = scene.SetMaterialOverride(right, 2, blue, &edit);
        origo::core::Require(rejected && rejected->kind == SceneErrorKind::InvalidSection &&
                                 !edit && state.acceptedRevision == revisionBeforeOverride + 2,
                             "Rejected edits must not return a previous acceptance");

        auto translated = leftSlot.value->objectToWorld;
        translated[3][0] = 5;
        const auto beforeTransform = Snapshot(scene);
        auto singular = translated;
        singular[1][1] = 0;
        const auto rejectedInstance =
            scene.CreateInstance({.geometry = shared, .objectToWorld = singular});
        const auto* createError = std::get_if<SceneError>(&rejectedInstance);
        origo::core::Require(
            createError && createError->kind == SceneErrorKind::InvalidTransform &&
                createError->operation == "CreateInstance" &&
                createError->field == "objectToWorld" && Snapshot(scene) == beforeTransform,
            "Creating an instance with a singular transform must preserve the scene");
        const auto invalid = scene.SetTransform(right, singular);
        const auto* rejectedId = invalid ? std::get_if<InstanceId>(&invalid->object) : nullptr;
        origo::core::Require(invalid && invalid->kind == SceneErrorKind::InvalidTransform &&
                                 invalid->operation == "SetTransform" &&
                                 invalid->field == "objectToWorld" && rejectedId &&
                                 *rejectedId == right && Snapshot(scene) == beforeTransform,
                             "A singular transform must preserve the scene");
        auto projective = translated;
        projective[0][3] = 0.25f;
        const auto invalidRow = scene.SetTransform(right, projective);
        origo::core::Require(invalidRow && invalidRow->kind == SceneErrorKind::InvalidTransform &&
                                 Snapshot(scene) == beforeTransform,
                             "A projective transform must preserve the scene");
        auto nonFinite = translated;
        nonFinite[3][0] = std::numeric_limits<float>::infinity();
        const auto invalidValue = scene.SetTransform(right, nonFinite);
        origo::core::Require(invalidValue &&
                                 invalidValue->kind == SceneErrorKind::InvalidTransform &&
                                 Snapshot(scene) == beforeTransform,
                             "A non-finite translation must preserve the scene");

        const glm::mat4 tinyScale{glm::vec4{1e-20f, 0, 0, 0}, glm::vec4{0, 1e-20f, 0, 0},
                                  glm::vec4{0, 0, 1e-20f, 0}, glm::vec4{0, 0, 0, 1}};
        origo::core::Require(!scene.SetTransform(right, tinyScale),
                             "An invertible tiny scale must be accepted");
        auto mirror = translated;
        mirror[0][0] = -1;
        origo::core::Require(!scene.SetTransform(right, mirror),
                             "An invertible mirror must be accepted");
        const glm::mat4 asymmetric{glm::vec4{0, 2, 0, 0}, glm::vec4{-3, 0, 0, 0},
                                   glm::vec4{0, 0, 4, 0}, glm::vec4{5, 7, 11, 1}};
        origo::core::Require(
            !scene.SetTransform(right, asymmetric) &&
                rightSlot.value->objectToWorld * glm::vec4{1, 2, 3, 1} == glm::vec4{-1, 9, 23, 1} &&
                leftSlot == leftBefore,
            "A stored GLM transform must preserve column order and leave L untouched");
        origo::core::Require(!scene.SetTransform(right, translated), "Translation on R failed");
        origo::core::Require(!scene.SetRasterEnabled(right, false) &&
                                 !rightSlot.value->rasterEnabled && leftSlot.value->rasterEnabled,
                             "The raster participation flag must only affect R");

        const auto rightBase = rightSlot.value->materialMap.base;
        const auto rightMapId = rightSlot.value->materialMapId;
        origo::core::Require(!scene.SetInstanceGeometry(right, single), "Shrink to J failed");
        origo::core::Require(leftSlot == leftBefore && rightSlot.value->geometry == single &&
                                 rightSlot.value->objectToWorld == translated &&
                                 rightSlot.value->materialMap.base == rightBase &&
                                 rightSlot.value->materialMapId == rightMapId &&
                                 rightSlot.value->sections.size() == 1 &&
                                 rightSlot.value->sections[0].material == green &&
                                 !rightSlot.value->sections[0].overrideMaterial,
                             "Shrinking R must keep its base, resolve J's default, and preserve L");
        origo::core::Require(
            sharedGeometry.value->references == 1 && redSlot.value->references == 2 &&
                greenSlot.value->references == 4 && blueSlot.value->references == 0,
            "Replacement must apply the geometry and per-section reference differences");
        const auto beforeRejectedDestroy = Snapshot(scene);
        const auto inUseGeometry = scene.DestroyGeometry(shared);
        const auto inUseMaterial = scene.DestroyMaterial(green);
        origo::core::Require(inUseGeometry && inUseGeometry->kind == SceneErrorKind::InUse &&
                                 inUseMaterial && inUseMaterial->kind == SceneErrorKind::InUse &&
                                 Snapshot(scene) == beforeRejectedDestroy,
                             "Referenced geometry and material must stay alive");
        const auto removedSection = scene.SetMaterialOverride(right, 1, blue);
        origo::core::Require(
            removedSection && removedSection->kind == SceneErrorKind::InvalidSection &&
                removedSection->sectionIndex == 1u && Snapshot(scene) == beforeRejectedDestroy,
            "J's removed section must be rejected without state changes");

        origo::core::Require(
            !scene.SetInstanceGeometry(right, shared) &&
                rightSlot.value->materialMap.base == rightBase &&
                rightSlot.value->materialMapId == rightMapId &&
                rightSlot.value->sections[1].dirtyRevision == state.acceptedRevision,
            "Expanding into the right neighbor must keep the base and mark the new section");

        const auto larger = MakeGeometry(scene, {red, green, blue});
        const auto blocker = MakeInstance(scene, single);
        origo::core::Require(state.instances[blocker.GetSlot()].value->materialMap.base == 4,
                             "Blocker must occupy R's right neighbor");
        origo::core::Require(!scene.SetInstanceGeometry(right, larger),
                             "Migration to a contiguous hole failed");
        const auto& migrated = *state.instances[right.GetSlot()].value;
        origo::core::Require(migrated.materialMap.base == 5 &&
                                 migrated.materialMapId != rightMapId &&
                                 migrated.sections[0].dirtyRevision == state.acceptedRevision &&
                                 migrated.sections[1].dirtyRevision == state.acceptedRevision &&
                                 migrated.sections[2].dirtyRevision == state.acceptedRevision &&
                                 state.instances[left.GetSlot()] == leftBefore,
                             "Migration must mark the whole allocation and preserve L");
        const auto reused = MakeInstance(scene, shared);
        const auto& reusedMap = *state.instances[reused.GetSlot()].value;
        origo::core::Require(
            reusedMap.materialMap.base == rightBase && reusedMap.materialMapId != rightMapId &&
                reusedMap.sections[0].dirtyRevision == state.acceptedRevision &&
                reusedMap.sections[1].dirtyRevision == state.acceptedRevision,
            "A freed base must get a new allocation identity and new pending writes");
        origo::core::Require(!scene.DestroyInstance(left) && !scene.DestroyInstance(reused) &&
                                 !scene.DestroyGeometry(shared),
                             "G can be destroyed after its last instance is removed");
        const auto stale = scene.SetTransform(left, translated);
        origo::core::Require(stale && stale->kind == SceneErrorKind::StaleId,
                             "Deleted instance ID must be stale");
    }

    void CheckMigrationRollback()
    {
        auto scene = MakeScene(12);
        const auto material =
            Take(scene.CreateMaterial({{1, 0, 0, 1}}), "Material creation failed");
        const auto pair = MakeGeometry(scene, {material, material});
        const auto four = MakeGeometry(scene, {material, material, material, material});
        MakeInstance(scene, pair);                    // [0, 2)
        const auto right = MakeInstance(scene, pair); // [2, 4)
        MakeInstance(scene, pair);                    // [4, 6)
        const auto hole = MakeInstance(scene, pair);  // [6, 8)
        MakeInstance(scene, pair);                    // [8, 10)
        origo::core::Require(!scene.DestroyInstance(hole),
                             "Failed to open a hole for the fragmentation test");
        const auto& state = RenderSceneTestAccess::Read(scene);
        const auto stats = state.materialMaps.GetStats();
        origo::core::Require(stats.live == 8 && stats.free == 4 && stats.largestFreeRange == 2 &&
                                 stats.highWater == 10,
                             "The fixture must have four free entries split across two holes");
        const auto before = Snapshot(scene);

        const auto failure = scene.SetInstanceGeometry(right, four);
        origo::core::Require(
            failure && failure->kind == SceneErrorKind::OutOfCapacity && failure->materialMap &&
                failure->materialMap->requestedEntries == 4 &&
                failure->materialMap->capacity == 12 && failure->materialMap->largestFreeRange == 2,
            "Two free runs of length two must reject a contiguous four-entry migration");
        origo::core::Require(
            Snapshot(scene) == before,
            "Failed migration must preserve slots, bindings, references, free ranges and stamps");
        const auto failedCreate = scene.CreateInstance({.geometry = four});
        const auto* createError = std::get_if<SceneError>(&failedCreate);
        origo::core::Require(createError && createError->kind == SceneErrorKind::OutOfCapacity &&
                                 Snapshot(scene) == before,
                             "Failed creation must preserve every slot and map range");

        const std::array duplicates{MaterialOverride{0, material}, MaterialOverride{0, material}};
        const auto duplicate = scene.SetInstanceGeometry(right, pair, duplicates);
        origo::core::Require(duplicate && duplicate->kind == SceneErrorKind::DuplicateOverride &&
                                 duplicate->sectionIndex == 0u && Snapshot(scene) == before,
                             "Duplicate overrides must preserve the previously accepted mapping");

        constexpr auto maxCount = std::numeric_limits<uint32_t>::max();
        const std::array overflow{GeometrySection{0, maxCount - 1, material},
                                  GeometrySection{maxCount - 1, 2, material}};
        const auto invalidGeometry = scene.CreateGeometry(
            {.vertexCount = 3, .triangleCount = maxCount, .sections = overflow});
        const auto* geometryError = std::get_if<SceneError>(&invalidGeometry);
        origo::core::Require(
            geometryError && geometryError->kind == SceneErrorKind::InvalidGeometry &&
                geometryError->sectionIndex == 1u && Snapshot(scene) == before,
            "A section whose end would wrap must be rejected without owning references");

        const std::array oneSection{GeometrySection{0, 1, material}};
        const auto checkInvalidBounds = [&](const glm::vec3& min, const glm::vec3& max)
        {
            const auto invalid = scene.CreateGeometry({.vertexCount = 3,
                                                       .triangleCount = 1,
                                                       .boundsMin = min,
                                                       .boundsMax = max,
                                                       .sections = oneSection});
            const auto* error = std::get_if<SceneError>(&invalid);
            origo::core::Require(error && error->kind == SceneErrorKind::InvalidGeometry &&
                                     error->field == "bounds" && Snapshot(scene) == before,
                                 "Invalid AABB must be rejected without editing the scene");
        };
        const glm::vec3 zero{0.0f};
        for (glm::length_t axis = 0; axis < zero.length(); ++axis)
        {
            auto invertedMin = zero;
            invertedMin[axis] = 1.0f;
            checkInvalidBounds(invertedMin, zero);
        }
        checkInvalidBounds({0, -std::numeric_limits<float>::infinity(), 0}, zero);
        checkInvalidBounds(zero, {0, 0, std::numeric_limits<float>::quiet_NaN()});

        const auto next = MakeInstance(scene, pair);
        origo::core::Require(
            next.GetSlot() == 5 && next.GetGeneration() == 1 &&
                state.instances[next.GetSlot()].value->materialMap.base == 6,
            "A later successful create must take the original next slot and first fitting hole");
    }
}

int main(int argc, char** argv)
{
    try
    {
        const std::string_view test = argc == 2 ? argv[1] : "";
        if (test == "shared")
        {
            CheckSharedEdits();
        }
        else if (test == "geometry")
        {
            CheckGeometryData();
        }
        else if (test == "rollback")
        {
            CheckMigrationRollback();
        }
        else if (test == "freeze")
        {
            CheckFrozenEdits();
        }
        else if (test == "ranges")
        {
            CheckRangeRetirement();
        }
        else if (test == "slots")
        {
            CheckSlotRetirement();
        }
        else if (test == "storage")
        {
            CheckSceneStoragePlan();
        }
        else if (test == "packing")
        {
            CheckGeometryStorage();
        }
        else if (test == "residency")
        {
            CheckGeometryResidency();
        }
        else if (test == "addressing")
        {
            CheckGeometryAddressing();
        }
        else
        {
            throw std::runtime_error("Unknown RenderScene test");
        }
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
