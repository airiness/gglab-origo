#pragma once

#include <origo/render/SceneSession.h>

#ifndef ORIGO_VIEWER_PROFILING
#error "Use the Viewer runtime profiling definitions when including private Viewer headers."
#endif
#if ORIGO_VIEWER_PROFILING
#include <origo/profiling/Session.h>
#endif
#include <string_view>

namespace origo::viewer
{
    // The host owns the run, the optional CPU writer and both synchronous graph borrows.
    class OffscreenProfile
    {
    public:
        explicit OffscreenProfile(std::string_view mode, rendergraph::ExecutionIds* ids = nullptr);
        ~OffscreenProfile();

        void Begin(render::RenderScene& scene);
        void Finish(render::RenderScene& scene, std::string_view step,
                    const render::ScenePublishReceipt* publication = nullptr,
                    const render::SceneRasterStats* raster = nullptr,
                    const render::SceneViewDesc* view = nullptr, uint64_t colorRevision = 0,
                    uint64_t imageHash = 0);

        [[nodiscard]] render::SceneExecution* Scene() noexcept
        {
            return m_Scene ? &*m_Scene : nullptr;
        }
        [[nodiscard]] rendergraph::ExecutionObservation* Output() noexcept
        {
            return m_Output ? &*m_Output : nullptr;
        }

#if ORIGO_VIEWER_PROFILING
        [[nodiscard]] uint64_t Run() const { return m_Ids.Run(); }
        void SelectCpu(profiling::Sampling sampling);
        // Window polls may retire scene references before the next operation can start.
        void CountPollWork(render::RenderScene& scene);
        [[nodiscard]] std::span<const profiling::Entry> Definitions() const;
        [[nodiscard]] profiling::OperationBlock
        EndBlock(render::RenderScene& scene, const render::ScenePublishReceipt* publication,
                 const render::SceneRasterStats* raster);
#endif
        profiling::Context cpu;
        profiling::ScopeId operationScope;
        profiling::ScopeId sceneScope;
        profiling::ScopeId outputScope;
        profiling::ScopeId editScope;
        profiling::ScopeId waitScope;
        profiling::ScopeId pollScope;
        profiling::ScopeId uiScope;

    private:
        struct Measurements;
        std::unique_ptr<Measurements> m_Measurements;
        bool m_Reader;
        rendergraph::ExecutionIds m_LocalIds;
        rendergraph::ExecutionIds& m_Ids;
        std::optional<render::SceneExecution> m_Scene;
        std::optional<rendergraph::ExecutionObservation> m_Output;
    };
}
