#pragma once

#include <origo/rhi/Instance.h>

#include <algorithm>
#include <array>
#include <optional>

namespace origo::rhi::tests
{
    enum class ReadbackScenario
    {
        Readback,
        Linear,
        TextureTransfer,
        ShaderBarriers,
        ListAdapters,
        CaptureClears
    };

    struct ReadbackOptions
    {
        BackendKind backend = ORIGO_RHI_HAS_VULKAN ? BackendKind::Vulkan : BackendKind::D3D12;
        ReadbackScenario scenario = ReadbackScenario::Readback;
        std::optional<AdapterRequest> adapter;
        std::array<std::array<float, 4>, 2> colors{};
        uint32_t rowAlignment = 1;
    };

    ReadbackOptions ParseReadbackOptions(int argc, char** argv);

    // Selection already excludes duplicate LUIDs. A pinned test also needs a unique UUID,
    // even when only one of the matching candidates meets the device requirements.
    inline bool HasAmbiguousUuid(const AdapterSelection& selection)
    {
        if (!selection.requested || !std::holds_alternative<AdapterUuid>(*selection.requested))
        {
            return false;
        }
        const auto& uuid = std::get<AdapterUuid>(*selection.requested);
        return std::ranges::count_if(selection.candidates, [&](const AdapterCandidate& candidate)
                                     { return candidate.adapter.deviceUuid == uuid; }) > 1;
    }

    void PrintAdapters(const Instance& instance, const AdapterSelection& selection);
    void ReportDevice(const Instance& instance, const AdapterInfo& adapter);
    void ReportFrame(size_t index, SyncPoint point, const ReadbackBufferMapping& mapping);
}
