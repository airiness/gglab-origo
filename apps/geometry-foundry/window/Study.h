#pragma once

#include "Pressure.h"
#include <origo/rhi/Swapchain.h>

#if ORIGO_FOUNDRY_CAPTURE
#include "Archive.h"
#include "StudyPipe.h"
#endif

namespace origo::foundry
{
    // A study owns CPU copies only. Nothing retained here pins a color or a scene slot.
    struct Study
    {
        static constexpr uint32_t kSection = 4;
        Study(Storm& storm, std::string& source, std::string& schedule);
        void Prepare(Storm& storm, render::SceneSession& session,
                     render::SceneViewRequest& request);
        render::SceneExecution* Primary();
        rendergraph::ExecutionObservation* Output();
        nlohmann::json Record(Storm& storm, const rhi::Queue& queue,
                              const render::SceneViewReceipt& frame);
        void Bind(Storm& storm, const rhi::Queue& queue, const render::SceneViewReceipt& frame);
        void Present(uint64_t sequence, rhi::PresentStatus status);
        void Deliver(Storm& storm, const render::GeometryWorkResult& work, bool closing);
        void Seal(Storm& storm);
        void Controls(Storm& storm);

        std::string backend;
        bool sealed = false;

    private:
        rendergraph::ExecutionIds m_Ids;
        render::SceneExecution m_Primary{{m_Ids, 0}};
        rendergraph::ExecutionObservation m_Output{m_Ids, 0};
        uint32_t m_Maps;
        std::optional<render::InstanceId> m_Original;
        std::optional<size_t> m_Successor;
        bool m_Observe;
        WorkPlan m_Focus;
        uint64_t m_Bytes = 0;
        uint64_t m_Outstanding = 0;
        std::vector<WorkSample> m_History;
        std::vector<nlohmann::json> m_Rows;
        size_t m_Cursor = 1;
        int m_Position = 0;
#if ORIGO_FOUNDRY_CAPTURE
        std::optional<Archive> m_Archive;
        std::unique_ptr<StudyPipe> m_Pipe;
        nlohmann::json m_Grant;
        nlohmann::json m_First;
        bool m_SharingFirst = false;
        nlohmann::json m_OpenedFirst;
        void Share(Storm& storm, bool first = false);
        void OpenReport(Storm& storm, bool first = false);
#endif
    };
}
