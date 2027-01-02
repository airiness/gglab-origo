#pragma once

#include "Backend.h"
#include "D3D12Native.h"

namespace origo::rhi::d3d12
{
    struct Device;

    // Fixed Tier 1 limits. The runtime exposes the tier, not per-adapter overrides.
    inline constexpr MeshShaderLimits kMeshLimits{
        {128, 128, 128},       128,     256, 256, 32 * 1024, D3D12_MS_TGSM_BYTES_MINIMUM_SUPPORT,
        {65535, 65535, 65535}, 1u << 22};

    struct Pipeline final : detail::PipelineBackend
    {
        explicit Pipeline(Device& owner) : owner(owner) {}
        ~Pipeline() override;
        void Bind(detail::CommandStorage& storage) override;
        Device& owner;
        ComPtr<ID3D12PipelineState> state;
        ComPtr<ID3D12CommandSignature> meshSignature;
    };

    [[nodiscard]] std::optional<RhiError>
    CheckBindless(ID3D12Device& device, const BindlessDesc& request,
                  std::vector<std::string>& reasons,
                  std::optional<MeshShaderLimits>* meshLimits = nullptr);

    class Bindless final : public detail::BindlessBackend
    {
    public:
        Bindless(Device& owner, const BindlessDesc& request);
        ~Bindless() override;

        [[nodiscard]] std::optional<RhiError> Initialize();
        BindlessInfo GetInfo() const override { return m_Info; }
        detail::PipelineResult CreatePipeline(const ComputePipelineDesc& desc) override;
        detail::PipelineResult CreatePipeline(const detail::RasterPipelineDesc& desc) override;
        WriteResult WriteTexture(uint32_t index, detail::TextureBackend& texture,
                                 uint32_t mip) override;
        WriteResult WriteBuffer(uint32_t index, DescriptorKind kind, detail::BufferBackend& buffer,
                                BufferRange range, uint32_t strideBytes) override;
        WriteResult WriteSampler(uint32_t index, const SamplerDesc& desc) override;
        void RecordBindings(detail::CommandStorage& storage,
                            const detail::PreparedBindings& bindings,
                            detail::BindPoint point) override;
        void RetainNativeUntilExit() override;

    private:
        Device& m_Owner;
        BindlessInfo m_Info;
        ComPtr<ID3D12DescriptorHeap> m_Resources;
        ComPtr<ID3D12DescriptorHeap> m_Samplers;
        ComPtr<ID3D12RootSignature> m_Root;
        uint32_t m_ResourceIncrement = 0;
        uint32_t m_SamplerIncrement = 0;
    };
}
