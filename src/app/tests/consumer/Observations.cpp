#include "Observations.h"

#if ORIGO_MEASURE
#include <origo/app/MeasurementReport.h>
#include <nlohmann/json.hpp>
#include <chrono>
#endif
#if ORIGO_CAPTURE
#include <origo/app/GraphCapture.h>
#include <origo/capture/EvidenceIndex.h>
#include <fstream>
#endif
#if ORIGO_CAPTURE && ORIGO_MEASURE
#include <origo/app/ProfileProjection.h>
#endif

namespace consumer
{
    using namespace origo;

#if ORIGO_MEASURE
    namespace p = profiling;
    constexpr p::Definition<> kSubmit{{"consumer", "submit", 1, p::Kind::Scope, "tick",
                                       "Scene and output submission", "thread", "steady",
                                       p::Aggregation::Distribution, "measured"}};
#endif

    Observations::Observations(rhi::Device& device, bool limited, uint64_t captureBytes)
        :
#if ORIGO_MEASURE
          // Leave the first page pending while recording output to exercise Busy.
          timings(device, app::GraphTimingBudget(limited ? 1 : 2)),
#endif
#if ORIGO_CAPTURE
          pool(device, {limited ? 0u : 1u, captureBytes}),
#endif
          pressure(limited)
    {
#if ORIGO_CAPTURE || ORIGO_MEASURE
        options.observation = &output;
#else
        Require(!limited, "Pressure requires an observer");
#endif
#if ORIGO_MEASURE
        cpu.Select({.scopes = true});
        const auto id = cpu.Definitions().Register<kSubmit>();
        scope.emplace(cpu.Begin(scene.graph.operation), [id]() noexcept { return id; });
        scene.timing = &primary;
        options.timing = &composite;
#endif
#if ORIGO_CAPTURE
        options.capturePool = &pool;
        options.skippedCapture = &skipped;
#endif
    }

    void Observations::Collect(rhi::Device& device, const render::SceneViewReceipt& frame,
                               rg::SubmittedGraph& submitted, const render::SceneViewDesc& view,
                               uint64_t producerPoint, uint64_t importedColor)
    {
        const auto& pub = frame.publication;
        const auto& queue = device.GetGraphicsQueue();
        std::cout << "measure=" << ORIGO_MEASURE << " capture=" << ORIGO_CAPTURE
                  << " pressure=" << pressure << '\n';
#if ORIGO_CAPTURE || ORIGO_MEASURE
        Require(scene.graph.result.status == rg::ExecutionStatus::Submitted &&
                    output.result.status == rg::ExecutionStatus::Submitted &&
                    scene.graph.result.point == pub.point.GetValue() &&
                    output.result.point == submitted.point.GetValue(),
                "Missing observed receipt");
#endif
#if ORIGO_CAPTURE
        const auto first = app::CaptureGraph(queue, pub.point, scene.graph, scene.timing);
        const auto last = app::CaptureGraph(queue, submitted.point, output, options.timing);
        Require(first && last, "Capture lost submission identity");
        capture::Submission evidence{*first, frame.color.GetContentRevision(),
                                     capture::Publication{pub.sceneId, pub.sequence, pub.revision}};
        Require(!evidence.BindOutput(*last, producerPoint, importedColor + 1, false) &&
                    evidence.BindOutput(*last, producerPoint, importedColor, false) &&
                    evidence.presentation == capture::Presentation::Offscreen,
                "Capture bound stale color");
        // One operation, with room for both delayed timings and the profile link.
        capture::EvidenceIndex index(ids.Run(), {1, 8, 4096, 0, 0, 0});
        Require(index.Append(evidence), "Cannot index capture");
        if (pressure)
        {
            Require(skipped && skipped->code == rg::CaptureErrorCode::BudgetExceeded &&
                        submitted.captures.empty(),
                    "Expected copy budget rejection");
            std::cout << "capture=budget-exceeded\n";
        }
        else
        {
            Require(!skipped && submitted.captures.size() == 1, "Missing output capture");
            const auto data = Take(submitted.captures.front().Read());
            Require(data.extent == kExtent && queue.Owns(data.point) &&
                        data.point.GetValue() == submitted.point.GetValue() &&
                        data.bytes.size() == kExtent.width * kExtent.height * sizeof(Pixel),
                    "Wrong capture");
            std::ifstream pixels("output.rgba", std::ios::binary);
            std::vector<std::byte> expected(data.bytes.size());
            Require(pixels.read(reinterpret_cast<char*>(expected.data()), expected.size()) &&
                        expected == data.bytes,
                    "Capture differs from business output");
            std::cout << "capture-bytes=" << data.bytes.size() << '\n';
        }
#endif
#if ORIGO_MEASURE
        p::History history{ids.Run(), 1,
                           app::ProfileHistoryBudget(2, 4, 1, app::kProfileBudgetBytes),
                           cpu.Definitions().Entries()};
        p::MeasurementWindow window{history, {1, 0, 1, UINT64_MAX, p::Anchor::Scene, true, true}};
        p::Sample row{};
        row.key = {ids.Run(), 1, scene.graph.operation};
        Require(row.CopyCpu(cpu.Finish().value()) && row.scopeCount == 1 &&
                    row.scopes[0].ElapsedTicks(),
                "Missing host scope");
        row.step = 1;
        row.attempt = p::Attempt::Submitted;
        row.scene = pub.sceneId;
        row.sequence = pub.sequence;
        row.revision = pub.revision;
        row.uploadBytes = pub.uploadBytes;
        row.uploads = pub.uploadCounts;
        row.color = frame.color.GetContentRevision();
        row.producerPoint = producerPoint;
        row.producerColor = importedColor;
        row.presentation = p::Presentation::Offscreen;
        row.draws = frame.raster.draws;
        row.triangles = frame.raster.triangles;
        row.width = view.extent.width;
        row.height = view.extent.height;
        row.verticalFovRadians = view.verticalFovRadians;
        row.nearPlaneMeters = view.nearPlaneMeters;
        for (size_t i = 0; i < 4; ++i)
        {
            for (size_t j = 0; j < 4; ++j)
            {
                row.worldToView[i * 4 + j] = view.worldToView[i][j];
            }
        }
        std::ranges::copy(std::string_view("Square"), row.workload.begin());
        app::DescribeGraph(row.sceneGraph, scene.graph, primary);
        app::DescribeGraph(row.outputGraph, output, composite);
        const auto handle = history.Append(row).value();
        window.Observe(handle);
        Require(primary.decision.actual == rg::TimingMode::Graph &&
                    (pressure ? composite.decision.actual == rg::TimingMode::Off &&
                                    composite.decision.issue == rg::TimingIssue::Busy
                              : composite.decision.actual == rg::TimingMode::Graph),
                "Unexpected timing admission");
        auto now = []
        {
            return std::chrono::duration_cast<std::chrono::nanoseconds>(
                       std::chrono::steady_clock::now().time_since_epoch())
                .count();
        };
        Require(timings.Pending() == (pressure ? 1 : 2), "Wrong pending timing count");
        while (timings.Pending())
        {
            auto result = timings.Poll();
            std::optional<double> ns;
            Require(result &&
                        app::DeliverTiming(history, handle, queue, *result, row.step, now(), &ns) &&
                        ns,
                    "Missing decoded GPU time");
            std::cout << "timed point=" << result->point->GetValue() << " ns=" << *ns << '\n';
#if ORIGO_CAPTURE
            Require(app::CaptureTiming(evidence, queue, *result, ns) &&
                        !app::CaptureTiming(evidence, queue, *result, ns) && index.Update(evidence),
                    "Incorrect delayed capture delivery");
#endif
        }
        Require(window.Collect(now()) && window.Size() == 1, "Measurement did not seal");
        const nlohmann::json gpu{{"name", device.GetAdapterInfo().name}};
        const nlohmann::json workload{
            {"name", "Square"}, {"width", row.width}, {"height", row.height}};
        const auto success =
            app::WriteMeasurementReport("measurement.json", window,
                                        {"Offscreen",
                                         app::MeasurementMode(p::TimingDetail::Graph),
                                         gpu,
                                         workload,
                                         app::kProfileBudgetBytes,
                                         {}});
        Require(success == !pressure, "Wrong measurement verdict");
        std::cout << "measurement=" << (success ? "complete" : "output-busy") << '\n';
#endif
#if ORIGO_CAPTURE
#if ORIGO_MEASURE
        app::ProfileProjection projection(index);
        Require(!projection.Sync(history) && !index.Usage().profileGaps,
                "Profile projection failed");
#endif
        const auto* entry = index.Find(first->id);
        Require(entry && entry->submission == evidence && !evidence.Pending() &&
                    entry->profile.has_value() == bool(ORIGO_MEASURE) &&
                    (!entry->profile || entry->profile->draws == frame.raster.draws) &&
                    evidence.output->timing == (!ORIGO_MEASURE ? capture::Delivery::NotSelected
                                                : pressure     ? capture::Delivery::BudgetFull
                                                               : capture::Delivery::Available) &&
                    evidence.primary.nanoseconds.has_value() == bool(ORIGO_MEASURE) &&
                    evidence.output->nanoseconds.has_value() == (ORIGO_MEASURE && !pressure),
                "Index did not settle the original operation");
        std::cout << "indexed run=" << first->id.run << " operation=" << first->id.operation
                  << " projection=" << entry->profile.has_value() << '\n';
#endif
    }
}
