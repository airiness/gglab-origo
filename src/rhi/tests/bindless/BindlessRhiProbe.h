#pragma once

#include "BindlessAbiProbe.h"
#include "BindingArguments.h"

#include <BindlessProbe/ReadBindings.h>

namespace origo::rhi::test
{
    namespace probeShader = shader::ids::BindlessProbe::ReadBindings;
    inline constexpr detail::BindingRequirements kProbeLayout{
        probeShader::kDefaultComputePassSizeBytes, probeShader::kDefaultComputePushSizeBytes};

    struct GatedReadback
    {
        virtual ~GatedReadback() = default;
        virtual void Release() = 0;
        virtual std::vector<std::byte> Finish(uint64_t value) = 0;
    };

    struct ComputeDispatch
    {
        explicit ComputeDispatch(OwnedComputePipeline pipeline) : m_Pipeline(std::move(pipeline)) {}
        void Dispatch(Queue& queue);

    private:
        OwnedComputePipeline m_Pipeline;
    };

    [[nodiscard]] BackendKind GetProbeBackend();
    [[nodiscard]] std::unique_ptr<ComputeDispatch>
    CreateComputeDispatch(OwnedComputePipeline pipeline);
    [[nodiscard]] std::unique_ptr<GatedReadback> BlockQueue(Device& device, BufferHandle readback);

    void CheckIndependentBindings(Device& device, ComputeDispatch& compute, const Fixture& fixture);
    void CheckPipelineCreation(Device& device, const std::filesystem::path& artifact);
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
    void CheckPipelineRollback(Device& device, const GraphicsPipelineDesc& graphics,
                               const ComputePipelineDesc& compute);
    void RecordTestDispatch(Queue& queue);
    void ObservePipelineDestruction(Queue& queue, GraphicsPipelineHandle graphics,
                                    ComputePipelineHandle compute);
    std::array<unsigned, 2> NativePipelineDestructions();
    void ObserveColorAttachmentDestruction(Device& device, TextureHandle target);
    unsigned NativeColorAttachmentDestructions();
    void CheckVersionReplacement(Device& device, ComputeDispatch& compute, const Fixture& fixture,
                                 bool submitOld);
}
