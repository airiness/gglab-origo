#pragma once

#include "BindlessAbiProbe.h"

#include <origo/rhi/Instance.h>
#include <origo/rhi/Swapchain.h>

namespace origo::rhi::test
{
    struct GatedReadback
    {
        virtual ~GatedReadback() = default;
        virtual void Release() = 0;
        virtual std::vector<std::byte> Finish(uint64_t value) = 0;
    };

    [[nodiscard]] BackendKind GetProbeBackend();
    [[nodiscard]] std::unique_ptr<GatedReadback> BlockQueue(Device& device, BufferHandle readback);

    void CheckIndependentBindings(Device& device, ComputePipelineHandle compute,
                                  const Fixture& fixture);
    void CheckMeshIndirect(Device& device, const MeshPipelineDesc& desc,
                           const MeshWorkInput& input);
    void CheckDevicePipelines(Device& device, std::span<const std::byte> stages);
    void CheckPipelineBindings(Device& device, std::span<const std::byte> bytes);
    void CheckDrawVertexCounts(Device& device, std::span<const std::byte> bytes);
    void CheckColorAttachmentLifetime(Device& device, std::span<const std::byte> bytes);
    void CheckDrawSystemValues(Device& device, std::span<const std::byte> bytes);
    void CheckVertexPulling(Device& device, std::span<const std::byte> bytes);
    void CheckReverseZ(Device& device, std::span<const std::byte> bytes);
    void CheckDualStageSampling(Device& device, std::span<const std::byte> bytes);
    void CheckDrawBindingReplacement(Device& device, Swapchain& swapchain,
                                     std::span<const std::byte> bytes);
    void CheckAttachmentBlend(Device& device, std::span<const std::byte> bytes);
    void CheckDepthDraw(Device& device, std::span<const std::byte> bytes);
    void CheckDepthClear(Device& device);
    void CheckDepthAttachmentRollback(Device& device);
    void ArmDepthViewFailure();
    struct AllocationTotals
    {
        uint64_t count;
        uint64_t bytes;
        bool operator==(const AllocationTotals&) const = default;
    };
    AllocationTotals NativeAllocationTotals(Device& device);
    void CheckGeneratedVertices(Device& device, std::span<const std::byte> producer,
                                std::span<const std::byte> consumer);
    void CheckPipelineLimits(Device& device, const GraphicsPipelineDesc& graphics,
                             const ComputePipelineDesc& compute);
    void CheckPipelineRollback(Device& device, const GraphicsPipelineDesc& graphics,
                               const ComputePipelineDesc& compute);
    void ObservePipelineDestruction(Queue& queue, GraphicsPipelineHandle graphics,
                                    ComputePipelineHandle compute);
    std::array<unsigned, 2> NativePipelineDestructions();
    void ObserveColorAttachmentDestruction(Device& device, TextureHandle target);
    unsigned NativeColorAttachmentDestructions();
    void CheckVersionReplacement(Device& device, ComputePipelineHandle compute,
                                 const Fixture& fixture, bool submitOld);
}
