#pragma once

#include "WindowCapture.h"
#include "SharedSelection.h"

#include <array>
#include <memory>
#include <string>

namespace origo::devtools
{
    class ProfileInspection;
}

namespace origo::viewer
{
    // Window-local navigation. A bookmark is a value, never a live ring offset or a Hold.
    class Investigation
    {
    public:
        Investigation(WindowCapture& capture, bool diagnostics, uint32_t maps)
            : m_Capture(capture), m_Diagnostics(diagnostics), m_Maps(maps)
        {
        }
        ~Investigation();
        Investigation(const Investigation&) = delete;
        Investigation& operator=(const Investigation&) = delete;

        void Remember(const capture::Submission& row,
                      const std::optional<render::GeometryWorkRequest>& request,
                      bool upgraded) noexcept;
        [[nodiscard]] bool BeginGraphs(bool locked);
        void GraphsFailed();
        void Graphs(const render::ScenePublishReceipt& scene,
                    std::shared_ptr<const OutputSubmission> output);
        // Returns true while the existing Viewer panel is displaying the investigation.
        bool Draw(uint64_t& onceAt, bool locked, bool live,
                  const devtools::ProfileInspection* profile);
        [[nodiscard]] auto NextResource() const noexcept { return m_NextResource; }
        void FlushFiles(bool locked);
        [[nodiscard]] const SharedSelection& Shared() const noexcept { return m_Shared; }

    private:
        struct Reference
        {
            capture::GraphId id{};
            uint64_t sequence = 0;
            std::optional<render::GeometryWorkRequest> request{};
            bool upgraded = false;
        };

        void Select(Reference item);
        void Lookup(uint64_t value, bool byId);
        [[nodiscard]] const capture::Submission* Resolve() const noexcept;
        void Release() noexcept;
        void Hold();
        void Freeze();
        bool Button(const char* name, bool enabled = true);
        void Navigation(const devtools::ProfileInspection* profile, bool locked);
        void Sharing(bool locked);
        void Details(const capture::Submission& row);
        [[nodiscard]] bool Inspect(const capture::Submission& row,
                                   const devtools::ProfileInspection* profile);
        void Future(uint64_t& onceAt, bool locked);

        WindowCapture& m_Capture;
        bool m_Diagnostics;
        uint32_t m_Maps;
        std::array<Reference, WindowCapture::kHistoryRecords> m_Recent{};
        Reference m_Latest{}, m_Selected{}, m_Held{}, m_Graphs{};
        Reference m_SharedScene{};
        SharedSelection m_Shared{};
        uint64_t m_LastShare = 0;
#if ORIGO_VIEWER_CAPTURE_IO
        enum class FileAction
        {
            None,
            Save,
            Open
        };
        FileAction m_FileAction = FileAction::None;
        std::optional<InvestigationReport> m_Report;
#endif
        std::array<Reference, 4> m_Bookmarks{};
        int m_Slot = 0;
        uint64_t m_Query = 0;
        capture::HoldKey m_Key{};
        capture::SnapshotReader m_Frozen;
        std::shared_ptr<const render::SceneGraphDiagnostics> m_Scene;
        std::shared_ptr<const OutputSubmission> m_Output;
        bool m_Open = false, m_ShowOutput = false, m_NextGraphs = false, m_Export = false;
        bool m_HideOnRequest = false;
        std::optional<render::WorkCaptureTarget> m_Resource, m_NextResource;
        std::string m_Message;
    };
}
