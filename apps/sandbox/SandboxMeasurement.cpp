#include "SandboxMeasurement.h"
#include "ProfileDiagnostics.h"

#include <origo/app/MeasurementReport.h>
#include <origo/core/Require.h>

#include <chrono>
#include <format>

namespace origo::sandbox
{
    namespace
    {
        namespace p = profiling;
        using Mode = rendergraph::TimingMode;
        using Json = nlohmann::json;
        using core::Require;

        uint64_t NowMs()
        {
            using namespace std::chrono;
            return static_cast<uint64_t>(
                duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
        }

        const char* Name(Mode mode)
        {
            switch (mode)
            {
            case Mode::Off:
                return "cpu";
            case Mode::Graph:
                return "graph";
            case Mode::All:
                return "all";
            case Mode::Selected:
                return "selected";
            }
            std::terminate();
        }
    }

    Mode SandboxMeasurement::Timing() const
    {
        switch (m_Settings.timing)
        {
        case p::TimingDetail::Off:
            return Mode::Off;
        case p::TimingDetail::Graph:
            return Mode::Graph;
        case p::TimingDetail::All:
            return Mode::All;
        case p::TimingDetail::Selected:
            return Mode::Selected;
        }
        std::terminate();
    }

    bool SandboxMeasurement::Advance(bool changed)
    {
        if (!Active())
        {
            return false;
        }
        if (!m_Window->Collect(NowMs()))
        {
            if (m_Command.kind == Command::Stop)
            {
                m_Window->Stop();
            }
            else if (changed)
            {
                m_Window->ConfigurationChanged();
            }
            else
            {
                return false;
            }
        }
        m_Review.emplace(p::AnalyzeMeasurement(*m_Window));
        if (m_Diagnostics)
        {
            Emit({{"event", "review"},
                  {"run", m_History.Head().run},
                  {"case", CaseName(m_Case)},
                  {"members", m_Window->Size()},
                  {"attempts", m_Window->Attempts()},
                  {"firstMember", m_FirstMember},
                  {"firstWarmup", m_FirstWarmup},
                  {"success", m_Review->Success()},
                  {"pending", m_Review->coverage.expired},
                  {"cutoff", m_Review->snapshot->cutoff.position}});
        }
        return true;
    }

    bool SandboxMeasurement::Prepare(const devtools::MeasurementLimits& limits,
                                     SandboxCase workload, rhi::Extent2D extent, bool changed)
    {
        bool started = false;
        if (m_Command.kind == Command::Reset && m_Review)
        {
            m_Review.reset();
            m_Window.reset();
            m_Message.clear();
        }
        if (m_Command.kind == Command::Export && m_Review)
        {
            Export();
        }
        if (m_Command.kind == Command::Start && !m_Window)
        {
            const auto& s = m_Command.settings;
            if (changed)
            {
                m_Message = "Case changed. Confirm the new workload and start again.";
            }
            else if (const auto* reason = limits.Refusal(s))
            {
                m_Message = reason;
            }
            else
            {
                try
                {
                    m_Window.emplace(
                        m_History,
                        p::WindowPlan{static_cast<size_t>(s.members), static_cast<size_t>(s.warmup),
                                      static_cast<size_t>(s.attempts),
                                      NowMs() + static_cast<uint64_t>(s.deadlineMs), s.anchor,
                                      s.requireScene, s.requireOutput, false});
                    m_Settings = s;
                    m_Case = workload;
                    m_Extent = extent;
                    m_FirstWarmup = m_FirstMember = 0;
                    m_Message.clear();
                    started = true;
                }
                catch (const std::exception& error)
                {
                    m_Message = error.what();
                }
            }
        }
        m_Command = {};
        return started;
    }

    void SandboxMeasurement::Observe(p::Handle handle)
    {
        if (!Active() || m_Window->Collect(NowMs()))
        {
            return;
        }
        m_Window->Observe(handle);
        if (!m_FirstWarmup && m_Window->Warmed())
        {
            m_FirstWarmup = handle.key.operation;
        }
        if (!m_FirstMember && m_Window->Size())
        {
            m_FirstMember = handle.key.operation;
        }
    }

    void SandboxMeasurement::CancelStart()
    {
        if (Starting())
        {
            m_Command = {};
            m_Message = "Window changed. Confirm settings before starting.";
        }
    }

    void SandboxMeasurement::Stop()
    {
        if (Active())
        {
            m_Command.kind = Command::Stop;
        }
    }

    void SandboxMeasurement::Draw(const devtools::MeasurementLimits& limits)
    {
        const auto selected = m_Panel.Selected();
        auto intent =
            m_Panel.Draw({limits, m_Window ? &*m_Window : nullptr, m_Review ? &*m_Review : nullptr,
                          m_FirstWarmup, m_FirstMember, m_Message},
                         m_Diagnostics ? &m_Layout : nullptr);
        if (intent.kind != Command::None)
        {
            m_Command = std::move(intent);
        }
        if (!m_Diagnostics)
        {
            return;
        }
        for (const auto& item : m_Layout)
        {
            Emit({{"event", "control"}, {"name", item.name}, {"rect", item.rect}});
        }
        if (m_Review && m_Panel.Selected() != selected)
        {
            if (const auto* member = m_Review->Find(m_Panel.Selected()))
            {
                Emit({{"event", "member"},
                      {"operation", member->key.operation},
                      {"workload", member->Workload()},
                      {"point", member->sceneGraph.id.point}});
            }
        }
    }

    void SandboxMeasurement::Export()
    {
        try
        {
            using namespace std::chrono;
            const auto start = steady_clock::now();
            const auto& cutoff = m_Review->snapshot->cutoff;
            const auto name = m_Command.path.empty() ? std::format("origo-sandbox-{}-{}.json",
                                                                   cutoff.run, cutoff.position)
                                                     : m_Command.path;
            const auto path = std::filesystem::absolute(std::u8string(name.begin(), name.end()));
            Require(path.extension() == ".json", "Choose a new .json file");
            const auto& adapter = m_Device.GetAdapterInfo();
            const bool vulkan =
                m_Device.GetBindlessInfo()->strategy == rhi::BindlessStrategy::VulkanMutableV1;
            Json details = Json::object();
            for (const auto& detail : adapter.backendDetails)
            {
                details[detail.label] = detail.value;
            }
            Json info{{"adapter", {{"name", adapter.name}, {"details", details}}},
                      {"backend", vulkan ? "vulkan" : "d3d12"},
                      {"binding", vulkan ? "VulkanMutableV1" : "D3d12DirectV1"},
                      {"configuration", ORIGO_BUILD_CONFIGURATION}};
            if (adapter.driver)
            {
                info["adapter"]["driver"] = {{"name", adapter.driver->name},
                                             {"info", adapter.driver->info}};
            }
            const Json workload{{"event", "sandbox-window"},
                                {"case", CaseName(m_Case)},
                                {"extent", {m_Extent.width, m_Extent.height}},
                                {"firstWarmup", std::to_string(m_FirstWarmup)},
                                {"firstMember", std::to_string(m_FirstMember)}};
            const bool success = app::WriteMeasurementReport(
                path, *m_Window,
                {"sandbox", Name(Timing()), info, workload, m_BudgetBytes,
                 static_cast<uint32_t>(m_Settings.deadlineMs)});
            const auto ns = duration_cast<nanoseconds>(steady_clock::now() - start).count();
            const auto utf8 = path.u8string();
            const std::string display(utf8.begin(), utf8.end());
            m_Message =
                std::format("Saved {} ({:.2f} ms)", display, static_cast<double>(ns) * 1e-6);
            if (m_Diagnostics)
            {
                Emit({{"event", "export"},
                      {"success", success},
                      {"path", display},
                      {"exportNs", ns}});
            }
        }
        catch (const std::exception& error)
        {
            m_Message = std::format("Export failed: {}", error.what());
            if (m_Diagnostics)
            {
                Emit({{"event", "export-error"}, {"reason", m_Message}});
            }
        }
    }
}
