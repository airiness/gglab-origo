#pragma once

#include "shaders/SceneLayout.h"

#include <origo/render/test/FrustumReference.h>

#include <memory>
#include <string_view>

namespace origo::render::detail
{
    struct GeometryData;
}

namespace origo::render::test
{
    struct ConsumptionInputs
    {
        struct Instance
        {
            FrustumInstance frustum;
            uint32_t geometrySlot;
            std::shared_ptr<const detail::GeometryData> data;
            size_t firstSection;
        };

        struct Section
        {
            uint32_t firstTriangle;
            uint32_t triangleCount;
            MaterialId material;
        };

        uint64_t sceneId;
        uint64_t revision;
        bool cull;
        std::vector<Instance> instances;
        std::vector<Section> sections;
        std::vector<GeometryWorkItem> enabled;
    };

    // The fixture has access to the private scene type. Retain only immutable source arrays;
    // instance bindings, section ranges and overrides can change before the next Poll.
    template <typename Scene>
    [[nodiscard]] std::shared_ptr<const ConsumptionInputs>
    CaptureConsumptionInputs(const Scene& scene, bool cull)
    {
        auto inputs = std::make_shared<ConsumptionInputs>();
        inputs->sceneId = scene.id;
        inputs->revision = scene.acceptedRevision;
        inputs->cull = cull;
        inputs->instances.resize(scene.instances.size());
        for (uint32_t slot = 0; slot < scene.instances.size(); ++slot)
        {
            const auto& entry = scene.instances[slot];
            if (!entry.value || !entry.value->rasterEnabled)
            {
                continue;
            }
            const auto& instance = *entry.value;
            const auto geometrySlot = instance.geometry.GetSlot();
            const auto& geometry = *scene.geometries[geometrySlot].value;
            const GeometryWorkItem first{slot, 0, entry.generation,
                                         instance.geometry.GetGeneration()};
            inputs->instances[slot] = {
                {first, instance.materialMap.base, static_cast<uint32_t>(geometry.sections.size()),
                 instance.objectToWorld, geometry.boundsMin, geometry.boundsMax},
                geometrySlot,
                geometry.data,
                inputs->sections.size()};
            for (uint32_t s = 0; s < geometry.sections.size(); ++s)
            {
                const auto& section = geometry.sections[s];
                const auto material =
                    instance.sections[s].overrideMaterial.value_or(section.defaultMaterial);
                inputs->sections.push_back(
                    {section.firstTriangle, section.triangleCount, material});
                inputs->enabled.push_back({slot, s, entry.generation, first.geometryGeneration});
            }
        }
        return inputs;
    }

    [[nodiscard]] uint32_t ExpectedStatus(ConsumptionFault fault);

    void CheckConsumption(const ConsumptionInputs& inputs, const ObservedWork& result,
                          ConsumptionFault fault = ConsumptionFault::None,
                          std::optional<GeometryWorkItem> target = {});

    void CheckConsumption(const ConsumptionInputs& inputs, ObservedWork& result,
                          std::span<const SceneAbi::WorkCheck> records, ConsumptionFault fault);

    // Challenge content alone, leaving the already-verified receipt and view untouched.
    void ExpectConsumptionDifference(const ConsumptionInputs& inputs, const ObservedWork& result,
                                     std::string_view field, size_t index = 0);
}
