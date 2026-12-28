#include <origo/core/Require.h>
#include <origo/rhi/Instance.h>

#if GPU_TRIANGLE
#include "Triangle.h"
#endif

#include <array>
#include <cstdlib>
#include <cstring>
#include <format>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace
{
    using namespace origo::rhi;
    using origo::core::Require;

    static_assert(ORIGO_RHI_HAS_VULKAN != ORIGO_RHI_HAS_D3D12);
    constexpr auto kBackend = ORIGO_RHI_HAS_VULKAN ? BackendKind::Vulkan : BackendKind::D3D12;
    constexpr Extent2D kExtent{7, 5};
    constexpr uint64_t kTimeoutNs = 10'000'000'000;
    using Pixel = std::array<uint8_t, kRgba8BytesPerTexel>;

    template <typename T, typename... Errors> T Take(std::variant<T, Errors...> result)
    {
        if (const auto* error = std::get_if<RhiError>(&result))
        {
            throw std::runtime_error(FormatError(*error));
        }
        return std::get<T>(std::move(result));
    }

    void Check(std::optional<RhiError> error)
    {
        if (error)
        {
            throw std::runtime_error(FormatError(*error));
        }
    }

    void Verify(const ReadbackBufferMapping& mapping, BufferImageLayout layout)
    {
        Require(mapping.GetOffsetBytes() == layout.offsetBytes &&
                    mapping.GetLayout().rowPitchBytes == layout.rowPitchBytes,
                "Unexpected copy footprint");
        std::cout << "offset=" << layout.offsetBytes << " pitch=" << layout.rowPitchBytes << '\n';
        std::array<std::array<Pixel, kExtent.width>, kExtent.height> pixels;
        std::ofstream output("output.rgba", std::ios::binary);
        output.exceptions(std::ios::badbit | std::ios::failbit);
        // GetBytes already starts at the copy offset. Omit undefined row padding.
        for (uint32_t y = 0; y < kExtent.height; ++y)
        {
            const auto row = mapping.GetBytes().subspan(y * layout.rowPitchBytes,
                                                        GetRgba8RowBytes(kExtent.width));
            std::memcpy(pixels[y].data(), row.data(), row.size());
            output.write(reinterpret_cast<const char*>(row.data()), row.size());
        }
        output.close();

        constexpr Pixel kExpected = GPU_TRIANGLE ? Pixel{0, 128, 255, 255} : Pixel{255, 0, 0, 255};
        for (uint32_t y = 0; y < kExtent.height; ++y)
        {
            for (uint32_t x = 0; x < kExtent.width; ++x)
            {
                const auto& pixel = pixels[y][x];
                for (size_t i = 0; i < pixel.size(); ++i)
                {
                    // RGBA8 conversion of the triangle's half-green can round either way.
                    const int tolerance = GPU_TRIANGLE && i == 1 ? 1 : 0;
                    if (std::abs(pixel[i] - kExpected[i]) > tolerance)
                    {
                        throw std::runtime_error(std::format("Pixel ({},{}) {} expected {}, got {}",
                                                             x, y, "RGBA"[i], kExpected[i],
                                                             pixel[i]));
                    }
                }
            }
        }
        std::cout << "pixels=" << kExtent.width * kExtent.height << '\n';
    }

    void Render(Device& device)
    {
#if GPU_TRIANGLE
        const auto pipeline = consumer::LoadTriangle(device);
#else
        Require(!device.GetBindlessInfo(), "Clear should not enable bindless");
#endif
        const TextureDesc desc{kExtent.width, kExtent.height, TextureFormat::Rgba8Unorm};
        auto texture = Take(device.CreateTexture(desc));
        const auto color = texture.GetHandle();
        // Exercise a padded row and a nonzero aligned offset on both backends.
        constexpr uint32_t kRowAlignmentBytes = 256;
        const auto copy = Take(device.GetCopyFootprint(desc, kRowAlignmentBytes));
        const BufferImageLayout layout{copy.offsetAlignment, copy.rowPitchBytes};
        auto buffer = Take(device.CreateReadbackBuffer(layout.offsetBytes + copy.sizeBytes));
        const auto readback = buffer.GetHandle();
        auto& queue = device.GetGraphicsQueue();
        auto list = Take(queue.Begin());
        constexpr AccessScope write{PipelineStage::ColorAttachmentOutput,
                                    Access::ColorAttachmentWrite};
        Check(list.Barrier(color, {ImageLayout::Undefined,
                                   ImageLayout::ColorAttachment,
                                   {PipelineStage::None, Access::None},
                                   write}));
#if GPU_TRIANGLE
        Check(list.BeginRendering(color, {0.f, 0.f, 0.f, 1.f}));
        Check(list.Draw(pipeline.GetHandle(), {},
                        {.vertexCount = 3,
                         .viewport = {0, 0, static_cast<float>(kExtent.width),
                                      static_cast<float>(kExtent.height)},
                         .scissor = {0, 0, kExtent.width, kExtent.height}}));
#else
        Check(list.BeginRendering(color, {1.f, 0.f, 0.f, 1.f}));
#endif
        Check(list.EndRendering());
        Check(list.Barrier(color, {ImageLayout::ColorAttachment,
                                   ImageLayout::CopySource,
                                   write,
                                   {PipelineStage::Copy, Access::CopyRead}}));
        const auto record = Take(list.CopyTextureToBuffer(color, readback, layout));
        Check(list.Barrier(readback, {PipelineStage::Copy, Access::CopyWrite},
                           {PipelineStage::Host, Access::HostRead}));

        // Unsubmitted lists discard their reservation on destruction, before the resources.
        auto result = queue.Submit(std::move(list));
        if (const auto* rejected = std::get_if<NotEnqueued>(&result))
        {
            throw std::runtime_error(FormatError(rejected->error));
        }
        const auto point = Take(std::move(result));
        std::cout << "graphics submitted=" << point.GetValue() << '\n';
        Require(queue.Owns(point) && point.GetValue() == 1, "Unexpected graphics point");
        Require(Take(queue.Wait(point, kTimeoutNs)) == CompletionStatus::Completed &&
                    Take(queue.Query(point)) == CompletionStatus::Completed,
                "Graphics work incomplete");
        std::cout << "graphics completed=" << point.GetValue() << '\n';
        Verify(Take(device.MapReadback(readback, record)), layout);
    }

    void Report(const AdapterInfo& info)
    {
        std::cout << info.name;
        if (info.deviceLuid)
        {
            std::cout << " luid:" << FormatAdapterLuid(*info.deviceLuid);
        }
        if (info.deviceUuid)
        {
            std::cout << " uuid=" << FormatAdapterUuid(*info.deviceUuid);
        }
        if (info.driver)
        {
            std::cout << " driver=" << info.driver->name << " " << info.driver->info;
        }
        std::cout << '\n';
    }
}

int main(int argc, char** argv)
try
{
    Require(argc == 2, "Expected --list or luid:<16 hex digits>");
    const bool list = std::string_view(argv[1]) == "--list";
    const auto request = ParseAdapterRequest(argv[1]);
    Require(list || (request && std::holds_alternative<AdapterLuid>(*request)), "Expected LUID");
    auto instance = Take(Instance::Create({kBackend}));
    for (const auto& detail : instance.GetBackendDetails())
    {
        std::cout << detail.key << '=' << detail.value << '\n';
    }
    std::optional<BindlessDesc> bindings;
#if GPU_TRIANGLE
    bindings = consumer::kBindings;
#endif
    auto selection =
        SelectAdapters(Take(instance.EnumerateAdapters({.bindless = bindings})), request);
    if (list)
    {
        for (const auto& candidate : selection.candidates)
        {
            Report(candidate.adapter);
            for (const auto& reason : candidate.rejectionReasons)
            {
                std::cout << "Rejected: " << reason << '\n';
            }
        }
        return 0;
    }
    auto device = Take(CreateOnSelectedAdapter<Device>(
        selection, "offscreen",
        [&](const AdapterId& id) { return instance.CreateDevice(id, {.bindless = bindings}); }));
    try
    {
        const auto& info = device.GetAdapterInfo();
        Report(info);
        Require(info.deviceLuid == std::get<AdapterLuid>(*request), "Wrong device LUID");
        for (const auto& detail : info.backendDetails)
        {
            std::cout << detail.key << '=' << detail.value << '\n';
        }
        Render(device);
    }
    catch (...)
    {
        if (const auto error = std::move(device).Shutdown())
        {
            std::cerr << FormatError(*error) << '\n';
        }
        throw;
    }
    Check(std::move(device).Shutdown());
    std::cout << "shutdown=ok\n";
    return 0;
}
catch (const std::exception& error)
{
    std::cerr << error.what() << '\n';
    return 1;
}
