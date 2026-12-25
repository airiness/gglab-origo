#include "Investigation.h"

#include "ViewerDiagnostics.h"
#include "WindowDiagnostics.h"
#include "WindowOutput.h"

#include <origo/devtools/GraphInspector.h>
#if ORIGO_VIEWER_CAPTURE_IO
#include <origo/capture/Package.h>
#endif

#include <algorithm>
#include <format>
#include <utility>

#include <imgui.h>

namespace origo::viewer
{
    namespace
    {
        using Inspection = render::GeometryWorkInspection;

        const char* Outcome(const capture::WorkJob& job)
        {
            using enum capture::Decision;
            switch (job.work == Granted ? job.companion.value_or(Granted) : job.work)
            {
            case Granted:
                return job.state == capture::JobState::Complete ? "complete" : "pending";
            case Locked:
                return "experiment locked";
            case NotLoaded:
                return "restart with --capture-work-ready";
            case OverLimit:
                return "exceeds fixed budget";
            case Busy:
                return "budget busy";
            case Unsupported:
                return "requires an active Statistics request";
            case AllocationFailed:
                return "allocation failed";
            case Unknown:
                return "execution unknown";
            default:
                return "failed";
            }
        }

#if ORIGO_VIEWER_PROFILING
        bool Matches(const devtools::ProfileGraphView& view, capture::GraphId id)
        {
            const auto& key = view.key;
            return key.origin.run == id.run && key.origin.operation == id.operation &&
                   key.submission.graph == id.graph && key.submission.submission == id.submission &&
                   key.submission.point == id.point;
        }
#endif
    }

    Investigation::~Investigation()
    {
        Release();
    }

    void Investigation::Remember(const capture::Submission& row,
                                 const std::optional<render::GeometryWorkRequest>& request,
                                 bool upgraded) noexcept
    {
        m_Latest = {row.primary.id, row.publication->sequence, request, upgraded};
        m_Recent[m_Latest.sequence % m_Recent.size()] = m_Latest;
    }

    bool Investigation::BeginGraphs(bool locked)
    {
        if (!std::exchange(m_NextGraphs, false))
        {
            return false;
        }
        if (locked)
        {
            m_Message = "Graphs blocked by measurement";
            return false;
        }
        m_Graphs = {};
        m_Scene.reset();
        m_Output.reset();
        m_Message = "Waiting for both graph records";
        return true;
    }

    void Investigation::GraphsFailed()
    {
        m_Message = "No matching submission for the graph request";
    }

    void Investigation::Graphs(const render::ScenePublishReceipt& scene,
                               std::shared_ptr<const OutputSubmission> output)
    {
        // Keep only the explicitly requested pair. Never use a newer output
        // to fill a missing graph, even at the same scene revision.
        const auto* row = m_Capture.History().Find(m_Latest.id);
        if (!row ||
            row->submission.publication !=
                capture::Publication{scene.sceneId, scene.sequence, scene.revision} ||
            m_Latest.id.point != scene.point.GetValue())
        {
            GraphsFailed();
            return;
        }
        m_Graphs = m_Latest;
        const auto* graph = std::get_if<std::shared_ptr<const render::SceneGraphDiagnostics>>(
            &scene.graphDiagnostics);
        if (graph)
        {
            m_Scene = *graph;
        }
        if (output && row->submission.output && output->scene == scene.sceneId &&
            output->sceneSequence == scene.sequence && output->revision == scene.revision &&
            output->scenePoint.GetValue() == m_Latest.id.point &&
            output->colorRevision == row->submission.colorRevision &&
            output->point.GetValue() == row->submission.output->id.point)
        {
            m_Output = std::move(output);
        }
        m_Message.clear();
    }

    const capture::Submission* Investigation::Resolve() const noexcept
    {
        if (!m_Selected.sequence)
        {
            return nullptr;
        }
        const auto* row = m_Capture.History().Tracked(m_Selected.id);
        return row && row->publication && row->publication->sequence == m_Selected.sequence
                   ? row
                   : nullptr;
    }

    void Investigation::Select(Reference item)
    {
        m_Selected = item;
#if ORIGO_VIEWER_CAPTURE_IO
        m_Report.reset();
#endif
        m_ShowOutput = false;
        m_Message.clear();
        if (!item.sequence)
        {
            m_Message = "No matching scene in retained history";
        }
    }

    void Investigation::Lookup(uint64_t value, bool byId)
    {
        const auto matches = [=](const Reference& item)
        { return value && (byId ? item.id.submission : item.sequence) == value; };
        const auto it = std::ranges::find_if(m_Recent, matches);
        Select(matches(m_Held) ? m_Held : it != m_Recent.end() ? *it : Reference{});
    }

    void Investigation::Release() noexcept
    {
        if (m_Key.serial)
        {
            static_cast<void>(m_Capture.Release(m_Key));
        }
        m_Key = {};
        m_Held = {};
    }

    void Investigation::Hold()
    {
        if (m_Held.id == m_Selected.id)
        {
            return;
        }
        const auto result = m_Capture.Hold(m_Selected.id, {0, m_Maps});
        if (!result)
        {
            m_Message = "Cannot hold this scene. Check history and retention limits.";
            return;
        }
        Release();
        m_Key = result.key;
        m_Held = m_Selected;
        m_Message.clear();
    }

    void Investigation::Freeze()
    {
        // Do not disturb a Hold on a different scene or replace a good snapshot on refusal.
        const bool held = m_Selected.id == m_Held.id;
        const auto key = held ? m_Key : m_Capture.Hold(m_Selected.id, {0, m_Maps}).key;
        if (!key.serial)
        {
            m_Message = "No retention slot for this scene";
            return;
        }
        auto snapshot = m_Capture.Freeze(key);
        if (!held)
        {
            static_cast<void>(m_Capture.Release(key));
        }
        if (!snapshot)
        {
            m_Message = "Freeze refused. Previous snapshot unchanged.";
            return;
        }
        m_Frozen = std::move(snapshot);
        m_Message.clear();
    }

    void Investigation::FlushFiles([[maybe_unused]] bool locked)
    {
#if ORIGO_VIEWER_CAPTURE_IO
        // Only the local user can request file I/O. Consume even a denied action.
        const auto action = std::exchange(m_FileAction, FileAction::None);
        if (action != FileAction::None)
        {
            if (locked)
            {
                m_Message = "Measurement locked. Try again after it ends.";
                return;
            }
            try
            {
                if (action == FileAction::Save)
                {
                    m_Message = "Saved ./" + SaveSelection(m_Shared);
                }
                else
                {
                    m_Report.reset();
                    auto report = OpenReport(m_Shared);
                    Select(m_SharedScene);
                    m_ShowOutput = m_Shared.showOutput;
                    m_Report = std::move(report);
                    if (!Resolve())
                    {
                        m_Message = "Live row expired. See the report's frozen evidence.";
                    }
                }
            }
            catch (const std::exception& error)
            {
                m_Message = std::format("Handoff failed. {}", error.what());
            }
            return;
        }
        if (!std::exchange(m_Export, false))
        {
            return;
        }
        // A measurement can start between the button press and this boundary.
        // Consume the request even on refusal. Never replay an export on unlock.
        if (locked)
        {
            m_Message = "Measurement locked. Export again after the measurement.";
            return;
        }
        // Executed between operations, after presentation or during shutdown.
        const auto& row = m_Frozen->row.submission;
        try
        {
            const auto path = std::format("origo-execution-{}-{}-{}", row.primary.id.run,
                                          row.publication->sequence, m_Frozen->cutoff);
            auto package = capture::StagedPackage::StageSnapshot(*m_Frozen, path);
            package.Publish();
            m_Message = "Saved ./" + path;
            if (m_Diagnostics)
            {
                Emit({{"event", "investigation-export"},
                      {"path", path},
                      {"sequence", row.publication->sequence},
                      {"cutoff", m_Frozen->cutoff}});
            }
        }
        catch (const std::exception& error)
        {
            m_Message = std::format("Export failed. {}", error.what());
        }
#endif
    }

    bool Investigation::Button(const char* name, bool enabled)
    {
        ImGui::BeginDisabled(!enabled);
        const bool pressed = ImGui::SmallButton(name);
        ReportControl(m_Diagnostics && enabled, name);
        ImGui::EndDisabled();
        return pressed;
    }

    void Investigation::Navigation([[maybe_unused]] const devtools::ProfileInspection* profile,
                                   bool locked)
    {
        ImGui::SeparatorText("Find a scene submission");
        ImGui::SetNextItemWidth(108);
        ImGui::InputScalar("##scene", ImGuiDataType_U64, &m_Query, nullptr, nullptr, nullptr,
                           ImGuiInputTextFlags_AutoSelectAll);
        ReportControl(m_Diagnostics, "Scene lookup");
        ImGui::SameLine();
        if (Button("By sequence"))
        {
            Lookup(m_Query, false);
        }
        ImGui::SameLine();
        if (Button("By ID"))
        {
            Lookup(m_Query, true);
        }
        ImGui::SameLine();
        if (Button("Latest"))
        {
            Select(m_Latest);
        }
#if ORIGO_VIEWER_PROFILING
        if (profile)
        {
            const auto selected = profile->Selected();
            if (Button("From profiler", selected.sample && selected.sample->sequence))
            {
                Lookup(selected.sample->sequence, false);
                if (!Matches(selected.scene, m_Selected.id))
                {
                    Select({});
                }
            }
        }
#endif
        ImGui::SetNextItemWidth(68);
        ImGui::Combo("##bookmark", &m_Slot, "Slot 1\0Slot 2\0Slot 3\0Slot 4\0");
        auto& bookmark = m_Bookmarks[static_cast<size_t>(m_Slot)];
        ImGui::SameLine();
        if (Button("Bookmark", Resolve() != nullptr))
        {
            bookmark = m_Selected;
        }
        ImGui::SameLine();
        if (Button("Open bookmark", bookmark.sequence != 0))
        {
            Select(bookmark);
        }
        ImGui::SameLine();
        if (bookmark.sequence)
        {
            ImGui::Text("#%llu", bookmark.sequence);
        }
        else
        {
            ImGui::TextDisabled("Empty");
        }

        if (Button("Hold", !locked && Resolve() != nullptr))
        {
            Hold();
        }
        ImGui::SameLine();
        if (Button("Open held", m_Held.sequence != 0))
        {
            Select(m_Held);
        }
        ImGui::SameLine();
        if (Button("Release", m_Held.sequence != 0))
        {
            Release();
        }
        ImGui::SameLine();
        if (Button("Freeze", !locked && Resolve() != nullptr))
        {
            Freeze();
        }
        if (m_Held.sequence)
        {
            ImGui::SameLine();
            ImGui::Text("Held #%llu", m_Held.sequence);
        }
        if (m_Frozen)
        {
            const auto& row = m_Frozen->row.submission;
            ImGui::Text("Frozen #%llu  cutoff %llu  %zu keys", row.publication->sequence,
                        m_Frozen->cutoff, m_Frozen->items.size());
#if ORIGO_VIEWER_CAPTURE_IO
            ImGui::SameLine();
            if (Button("Export frozen", !locked))
            {
                m_Export = true;
            }
#else
            ImGui::TextDisabled("Export needs ORIGO_BUILD_CAPTURE_IO");
#endif
        }
    }

    void Investigation::Sharing(bool locked)
    {
        const auto* row = Resolve();
        if (Button("Share selection", !locked && row && m_LastShare != UINT64_MAX))
        {
            const auto output = row->output ? std::optional{row->output->id} : std::nullopt;
            const auto* scene = m_Capture.History().Scene(row->primary.id);
            const auto section =
                scene && scene->section ? std::optional{scene->section->binding} : std::nullopt;
            m_SharedScene = m_Selected;
            m_Shared = {++m_LastShare,
                        m_Selected.id,
                        *row->publication,
                        output,
                        m_ShowOutput && output.has_value(),
                        section};
            m_Message.clear();
#if ORIGO_VIEWER_CAPTURE_IO
            m_Report.reset();
#endif
        }
        if (!m_Shared.revision)
        {
            return;
        }
        ImGui::SameLine();
        if (Button("Unshare"))
        {
            m_SharedScene = {};
            m_Shared = {};
            m_Message.clear();
#if ORIGO_VIEWER_CAPTURE_IO
            m_Report.reset();
#endif
            return;
        }
#if ORIGO_VIEWER_CAPTURE_IO
        ImGui::SameLine();
        if (Button("Save ref", !locked))
        {
            m_FileAction = FileAction::Save;
        }
        ImGui::SameLine();
        if (Button("Open report", !locked))
        {
            m_FileAction = FileAction::Open;
        }
#endif
        ImGui::Text("Share %llu  #%llu  %s", m_Shared.revision, m_Shared.publication.sequence,
                    m_Shared.showOutput ? "Output" : "Scene");
        if (const auto& section = m_Shared.section)
        {
            ImGui::Text("Instance %u gen %u  section %u", section->instance.slot,
                        section->instance.generation, section->section);
        }
#if ORIGO_VIEWER_CAPTURE_IO
        if (m_Report)
        {
            ImGui::TextWrapped("Report at cutoff %llu by %s (%s)", m_Report->cutoff,
                               m_Report->author.c_str(), m_Report->ruleVersion.c_str());
            ImGui::TextWrapped("Package %s", m_Report->packageId.c_str());
            ImGui::TextWrapped("Finding: %s", m_Report->finding.c_str());
            ImGui::TextWrapped("Limits: %s", m_Report->limits.c_str());
            ImGui::TextWrapped("Next: %s", m_Report->nextExperiment.c_str());
        }
#endif
    }

    void Investigation::Details(const capture::Submission& row)
    {
        const auto& id = row.primary.id;
        const auto& request = m_Selected.request;
        ImGui::Text("Scene #%llu  ID %llu  point %llu", m_Selected.sequence, id.submission,
                    id.point);
        ImGui::TextWrapped("Run %llu  op %llu", id.run, id.operation);
        ImGui::Text("Revision %llu  color %llu", row.publication->revision, row.colorRevision);
        ImGui::Text("Scene graph %llu  timing %s", id.graph, DeliveryName(row.primary.timing));
        if (row.output)
        {
            ImGui::TextWrapped("Output graph %llu  ID %llu  point %llu", row.output->id.graph,
                               row.output->id.submission, row.output->id.point);
            ImGui::TextWrapped("Output timing %s  present %s", DeliveryName(row.output->timing),
                               PresentationName(row.presentation));
        }
        else if (row.skipped != capture::AcquireSkip::None)
        {
            ImGui::TextDisabled("No output (acquire %s)", AcquireName(row));
        }
        else
        {
            ImGui::TextDisabled("No output recorded at this cutoff");
        }
        if (request)
        {
            const auto capacity = request->capacity.value_or(m_Maps);
            const bool details = request->inspection == Inspection::Detailed;
            // Logical Work readback: three metadata buffers plus the Detailed arrays.
            constexpr uint64_t kMetadataBytes = 3 * 16;
            constexpr uint64_t kItemBytes = 16;
            constexpr uint64_t kCheckBytes = 96;
            const auto arrays = kItemBytes * m_Maps + (kItemBytes + kCheckBytes) * capacity;
            const auto bytes = kMetadataBytes + (details ? arrays : 0);
            ImGui::TextWrapped("%s%s  C=%u  %llu B copied",
                               m_Selected.upgraded ? "Statistics -> " : "",
                               InspectionName(request->inspection), capacity,
                               row.work == capture::Delivery::BudgetFull ? 0ull : bytes);
            if (!details)
            {
                ImGui::TextDisabled("Statistics has no item list");
            }
            else if (const auto* entry = m_Capture.History().Find(id);
                     entry && entry->payload == capture::PayloadState::Expired)
            {
                ImGui::TextDisabled("Live item list evicted");
            }
        }
        ImGui::Text("Work %s", DeliveryName(row.work));
        if (row.counts)
        {
            ImGui::SameLine();
            ImGui::Text("%u requested, %u effective", row.counts->requested, row.counts->effective);
        }
        if (row.primary.nanoseconds)
        {
            ImGui::Text("Scene GPU %.3f ms", *row.primary.nanoseconds / 1.0e6);
        }
    }

    bool Investigation::Inspect(const capture::Submission& row,
                                [[maybe_unused]] const devtools::ProfileInspection* profile)
    {
        if (Button("Scene graph"))
        {
            m_ShowOutput = false;
        }
        ImGui::SameLine();
        if (Button("Output graph", row.output.has_value()))
        {
            m_ShowOutput = true;
        }
        const bool output = m_ShowOutput && row.output.has_value();
        const auto id = output ? row.output->id : row.primary.id;
        const std::array labels{devtools::GraphSubmissionLabel{"Submission", id.submission},
                                devtools::GraphSubmissionLabel{"Point", id.point}};
        const char* role = output ? "Output" : "Scene";
        std::optional<devtools::GraphInspection> graph;
        if (m_Selected.id == m_Graphs.id)
        {
            if (output && m_Output && m_Output->graph)
            {
                graph.emplace("Graph", role, labels, *m_Output->graph, &m_Output->run,
                              &m_Output->graph->synchronization.barriers);
            }
            if (!output && m_Scene)
            {
                graph.emplace("Graph", role, labels, m_Scene->graph, &m_Scene->run,
                              m_Scene->baseBarriers ? &*m_Scene->baseBarriers : nullptr);
            }
        }
#if ORIGO_VIEWER_PROFILING
        if (!graph && profile)
        {
            const auto selected = profile->Selected();
            const auto& view = output ? selected.output : selected.scene;
            if (view.plan && Matches(view, id))
            {
                graph.emplace("Graph", role, labels, *view.plan, view.recorded, view.baseBarriers);
            }
        }
#endif
        if (!graph)
        {
            ImGui::TextDisabled("Graph unavailable. Request a future pair.");
            return false;
        }
        ImGui::PushID(output ? "output" : "scene");
        devtools::DrawGraphInspector(graph);
        ImGui::PopID();
        return true;
    }

    void Investigation::Future(uint64_t& onceAt, bool locked)
    {
        ImGui::SeparatorText("Future view only");
        if (Button("Next Detailed", !locked && !onceAt && m_Capture.CanStartWork()))
        {
            m_NextResource = m_Resource;
            onceAt = 1;
            m_Open = !m_HideOnRequest;
            m_Message.clear();
        }
        ImGui::SameLine();
        if (Button("Next graphs", !locked && !m_NextGraphs))
        {
            m_NextGraphs = true;
        }
        ImGui::SameLine();
        if (Button("Open graphs", m_Graphs.sequence != 0))
        {
            Select(m_Graphs);
        }
        ImGui::Checkbox("Hide on Detailed request", &m_HideOnRequest);
        ReportControl(m_Diagnostics, "Hide on Detailed request");
        const auto choose = [&](const char* label, render::WorkCaptureTarget target)
        {
            bool selected = m_Resource == target;
            if (ImGui::Checkbox(label, &selected))
            {
                m_Resource = selected ? std::optional{target} : std::nullopt;
            }
            ReportControl(m_Diagnostics, label);
        };
        choose("Counts around Append", render::WorkCaptureTarget::CountsAroundAppend);
        choose("Counts before Finalize", render::WorkCaptureTarget::CountsBeforeFinalize);
        ImGui::SameLine();
        choose("Bucket after Finalize", render::WorkCaptureTarget::BucketAfterFinalize);
        if (locked)
        {
            ImGui::TextDisabled("Measurement locked. Capture, hold or export after it ends.");
        }
        if (onceAt)
        {
            ImGui::Text("Detailed requested in %llu attempt(s)", onceAt);
        }
        else if (const auto& once = m_Capture.LastWork(); once && once->Find(1))
        {
            const auto& bound = once->Bound();
            if (Button("Open Work", bound.has_value()))
            {
                Lookup(bound->submission, true);
            }
            ImGui::SameLine();
            ImGui::TextWrapped("Detailed %s", Outcome(*once->Find(1)));
            if (const auto& resource = m_Capture.LastResource();
                resource && once->Find(1)->state == capture::JobState::Complete)
            {
                const auto show = [&](const char* label, const WindowCapture::WorkHeader& header)
                {
                    const auto& words = header.words;
                    ImGui::TextWrapped("%s (pass %zu, resource %zu v%zu) %u %u %u %u", label,
                                       resource->pass, header.version.resource,
                                       header.version.version, words[0], words[1], words[2],
                                       words[3]);
                };
                if (resource->after)
                {
                    show("Counts before Append", resource->first);
                    show("Counts after Append", *resource->after);
                }
                else
                {
                    const bool counts =
                        resource->target == render::WorkCaptureTarget::CountsBeforeFinalize;
                    show(counts ? "Counts before Finalize" : "Bucket after Finalize",
                         resource->first);
                }
            }
        }
    }

    bool Investigation::Draw(uint64_t& onceAt, bool locked, bool live,
                             const devtools::ProfileInspection* profile)
    {
        if (Button("Investigate"))
        {
            m_Open = !m_Open;
            if (m_Open && !m_Selected.sequence)
            {
                Select(m_Latest);
            }
        }
        if (!m_Open)
        {
            return false;
        }
        ImGui::PushID("investigation");
        Navigation(profile, locked);
        if (live || ORIGO_VIEWER_CAPTURE_IO)
        {
            Sharing(locked);
        }
        Future(onceAt, locked);
        if (!m_Message.empty())
        {
            ImGui::TextWrapped("%s", m_Message.c_str());
        }
        ImGui::SeparatorText("Selected evidence");
        const auto* row = Resolve();
        bool graph = false;
        if (row)
        {
            Details(*row);
            graph = Inspect(*row, profile);
        }
        else if (m_Selected.sequence)
        {
            ImGui::Text("Scene #%llu expired", m_Selected.sequence);
        }

        if (m_Diagnostics)
        {
            Emit({{"event", "investigation"},
                  {"current", m_Latest.sequence},
                  {"sequence", m_Selected.sequence},
                  {"run", m_Selected.id.run},
                  {"operation", m_Selected.id.operation},
                  {"submission", m_Selected.id.submission},
                  {"point", m_Selected.id.point},
                  {"available", row != nullptr},
                  {"hide", !m_Open},
                  {"held", m_Held.sequence},
                  {"bookmark", m_Bookmarks[static_cast<size_t>(m_Slot)].sequence},
                  {"frozen", m_Frozen ? m_Frozen->row.submission.publication->sequence : 0},
                  {"shareRevision", m_Shared.revision},
                  {"sharedSequence", m_Shared.publication.sequence},
#if ORIGO_VIEWER_CAPTURE_IO
                  {"reportCutoff", m_Report ? m_Report->cutoff : 0},
#endif
                  {"cutoff", m_Frozen ? m_Frozen->cutoff : 0},
                  {"graph", graph},
                  {"output", m_ShowOutput},
                  {"graphs", m_Graphs.sequence},
                  {"message", m_Message}});
        }
        ImGui::PopID();
        ImGui::SeparatorText("Live viewport");
        return true;
    }
}
