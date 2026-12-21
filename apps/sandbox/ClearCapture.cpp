#include "ClearCapture.h"

#include "CommandLine.h"

#if ORIGO_SANDBOX_HAS_RENDERGRAPH
#include "OffscreenBatch.h"
#endif

#include <nlohmann/json.hpp>

#include <array>
#include <format>
#include <iostream>
#include <utility>

namespace origo::sandbox
{
    namespace
    {
        using Json = nlohmann::json;

        constexpr rhi::Extent2D kCaptureExtent{7, 5};
        const rhi::TextureDesc kCaptureTarget{kCaptureExtent.width, kCaptureExtent.height,
                                              kCaptureFormat};
        constexpr rhi::AccessScope kNoAccess{rhi::PipelineStage::None, rhi::Access::None};
        // Discarded contents need no access, but the first write still follows the swapchain
        // acquire wait at color attachment output.
        constexpr rhi::AccessScope kAcquireOrder{rhi::PipelineStage::ColorAttachmentOutput,
                                                 rhi::Access::None};
        constexpr rhi::AccessScope kColorWrite{rhi::PipelineStage::ColorAttachmentOutput,
                                               rhi::Access::ColorAttachmentWrite};
        constexpr rhi::AccessScope kCopyRead{rhi::PipelineStage::Copy, rhi::Access::CopyRead};
        constexpr rhi::AccessScope kCopyWrite{rhi::PipelineStage::Copy, rhi::Access::CopyWrite};
        constexpr rhi::AccessScope kHostRead{rhi::PipelineStage::Host, rhi::Access::HostRead};
        constexpr uint64_t kCaptureWaitNs = 5'000'000'000;

        rhi::DrawArguments TriangleArguments(rhi::Extent2D extent)
        {
            const auto [width, height] = extent;
            return {.vertexCount = 3,
                    .viewport = {0, 0, static_cast<float>(width), static_cast<float>(height)},
                    .scissor = {0, 0, width, height}};
        }

        // The access that uses or used the target in `layout` outside the clear.
        rhi::AccessScope GetLayoutAccess(rhi::ImageLayout layout)
        {
            switch (layout)
            {
            case rhi::ImageLayout::Undefined:
                return kAcquireOrder;
            case rhi::ImageLayout::CopySource:
                return kCopyRead;
            default:
                // Presentation is ordered by the submission's semaphore signal.
                return kNoAccess;
            }
        }

        template <typename Target>
        std::optional<rhi::RhiError>
        RecordColorFrame(rhi::CommandList& list, const Target& target, rhi::ImageLayout before,
                         rhi::ImageLayout after, const ClearColor& color,
                         const std::optional<ColorDraw>& draw)
        {
            using rhi::ImageLayout;
            if (auto error = list.Barrier(target, {before, ImageLayout::ColorAttachment,
                                                   GetLayoutAccess(before), kColorWrite}))
            {
                return error;
            }
            if (auto error = list.BeginRendering(target, color))
            {
                return error;
            }
            if (draw)
            {
                if (auto error = list.Draw(draw->pipeline, {}, TriangleArguments(draw->extent)))
                {
                    return error;
                }
            }
            if (auto error = list.EndRendering())
            {
                return error;
            }
            return list.Barrier(
                target, {ImageLayout::ColorAttachment, after, kColorWrite, GetLayoutAccess(after)});
        }

        struct CaptureFrame
        {
            rhi::ReadbackBufferMapping mapping;
            rhi::SyncPoint point;
            std::string graphDump;
        };

        std::variant<CaptureFrame, rhi::RhiError>
        MapFrame(rhi::Device& device, rhi::BufferHandle buffer, const rhi::ReadbackRecord& copied,
                 rhi::SyncPoint point, std::string graphDump = {})
        {
            auto waited = device.GetGraphicsQueue().Wait(point, kCaptureWaitNs);
            if (auto* error = std::get_if<rhi::RhiError>(&waited))
            {
                return std::move(*error);
            }
            if (std::get<rhi::CompletionStatus>(waited) != rhi::CompletionStatus::Completed)
            {
                return rhi::RhiError{
                    "wait for readback",
                    std::format("timed out at graphics timeline {}", point.GetValue()),
                    {}};
            }
            auto mapped = device.MapReadback(buffer, copied);
            if (auto* error = std::get_if<rhi::RhiError>(&mapped))
            {
                return std::move(*error);
            }
            return CaptureFrame{std::get<rhi::ReadbackBufferMapping>(std::move(mapped)), point,
                                std::move(graphDump)};
        }

        std::variant<CaptureFrame, rhi::RhiError>
        ReadFrame(rhi::Device& device, rhi::TextureHandle texture, rhi::BufferHandle buffer,
                  rhi::BufferImageLayout layout, rhi::ImageLayout before, const ClearColor& color,
                  const std::optional<ColorDraw>& draw)
        {
            auto& queue = device.GetGraphicsQueue();
            auto begun = queue.Begin();
            if (auto* error = std::get_if<rhi::RhiError>(&begun))
            {
                return std::move(*error);
            }
            auto& list = std::get<rhi::CommandList>(begun);
            if (auto error = RecordColorFrame(list, texture, before, rhi::ImageLayout::CopySource,
                                              color, draw))
            {
                return std::move(*error);
            }
            auto copied = list.CopyTextureToBuffer(texture, buffer, layout);
            if (auto* error = std::get_if<rhi::RhiError>(&copied))
            {
                return std::move(*error);
            }
            if (auto error = list.Barrier(buffer, kCopyWrite, kHostRead))
            {
                return std::move(*error);
            }
            auto submitted = queue.Submit(std::move(list));
            if (auto* rejected = std::get_if<rhi::NotEnqueued>(&submitted))
            {
                return std::move(rejected->error);
            }
            if (auto* error = std::get_if<rhi::RhiError>(&submitted))
            {
                return std::move(*error);
            }
            return MapFrame(device, buffer, std::get<rhi::ReadbackRecord>(copied),
                            std::get<rhi::SyncPoint>(submitted));
        }

#if ORIGO_SANDBOX_HAS_RENDERGRAPH
        std::variant<CaptureFrame, rhi::RhiError>
        ReadGraphFrame(rhi::Device& device, rendergraph::TransientPool& pool,
                       rhi::BufferHandle buffer, rhi::BufferImageLayout layout, uint64_t bufferSize,
                       const ClearColor& color, const std::optional<ColorDraw>& draw,
                       rendergraph::ImportedResource& readback, rendergraph::TimingRequest& timing)
        {
            using namespace rendergraph;
            Graph graph;
            const auto color0 = graph.CreateTexture("Color", kCaptureTarget);
            const auto buffer0 = graph.ImportBuffer(
                "Readback", buffer,
                {bufferSize, rhi::MemoryUsage::Readback, rhi::BufferUsage::CopyDestination},
                readback.GetSnapshot());
            const auto drawPass = graph.AddPass("DrawTriangle", PassKind::Graphics);
            const auto color1 = graph.UseAttachment(drawPass, color0, {}, {.clearColor = color});
            const auto copyPass = graph.AddPass("ReadColor", PassKind::Copy);
            const auto source =
                graph.Read(copyPass, color1.version, {Usage::CopySource}, TextureRange{});
            std::array<rhi::BufferRange, kCaptureExtent.height> rows{};
            constexpr auto rowBytes = rhi::GetRgba8RowBytes(kCaptureExtent.width);
            for (size_t row = 0; row < rows.size(); ++row)
            {
                rows[row] = {layout.offsetBytes + row * layout.rowPitchBytes, rowBytes};
            }
            const auto output = graph.Write(copyPass, buffer0, {Usage::CopyDestination}, rows,
                                            WriteCoverage::FullOverwrite);
            graph.Export(output.version, {Usage::HostRead}, rows);
            auto compiled = graph.Compile();
            if (const auto* error = std::get_if<GraphDiagnostic>(&compiled))
            {
                return rhi::RhiError{
                    "compile graph",
                    std::format("graph diagnostic {}", static_cast<int>(error->code)),
                    {},
                    rhi::RhiErrorKind::InvalidUsage};
            }
            const auto& plan = std::get<ExecutionPlan>(compiled);
            const std::array imports{ImportBinding{buffer0.GetResourceIndex(), readback}};
            const std::array callbacks{
                PassCallback{drawPass,
                             GraphicsCallback{[&](GraphicsContext& context)
                                              {
                                                  if (draw)
                                                  {
                                                      static_cast<void>(context.Draw(
                                                          color1.token, draw->pipeline,
                                                          TriangleArguments(draw->extent)));
                                                  }
                                              }}},
                PassCallback{copyPass, CopyCallback{[&](CopyContext& context)
                                                    {
                                                        static_cast<void>(
                                                            context.CopyTextureToReadback(
                                                                source, output.token, layout));
                                                    }}}};
            std::vector<RecordedReadback> readbacks;
            std::vector<CaptureReadback> captures;
            auto recorded =
                RecordOffscreen(plan, device, imports, callbacks,
                                RecordingOptions{.transients = &pool, .timing = &timing});
            if (auto* error = std::get_if<rhi::RhiError>(&recorded))
            {
                return std::move(*error);
            }
            auto& batch = std::get<ExecutionBatch>(recorded);
            auto submitted = SubmitOffscreenBatch(batch, readbacks, captures);
            if (auto* error = std::get_if<rhi::RhiError>(&submitted))
            {
                return std::move(*error);
            }
            const auto& allocation = batch.GetTransientAllocations().front();
            return MapFrame(
                device, buffer, readbacks.front().record, std::get<rhi::SyncPoint>(submitted),
                DumpGraph(plan) + DumpSynchronization(batch.GetSynchronization()) +
                    std::format("allocation r{} {}\n", allocation.resource, allocation.allocation));
        }
#endif

        std::string EncodeRows(const rhi::ReadbackBufferMapping& view)
        {
            constexpr std::string_view digits = "0123456789abcdef";
            const auto desc = view.GetTextureDesc();
            const auto layout = view.GetLayout();
            const auto rowBytes = static_cast<size_t>(rhi::GetRgba8RowBytes(desc.width));
            const auto source = view.GetBytes();
            // Padding has no texels. Zero-fill it without reading uninitialized GPU bytes.
            std::string bytes((static_cast<size_t>(layout.offsetBytes) + source.size()) * 2, '0');
            for (size_t row = 0; row < desc.height; ++row)
            {
                const size_t start = row * layout.rowPitchBytes;
                size_t index = (static_cast<size_t>(layout.offsetBytes) + start) * 2;
                for (const auto texelByte : source.subspan(start, rowBytes))
                {
                    const auto value = std::to_integer<unsigned>(texelByte);
                    bytes[index++] = digits[value >> 4];
                    bytes[index++] = digits[value & 15];
                }
            }
            return bytes;
        }

        void PrintCaptureRecord(const Json& record)
        {
            std::cout << "ORIGO_CAPTURE "
                      << record.dump(-1, ' ', false, Json::error_handler_t::replace) << std::endl;
        }

        Json ReportDetails(const std::vector<rhi::BackendDetail>& details)
        {
            Json result = Json::object();
            for (const auto& detail : details)
            {
                result[detail.key] = detail.value;
            }
            return result;
        }

        void ReportDevice(const rhi::Instance& instance, const rhi::AdapterInfo& adapter,
                          CaptureExecution execution)
        {
            Json driver = nullptr;
            if (adapter.driver)
            {
                driver = {{"name", adapter.driver->name}, {"info", adapter.driver->info}};
            }
            const auto uuid = adapter.deviceUuid;
            const auto luid = adapter.deviceLuid;
            PrintCaptureRecord(
                {{"type", "device"},
                 {"build", ORIGO_BUILD_CONFIGURATION},
                 {"backendKind", FormatBackend(instance.GetBackendKind())},
                 {"executionPath", execution == CaptureExecution::Graph ? "graph" : "manual"},
                 {"uuid", uuid ? Json(rhi::FormatAdapterUuid(*uuid)) : Json()},
                 {"luid", luid ? Json(rhi::FormatAdapterLuid(*luid)) : Json()},
                 {"name", adapter.name},
                 {"driver", driver},
                 {"backend", ReportDetails(adapter.backendDetails)},
                 {"instanceBackend", ReportDetails(instance.GetBackendDetails())},
                 {"queueIndex", 0}});
        }
    }

    std::optional<rhi::RhiError> RecordWindowFrame(rhi::CommandList& list,
                                                   const rhi::AcquiredImage& image,
                                                   const ClearColor& color,
                                                   const std::optional<ColorDraw>& draw)
    {
        return RecordColorFrame(list, image, rhi::ImageLayout::Undefined, rhi::ImageLayout::Present,
                                color, draw);
    }

    void ReportCaptureError(const rhi::RhiError& error, std::optional<size_t> frameIndex)
    {
        const auto& code = error.backendCode;
        PrintCaptureRecord({{"type", "error"},
                            {"operation", error.operation},
                            {"message", error.message},
                            {"backendCode", code ? Json(code->value) : Json()},
                            {"backendCodeSource", code ? Json(code->type) : Json()},
                            {"frameIndex", frameIndex}});
    }

    ExitCode CaptureFrames(const rhi::Instance& instance, rhi::Device& device,
                           std::span<const ClearColor> colors, uint32_t rowAlignment,
                           std::optional<rhi::GraphicsPipelineHandle> pipeline,
                           CaptureExecution execution, [[maybe_unused]] TriangleTiming timing)
    {
        ReportDevice(instance, device.GetAdapterInfo(), execution);
        const auto fail = [](const rhi::RhiError& error)
        {
            ReportCaptureError(error);
            return ExitCode::Failure;
        };
        const auto footprint = device.GetCopyFootprint(kCaptureTarget, rowAlignment);
        if (const auto* error = std::get_if<rhi::RhiError>(&footprint))
        {
            return fail(*error);
        }
        const auto& copy = std::get<rhi::CopyFootprint>(footprint);
        // Exercise the D3D12 placed-footprint alignment as well as its padded rows.
        const uint64_t offset =
            instance.GetBackendKind() == rhi::BackendKind::D3D12 ? copy.offsetAlignment : 0;
        rhi::OwnedTexture target;
        if (execution == CaptureExecution::Manual)
        {
            auto physical = device.CreateTexture(kCaptureTarget);
            if (const auto* error = std::get_if<rhi::RhiError>(&physical))
            {
                return fail(*error);
            }
            target = std::get<rhi::OwnedTexture>(std::move(physical));
        }
        auto readback = device.CreateReadbackBuffer(offset + copy.sizeBytes);
        if (const auto* error = std::get_if<rhi::RhiError>(&readback))
        {
            return fail(*error);
        }
        std::cout << "Readback buffer: "
                  << (instance.GetBackendKind() == rhi::BackendKind::D3D12
                          ? "D3D12 READBACK heap"
                          : "compatible host-visible memory")
                  << '\n';
        const auto texture = target.GetHandle();
        const auto buffer = std::get<rhi::OwnedBuffer>(readback).GetHandle();
#if ORIGO_SANDBOX_HAS_RENDERGRAPH
        rendergraph::TransientPool pool(device);
        rendergraph::ImportedResource readbackState(buffer);
        using rendergraph::TimingMode;
        constexpr uint32_t kTrianglePasses = 2; // Draw and readback.
        constexpr uint32_t kTriangleMarkers = 2 * (1 + kTrianglePasses);
        rendergraph::GpuTimings timings(
            device, {1, kTriangleMarkers, kTriangleMarkers * sizeof(uint64_t), 1});
        const std::array targets{rendergraph::TimingTarget{"DrawTriangle"}};
        rendergraph::TimingRequest request{timings, TimingMode::Off};
        switch (timing)
        {
        case TriangleTiming::Graph:
            request.mode = TimingMode::Graph;
            break;
        case TriangleTiming::Draw:
            request.mode = TimingMode::Selected;
            request.targets = targets;
            break;
        case TriangleTiming::All:
            request.mode = TimingMode::All;
            break;
        case TriangleTiming::Off:
            break;
        }
#endif
        const auto draw =
            pipeline ? std::optional{ColorDraw{*pipeline, kCaptureExtent}} : std::nullopt;
        auto before = rhi::ImageLayout::Undefined;
        for (size_t i = 0; i < colors.size(); ++i)
        {
            const auto result = [&]
            {
#if ORIGO_SANDBOX_HAS_RENDERGRAPH
                if (execution == CaptureExecution::Graph)
                {
                    return ReadGraphFrame(device, pool, buffer, {offset, copy.rowPitchBytes},
                                          offset + copy.sizeBytes, colors[i], draw, readbackState,
                                          request);
                }
#endif
                return ReadFrame(device, texture, buffer, {offset, copy.rowPitchBytes}, before,
                                 colors[i], draw);
            }();
            if (const auto* error = std::get_if<rhi::RhiError>(&result))
            {
#if ORIGO_SANDBOX_HAS_RENDERGRAPH
                timings.Stop();
#endif
                ReportCaptureError(*error, i);
                return ExitCode::Failure;
            }
            const auto& frame = std::get<CaptureFrame>(result);
#if ORIGO_SANDBOX_HAS_RENDERGRAPH
            if (timing != TriangleTiming::Off)
            {
                // The business readback already observed this submission's completion.
                const auto sample = timings.Poll();
                if (!sample || sample->error || sample->point->GetValue() != frame.point.GetValue())
                {
                    timings.Stop();
                    ReportCaptureError({"collect GPU timings", "missing submission result"}, i);
                    return ExitCode::Failure;
                }
                std::array<rhi::TimestampDelta, kTrianglePasses> bodies;
                const auto count = sample->plan.passes.size();
                if (count > bodies.size())
                {
                    ReportCaptureError({"measure graph", "unexpected pass count"}, i);
                    return ExitCode::Failure;
                }
                const auto graph = sample->MeasureAll(std::span(bodies).first(count));
                const auto* delta = std::get_if<rhi::TimestampDelta>(&graph);
                if (!delta)
                {
                    ReportCaptureError({"measure graph", "invalid interval"}, i);
                    return ExitCode::Failure;
                }
                Json passes = Json::array();
                for (size_t j = 0; j < count; ++j)
                {
                    const auto& pass = sample->plan.passes[j];
                    passes.push_back({{"pass", pass.pass},
                                      {"name", pass.name},
                                      {"begin", pass.body.begin},
                                      {"end", pass.body.end},
                                      {"nanoseconds", bodies[j].nanoseconds}});
                }
                PrintCaptureRecord(
                    {{"type", "gpuTiming"},
                     {"index", i},
                     {"graphicsTimelineValue", frame.point.GetValue()},
                     {"ticks", sample->ticks},
                     {"stage", sample->clock.stage == rhi::TimestampStage::AllCommands
                                   ? "all-commands"
                                   : "end-of-pipe"},
                     {"validBits", sample->clock.validBits},
                     {"nanosecondsPerTick", sample->clock.nanosecondsPerTick},
                     {"ticksPerSecond", sample->clock.ticksPerSecond},
                     {"upperBoundNs", sample->upperBoundNs},
                     {"graphNanoseconds", delta->nanoseconds},
                     {"passes", passes}});
            }
#endif
            const auto desc = frame.mapping.GetTextureDesc();
            const auto layout = frame.mapping.GetLayout();
            PrintCaptureRecord({{"type", "frame"},
                                {"index", i},
                                {"width", desc.width},
                                {"height", desc.height},
                                {"format", "RGBA8_UNORM"},
                                {"offsetBytes", layout.offsetBytes},
                                {"rowPitchBytes", layout.rowPitchBytes},
                                {"graphicsTimelineValue", frame.point.GetValue()},
                                {"graphDump", frame.graphDump},
                                {"bytes", EncodeRows(frame.mapping)}});
            before = rhi::ImageLayout::CopySource;
        }
        return ExitCode::Success;
    }
}
