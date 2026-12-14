#pragma once

#include "SceneGpu.h"

#include <origo/render/SceneSession.h>

namespace origo::render
{
    struct SceneSession::Impl
    {
        static constexpr size_t kProbeLimit = 4;
        static constexpr size_t kProbeGroups = 2;

        struct ProbeIdentity
        {
            SceneProbeRequest request;
            GeometryId geometry;
            MaterialId material;
        };

        struct ProbeGroup
        {
            std::optional<ScenePublishReceipt> publication;
            std::array<ProbeIdentity, kProbeLimit> identities;
            size_t count;
            std::vector<detail::SceneReadback> readbacks;
        };

        struct WorkGroup
        {
            std::optional<ScenePublishReceipt> publication;
            SceneViewDesc view;
            glm::mat4 worldToClip{1};
            std::optional<detail::SceneReadback> fixed;
        };

        Impl(rhi::Device& device, RenderScene::Impl& scene, std::unique_ptr<detail::SceneGpu> gpu);
        [[nodiscard]] SceneSettlement Advance();
        [[nodiscard]] SceneSettlement
        Report(std::optional<SceneSessionError> diagnostic = {}) const;
        void SettleFault();
        [[nodiscard]] std::variant<SceneProbeValue, SceneSessionError>
        ReadProbe(const ProbeGroup& group, size_t index) const;

        [[nodiscard]] std::optional<SceneSessionError>
        ReadWork(const WorkGroup& group, std::span<GeometryWorkItem> items) const;

        rhi::Device& device;
        RenderScene::Impl& scene;
        std::unique_ptr<detail::SceneGpu> gpu;
        std::list<ProbeGroup> probes;
        std::list<WorkGroup> geometryWork;
        size_t maxOutstandingGroups = 2;
        uint64_t maxOutstandingBytes = 0;
        uint64_t outstandingBytes = 0;
        std::optional<ScenePublishReceipt> published;
        std::optional<SceneSessionError> fault;
        bool closing = false;
        bool closed = false;
    };
}
