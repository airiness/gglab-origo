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
        virtual ~ComputeDispatch() = default;
        explicit ComputeDispatch(OwnedComputePipeline pipeline) : m_Pipeline(std::move(pipeline)) {}
        void Dispatch(Queue& queue);
        virtual std::unique_ptr<GatedReadback> Block(Device& device, BufferHandle readback) = 0;

    private:
        OwnedComputePipeline m_Pipeline;
    };

    [[nodiscard]] BackendKind GetProbeBackend();
    [[nodiscard]] std::unique_ptr<ComputeDispatch>
    CreateComputeDispatch(OwnedComputePipeline pipeline);

    void CheckIndependentBindings(Device& device, ComputeDispatch& compute, const Fixture& fixture);
    void CheckPipelineCreation(Device& device, ComputeDispatch& gateProvider,
                               const std::filesystem::path& artifact);
    void CheckPipelineRollback(Device& device, const GraphicsPipelineDesc& graphics,
                               const ComputePipelineDesc& compute);
    void RecordTestDraw(Device& device, TextureHandle target);
    void RecordTestDispatch(Queue& queue);
    void ObservePipelineDestruction(Queue& queue, GraphicsPipelineHandle graphics,
                                    ComputePipelineHandle compute);
    std::array<unsigned, 2> NativePipelineDestructions();
    void CheckVersionReplacement(Device& device, ComputeDispatch& compute, const Fixture& fixture,
                                 bool submitOld);
}
