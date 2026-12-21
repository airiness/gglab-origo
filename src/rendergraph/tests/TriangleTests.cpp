#include <origo/core/Require.h>
#include <origo/rendergraph/Execution.h>
#include <origo/rhi/test/ResultTestSupport.h>
#include <origo/rhi/test/TriangleCapture.h>

#include <nlohmann/json.hpp>

#include <chrono>
#include <cstdlib>
#include <format>
#include <iostream>
#include <thread>

namespace
{
    using namespace origo;
    using namespace origo::rendergraph;
    using namespace origo::rhi::tests;
    using Json = nlohmann::json;
    constexpr uint32_t kPassCount = 2;
    constexpr uint32_t kMarkers = kMarkersPerInterval * (1 + kPassCount);

    SubmittedGraph Submit(ExecutionBatch& batch)
    {
        auto failure = batch.GetRecordingError();
        if (!failure)
        {
            auto result = batch.Submit();
            if (auto* submitted = std::get_if<SubmittedGraph>(&result))
            {
                return std::move(*submitted);
            }
            const auto* rejected = std::get_if<SubmitNotEnqueued>(&result);
            failure = rejected ? rejected->error : std::get<rhi::RhiError>(result);
        }
        // An unsubmitted list still borrows the imported buffer and transient target.
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (batch.HasPendingList())
        {
            const auto error = batch.Cancel();
            if (!batch.HasPendingList())
            {
                Check(error);
                break;
            }
            if (std::chrono::steady_clock::now() >= deadline)
            {
                std::cerr << "DrawTriangle cancellation timed out after "
                          << rhi::FormatError(*failure) << std::endl;
                std::_Exit(EXIT_FAILURE);
            }
            std::this_thread::yield();
        }
        CheckError(*failure);
    }

    Json Clock(const rhi::TimestampCapabilities& clock)
    {
        return {{"stage",
                 clock.stage == rhi::TimestampStage::AllCommands ? "all-commands" : "end-of-pipe"},
                {"validBits", clock.validBits},
                {"nanosecondsPerTick", clock.nanosecondsPerTick},
                {"ticksPerSecond", clock.ticksPerSecond}};
    }

    Json Measure(const GpuTimingResult& sample)
    {
        std::vector<rhi::TimestampDelta> bodies(sample.plan.passes.size());
        const auto graph = sample.MeasureAll(bodies);
        core::Require(std::holds_alternative<rhi::TimestampDelta>(graph),
                      "Invalid DrawTriangle timestamp interval");
        Json passes = Json::array();
        for (size_t i = 0; i < bodies.size(); ++i)
        {
            const auto& pass = sample.plan.passes[i];
            passes.push_back({{"pass", pass.pass},
                              {"name", pass.name},
                              {"begin", pass.body.begin},
                              {"end", pass.body.end},
                              {"nanoseconds", bodies[i].nanoseconds}});
        }
        return {{"clock", Clock(sample.clock)},
                {"graphicsTimelineValue", sample.point->GetValue()},
                {"upperBoundNs", sample.upperBoundNs},
                {"ticks", sample.ticks},
                {"graphNanoseconds", std::get<rhi::TimestampDelta>(graph).nanoseconds},
                {"passes", passes}};
    }

    void DrawGraph(const TriangleCapture& capture, std::string_view timing)
    {
        Graph graph;
        ImportedResource readback(capture.readback);
        const auto color = graph.CreateTexture("Color", kTriangleColor);
        const auto buffer = graph.ImportBuffer(
            "Readback", capture.readback,
            {capture.bufferBytes, rhi::MemoryUsage::Readback, rhi::BufferUsage::CopyDestination},
            readback.GetSnapshot());
        const auto draw = graph.AddPass("DrawTriangle", PassKind::Graphics);
        const auto target = graph.UseAttachment(draw, color, {}, {.clearColor = kTriangleClear});
        const auto copy = graph.AddPass("ReadColor", PassKind::Copy);
        const auto source = graph.Read(copy, target.version, {Usage::CopySource}, TextureRange{});
        std::array<rhi::BufferRange, kTriangleExtent.height> rows{};
        for (size_t i = 0; i < rows.size(); ++i)
        {
            rows[i] = {capture.layout.offsetBytes + i * capture.layout.rowPitchBytes,
                       rhi::GetRgba8RowBytes(kTriangleExtent.width)};
        }
        const auto output =
            graph.Write(copy, buffer, {Usage::CopyDestination}, rows, WriteCoverage::FullOverwrite);
        graph.Export(output.version, {Usage::HostRead}, rows);
        auto compiled = graph.Compile();
        if (const auto* error = std::get_if<GraphDiagnostic>(&compiled))
        {
            throw std::runtime_error("DrawTriangle graph diagnostic " +
                                     std::to_string(static_cast<int>(error->code)));
        }
        const auto& plan = std::get<ExecutionPlan>(compiled);
        const std::array imports{ImportBinding{buffer.GetResourceIndex(), readback}};
        const rhi::DrawArguments args{
            .vertexCount = 3,
            .viewport = {0, 0, static_cast<float>(kTriangleExtent.width),
                         static_cast<float>(kTriangleExtent.height)},
            .scissor = {0, 0, kTriangleExtent.width, kTriangleExtent.height}};
        const std::array callbacks{
            PassCallback{draw, GraphicsCallback{[&](GraphicsContext& context)
                                                {
                                                    static_cast<void>(context.Draw(
                                                        target.token, capture.pipeline, args));
                                                }}},
            PassCallback{copy, CopyCallback{[&](CopyContext& context)
                                            {
                                                static_cast<void>(context.CopyTextureToReadback(
                                                    source, output.token, capture.layout));
                                            }}}};

        TransientPool pool(capture.device);
        GpuTimings timings(capture.device, {1, kMarkers, kMarkers * sizeof(uint64_t), 1});
        const std::array selected{TimingTarget{"DrawTriangle", {}}};
        TimingRequest request{timings, TimingMode::Off};
        if (timing == "draw")
        {
            request.mode = TimingMode::Selected;
            request.targets = selected;
        }
        else if (timing != "off")
        {
            request.mode = timing == "all" ? TimingMode::All : TimingMode::Graph;
        }

        auto batch =
            Take(RecordOffscreen(plan, capture.device, imports, callbacks,
                                 RecordingOptions{.transients = &pool, .timing = &request}));
        const auto submitted = Submit(batch);
        try
        {
            const auto& run = batch.GetRunRecord();
            core::Require(run.passes.size() == kPassCount && run.barriers.size() == 3 &&
                              run.commands.size() == 1 &&
                              run.commands.front().pass == run.passes.front() &&
                              submitted.readbacks.size() == 1 &&
                              submitted.readbacks.front().buffer == capture.readback,
                          "Expected three barriers, one draw and one readback");
            capture.Read(submitted.point, submitted.readbacks.front().record);
            const auto& allocations = batch.GetTransientAllocations();
            core::Require(allocations.size() == 1, "Expected one transient color attachment");
            // Emit the barriers that were actually recorded, in command order.
            SynchronizationPlan recorded;
            recorded.hazards = batch.GetSynchronization().hazards;
            for (const auto& barrier : run.barriers)
            {
                recorded.barriers.push_back(barrier.barrier);
            }
            Json result{
                {"dump", DumpGraph(plan) + DumpSynchronization(recorded) +
                             std::format("allocation r{} {}\n", allocations.front().resource,
                                         allocations.front().allocation)}};
            const auto sample = timings.Poll();
            core::Require(request.decision.actual == request.mode && timings.Pending() == 0 &&
                              bool(sample) == (request.mode != TimingMode::Off),
                          "Unexpected timing decision or delivery count");
            if (sample)
            {
                auto& queue = capture.device.GetGraphicsQueue();
                const auto clock = Take(queue.GetTimestampCapabilities());
                core::Require(!sample->error && sample->point && queue.Owns(*sample->point) &&
                                  sample->point->GetValue() == submitted.point.GetValue() &&
                                  sample->recording == request.decision.recording &&
                                  sample->clock.domain == clock.domain,
                              "Timing does not belong to the submitted graph");
                result["queueClock"] = Clock(clock);
                result["timing"] = Measure(*sample);
            }
            std::cout << "ORIGO_READBACK graph " << result.dump() << std::endl;
        }
        catch (...)
        {
            timings.Stop();
            throw;
        }
    }
}

int main(int argc, char** argv)
{
    return RunTriangle(argc, argv, TrianglePath::Graph, DrawGraph);
}
