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
        virtual void Dispatch(Queue& queue) = 0;
        virtual std::unique_ptr<GatedReadback> Block(Device& device, BufferHandle readback) = 0;
    };

    [[nodiscard]] BackendKind GetProbeBackend();
    [[nodiscard]] std::unique_ptr<ComputeDispatch>
    CreateCompute(Device& device, std::span<const uint32_t> shader, std::string_view entryPoint);

    void CheckIndependentBindings(Device& device, ComputeDispatch& compute, const Fixture& fixture);
    void CheckVersionReplacement(Device& device, ComputeDispatch& compute, const Fixture& fixture,
                                 bool submitOld);
}
