#pragma once

#include "Backend.h"
#include "D3D12Native.h"

namespace origo::rhi::d3d12
{
    struct Device;

    [[nodiscard]] std::optional<RhiError> CheckBindless(ID3D12Device& device,
                                                        const BindlessDesc& request,
                                                        std::vector<std::string>& reasons);

    class Bindless final : public detail::BindlessBackend
    {
    public:
        Bindless(Device& owner, const BindlessDesc& request);
        ~Bindless() override;

        [[nodiscard]] std::optional<RhiError> Initialize();
        BindlessInfo GetInfo() const override { return m_Info; }
        [[nodiscard]] ID3D12RootSignature* GetRootSignature() const { return m_Root.Get(); }
        WriteResult WriteTexture(uint32_t index, detail::TextureBackend& texture) override;
        WriteResult WriteBuffer(uint32_t index, DescriptorKind kind, detail::BufferBackend& buffer,
                                BufferViewRange range, uint32_t strideBytes) override;
        WriteResult WriteSampler(uint32_t index, const SamplerDesc& desc) override;
        void RecordCompute(detail::CommandStorage& storage,
                           const detail::PreparedBindings& bindings) override;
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
