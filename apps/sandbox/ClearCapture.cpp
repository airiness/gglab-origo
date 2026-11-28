#include "ClearCapture.h"

#include "CommandLine.h"

#include <nlohmann/json.hpp>

#include <format>
#include <iostream>
#include <utility>

namespace origo::sandbox
{
    namespace
    {
        using Json = nlohmann::json;

        constexpr rhi::TextureDesc kCaptureTarget{7, 5, kCaptureFormat};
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
                const auto [width, height] = draw->extent;
                const rhi::DrawArguments arguments{
                    .vertexCount = 3,
                    .viewport = {0, 0, static_cast<float>(width), static_cast<float>(height)},
                    .scissor = {0, 0, width, height}};
                if (auto error = list.Draw(draw->pipeline, {}, arguments))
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
        };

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
            const auto point = std::get<rhi::SyncPoint>(submitted);
            auto waited = queue.Wait(point, kCaptureWaitNs);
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
            auto mapped = device.MapReadback(buffer, std::get<rhi::ReadbackRecord>(copied));
            if (auto* error = std::get_if<rhi::RhiError>(&mapped))
            {
                return std::move(*error);
            }
            return CaptureFrame{std::get<rhi::ReadbackBufferMapping>(std::move(mapped)), point};
        }

        std::string EncodeRows(const rhi::ReadbackBufferMapping& view)
        {
            constexpr std::string_view digits = "0123456789abcdef";
            const auto desc = view.GetTextureDesc();
            const auto layout = view.GetLayout();
            constexpr size_t rgba8BytesPerTexel = 4;
            const size_t rowBytes = desc.width * rgba8BytesPerTexel;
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

        void ReportDevice(const rhi::Instance& instance, const rhi::AdapterInfo& adapter)
        {
            Json driver = nullptr;
            if (adapter.driver)
            {
                driver = {{"name", adapter.driver->name}, {"info", adapter.driver->info}};
            }
            const auto uuid = adapter.deviceUuid;
            const auto luid = adapter.deviceLuid;
            PrintCaptureRecord({{"type", "device"},
                                {"build", ORIGO_BUILD_CONFIGURATION},
                                {"backendKind", FormatBackend(instance.GetBackendKind())},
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

    std::string FormatAdapterIdentity(const rhi::AdapterInfo& adapter)
    {
        if (adapter.deviceUuid)
        {
            return rhi::FormatAdapterUuid(*adapter.deviceUuid);
        }
        if (adapter.deviceLuid)
        {
            return rhi::FormatAdapterRequest(*adapter.deviceLuid);
        }
        return "no UUID or LUID";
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
                           std::optional<rhi::GraphicsPipelineHandle> pipeline)
    {
        ReportDevice(instance, device.GetAdapterInfo());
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
        auto target = device.CreateTexture(kCaptureTarget);
        if (const auto* error = std::get_if<rhi::RhiError>(&target))
        {
            return fail(*error);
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
        const auto texture = std::get<rhi::OwnedTexture>(target).GetHandle();
        const auto buffer = std::get<rhi::OwnedBuffer>(readback).GetHandle();
        const auto draw =
            pipeline
                ? std::optional{ColorDraw{*pipeline, {kCaptureTarget.width, kCaptureTarget.height}}}
                : std::nullopt;
        auto before = rhi::ImageLayout::Undefined;
        for (size_t i = 0; i < colors.size(); ++i)
        {
            const auto result = ReadFrame(device, texture, buffer, {offset, copy.rowPitchBytes},
                                          before, colors[i], draw);
            if (const auto* error = std::get_if<rhi::RhiError>(&result))
            {
                ReportCaptureError(*error, i);
                return ExitCode::Failure;
            }
            const auto& frame = std::get<CaptureFrame>(result);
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
                                {"bytes", EncodeRows(frame.mapping)}});
            before = rhi::ImageLayout::CopySource;
        }
        return ExitCode::Success;
    }
}
