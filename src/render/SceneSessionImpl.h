#pragma once

#include "SceneGpu.h"
#include "SceneObservations.h"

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

        struct RequestedView
        {
            const SceneViewRequest& request;
            detail::GeometryWorkPrograms programs;
        };

        Impl(rhi::Device& device, RenderScene::Impl& scene, std::unique_ptr<detail::SceneGpu> gpu,
             GeometryWorkBudget budget);
        using Publication = std::variant<ScenePublishReceipt, SceneViewReceipt, SceneSessionError>;
        [[nodiscard]] std::variant<detail::SceneGpuView, SceneSessionError>
        PlanView(RequestedView input) const;
        [[nodiscard]] Publication Publish(std::span<const SceneProbeRequest> probes,
                                          bool includeGraphDiagnostics,
                                          std::optional<RequestedView> requested = {},
                                          SceneExecution* execution = nullptr);
        [[nodiscard]] std::variant<SceneViewReceipt, SceneSessionError>
        SubmitView(const SceneViewRequest& request, detail::GeometryWorkPrograms programs = {},
                   SceneExecution* execution = nullptr);
        [[nodiscard]] SceneSettlement Advance();
        [[nodiscard]] SceneSettlement
        Report(std::optional<SceneSessionError> diagnostic = {}) const;
        void SettleFault();
        [[nodiscard]] std::variant<SceneProbeValue, SceneSessionError>
        ReadProbe(const ProbeGroup& group, size_t index) const;

        rhi::Device& device;
        RenderScene::Impl& scene;
        std::unique_ptr<detail::SceneGpu> gpu;
        std::list<ProbeGroup> probes;
        detail::GeometryWorkObservations geometryWork;
        std::optional<ScenePublishReceipt> published;
        std::optional<SceneSessionError> fault;
        bool closing = false;
        bool closed = false;
    };
}
