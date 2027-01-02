#include "ViewerMeasurement.h"
#include "ViewerDiagnostics.h"
#include "WindowDiagnostics.h"

#include <origo/app/GraphProfile.h>
#include <origo/app/MeasurementReport.h>
#include <origo/rhi/Queue.h>

#include <chrono>
#include <format>

namespace origo::viewer
{
    namespace
    {
        namespace p = profiling;
        using Command = devtools::MeasurementCommand::Kind;
        using Json = nlohmann::json;

        uint64_t TimeMs(app::FrameTime time)
        {
            using namespace std::chrono;
            return static_cast<uint64_t>(
                duration_cast<milliseconds>(time.time_since_epoch()).count());
        }

        uint64_t NowMs()
        {
            return TimeMs(std::chrono::steady_clock::now());
        }
    }

    ViewerMeasurement::ViewerMeasurement(const Json& device, const WorkOptions& work,
                                         bool courtyard, bool diagnostics)
        : m_Device(device), m_Work(work), m_Courtyard(courtyard), m_Diagnostics(diagnostics)
    {
    }

    devtools::MeasurementLimits ViewerMeasurement::Limits(ViewerProfile& profile) const
    {
        const auto& recording = profile.Recording();
        const auto selected = recording.gpu == rendergraph::TimingMode::Selected;
        return {profile.Records(),
                ViewerProfile::kWindowMembers,
                m_Gpu.value_or(false),
                m_WorkEnabled && m_Work.request.has_value(),
                m_WorkEnabled && m_Work.request &&
                    m_Work.request->inspection == render::GeometryWorkInspection::Detailed,
                m_Work.Budget().maxOutstandingBytes,
                m_WorkEnabled && m_Work.request ? m_Work.request->capacity : std::nullopt,
                selected && recording.scene[0],
                selected && recording.output[0]};
    }

    std::optional<app::FrameTime> ViewerMeasurement::Deadline() const
    {
        if (!Active())
        {
            return {};
        }
        // The measurement plan stores absolute steady-clock milliseconds, just like NowMs().
        return app::FrameTime{std::chrono::milliseconds{m_Window->Plan().deadline}};
    }

    void ViewerMeasurement::StartIfRequested(ViewerProfile& profile,
                                             const WindowConditions& conditions,
                                             rhi::Extent2D sceneExtent, app::FrameTime start,
                                             bool diagnosticsPending)
    {
        if (m_Command.kind != Command::Start)
        {
            return;
        }
        m_Command.kind = Command::None;
        // A window report has one extent for both its workload and every submitted view.
        if (sceneExtent != conditions.surface.extent)
        {
            m_Message = "Measurement requires equal scene and output sizes. Select Native.";
            if (m_Diagnostics)
            {
                Emit({{"event", "measurement-refused"}, {"reason", m_Message}});
            }
            return;
        }
        if (diagnosticsPending)
        {
            m_Message = "Readback or export in flight. Start again after it completes.";
            return;
        }
        const auto& s = m_Command.settings;
        if (const auto* reason = Limits(profile).Refusal(s))
        {
            m_Message = reason;
            return;
        }
        m_Previous = profile.Recording();
        ViewerRecording requested{{true, true}, app::GraphTimingMode(s.timing)};
        if (s.timing == p::TimingDetail::Selected)
        {
            requested = m_Previous;
            requested.cpu = {true, true};
        }
        const p::WindowPlan plan{static_cast<size_t>(s.members),
                                 static_cast<size_t>(s.warmup),
                                 static_cast<size_t>(s.attempts),
                                 TimeMs(start) + static_cast<uint64_t>(s.deadlineMs),
                                 s.anchor,
                                 s.requireScene,
                                 s.requireOutput,
                                 s.requireWork};
        try
        {
            m_Window.emplace(profile.Records(), plan);
        }
        catch (const std::exception& e)
        {
            m_Message = std::format("Cannot reserve measurement: {}", e.what());
            return;
        }
        m_Settings = s;
        m_Conditions = conditions;
        m_FirstMember = m_FirstWarmup = 0;
        m_Message.clear();
        profile.Configure(requested);
    }

    void ViewerMeasurement::Prepare(ViewerProfile& profile, rhi::Queue& queue,
                                    const WindowConditions& conditions, bool workEnabled,
                                    bool changed)
    {
        if (!m_Gpu)
        {
            const auto capabilities = queue.GetTimestampCapabilities();
            const auto* clock = std::get_if<rhi::TimestampCapabilities>(&capabilities);
            m_Gpu = clock && clock->Support() == rhi::TimestampSupport::Supported;
        }
        if (Active())
        {
            // Honor an expired cutoff before polling any late deliveries.
            if (!m_Window->Collect(NowMs()))
            {
                if (m_Command.kind == Command::Stop)
                {
                    m_Window->Stop();
                }
                else if (changed ||
                         conditions.surface.generation != m_Conditions.surface.generation ||
                         m_WorkEnabled != workEnabled)
                {
                    m_Window->ConfigurationChanged();
                }
            }
            Advance(profile);
        }
        if (m_Command.kind == Command::Reset && m_Review)
        {
            m_Review.reset();
            m_Window.reset();
            m_Message.clear();
        }
        if (!m_Window)
        {
            m_WorkEnabled = workEnabled;
            if (m_Command.kind == Command::Start)
            {
                if (!changed && conditions.surface.extent.width && conditions.surface.extent.height)
                {
                    // Keep the intent through input wakes and busy slots. Only an admitted
                    // operation starts the deadline and changes the recording configuration.
                    return;
                }
                m_Message = "Window conditions changed. Confirm settings and start again.";
            }
        }
        if (m_Command.kind == Command::Export && m_Review)
        {
            Export();
        }
        m_Command = {};
    }

    void ViewerMeasurement::Observe(p::Handle handle)
    {
        if (!Active() || !handle.key.operation || m_Window->Collect(NowMs()))
        {
            return;
        }
        const auto warmed = m_Window->Warmed();
        m_Window->Observe(handle);
        if (!warmed && m_Window->Warmed())
        {
            m_FirstWarmup = handle.key.operation;
        }
        if (!m_FirstMember && m_Window->Size())
        {
            m_FirstMember = handle.key.operation;
        }
    }

    void ViewerMeasurement::Advance(ViewerProfile& profile, bool rebuild)
    {
        // A Present retry can request a same-size rebuild after Prepare, before Begin.
        if (Active() && rebuild && !m_Window->Collect(NowMs()))
        {
            m_Window->ConfigurationChanged();
        }
        if (Active() && m_Window->Collect(NowMs()))
        {
            profile.Configure(m_Previous);
            m_Review.emplace(p::AnalyzeMeasurement(*m_Window));
            if (m_Diagnostics)
            {
                Report();
            }
        }
    }

    void ViewerMeasurement::Export()
    {
        const auto& cutoff = m_Review->snapshot->cutoff;
        try
        {
            const auto start = std::chrono::steady_clock::now();
            const auto name = m_Command.path.empty() ? std::format("origo-measurement-{}-{}.json",
                                                                   cutoff.run, cutoff.position)
                                                     : m_Command.path;
            const auto path = std::filesystem::absolute(std::u8string(name.begin(), name.end()));
            if (path.extension() != ".json")
            {
                m_Message = "Choose a new .json file.";
                return;
            }
            Json workload{{"event", "viewer-window"},
                          {"scene", m_Courtyard ? "courtyard" : "raster-fixture"},
                          {"inspection", m_WorkEnabled && m_Work.request
                                             ? InspectionName(m_Work.request->inspection)
                                             : "None"},
                          {"capacity", m_WorkEnabled && m_Work.request && m_Work.request->capacity
                                           ? Json(*m_Work.request->capacity)
                                           : Json(nullptr)},
                          {"workBudgetBytes", std::to_string(m_Work.Budget().maxOutstandingBytes)},
                          {"startSequence", std::to_string(m_StartSequence)},
                          {"firstWarmup", std::to_string(m_FirstWarmup)},
                          {"firstMember", std::to_string(m_FirstMember)}};
            workload.update(DescribeWindowConditions(m_Conditions));
            const bool success = app::WriteMeasurementReport(
                path, *m_Window,
                {"viewer", app::MeasurementMode(m_Settings.timing), m_Device, workload,
                 ViewerProfile::kDefaultBudget, static_cast<uint32_t>(m_Settings.deadlineMs)});
            const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                                std::chrono::steady_clock::now() - start)
                                .count();
            const auto utf8 = path.u8string();
            const std::string display(utf8.begin(), utf8.end());
            m_Message =
                std::format("Saved {}  ({:.2f} ms)", display, static_cast<double>(ns) * 1e-6);
            if (m_Diagnostics)
            {
                Emit({{"event", "measurement-export"},
                      {"path", display},
                      {"exportNs", ns},
                      {"success", success},
                      {"members", m_Window->Size()}});
            }
        }
        catch (const std::exception& e)
        {
            m_Message = std::format("Export failed: {}", e.what());
            if (m_Diagnostics)
            {
                Emit({{"event", "measurement-export-error"}, {"reason", m_Message}});
            }
        }
    }

    void ViewerMeasurement::Close(ViewerProfile& profile)
    {
        if (Active())
        {
            if (!m_Window->Collect(NowMs()))
            {
                m_Window->Stop();
            }
            Advance(profile);
        }
    }

    void ViewerMeasurement::Draw(ViewerProfile& profile, uint64_t sequence)
    {
        const auto before = m_Panel.Selected();
        m_Command =
            m_Panel.Draw({Limits(profile), m_Window ? &*m_Window : nullptr,
                          m_Review ? &*m_Review : nullptr, m_FirstWarmup, m_FirstMember, m_Message},
                         m_Diagnostics ? &m_Layout : nullptr);
        if (m_Diagnostics)
        {
            for (const auto& item : m_Layout)
            {
                Emit({{"event", "control"}, {"name", item.name}, {"rect", item.rect}});
            }
        }
        if (m_Command.kind == Command::Start)
        {
            m_StartSequence = sequence;
            if (m_Diagnostics)
            {
                Emit({{"event", "measurement-start"}, {"sequence", sequence}});
            }
        }
        if (m_Diagnostics && m_Review && before != m_Panel.Selected())
        {
            if (const auto* row = m_Review->Find(m_Panel.Selected()))
            {
                Emit({{"event", "measurement-selection"},
                      {"operation", row->key.operation},
                      {"sequence", row->sequence},
                      {"sceneNs", row->sceneGraph.state == p::Availability::Available
                                      ? Json(row->sceneGraph.graph.nanoseconds)
                                      : Json(nullptr)},
                      {"effectiveItems", row->work.state == p::Availability::Available
                                             ? Json(row->work.effective)
                                             : Json(nullptr)},
                      {"scenePoint", row->sceneGraph.id.point}});
            }
        }
    }

    void ViewerMeasurement::Report() const
    {
        const auto& c = m_Review->coverage;
        Emit({{"event", "measurement-review"},
              {"run", m_Review->snapshot->cutoff.run},
              {"cutoff", m_Review->snapshot->cutoff.position},
              {"startSequence", m_StartSequence},
              {"firstWarmup", m_FirstWarmup},
              {"firstMember", m_FirstMember},
              {"warmed", m_Window->Warmed()},
              {"attempts", m_Window->Attempts()},
              {"failures", m_Window->Failures()},
              {"members", c.members},
              {"scene", c.scene},
              {"output", c.output},
              {"work", c.work},
              {"joint", c.joint},
              {"nonzeroWork", c.nonzeroWork},
              {"missingRequired", c.missingRequired},
              {"expired", c.expired},
              {"excluded", c.excluded},
              {"businessValid", c.businessValid},
              {"success", m_Review->Success()},
              {"stop", static_cast<int>(m_Review->stop)}});
    }
}
