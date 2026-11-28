#include "D3D12Bindless.h"
#include "D3D12CommandList.h"
#include "D3D12Device.h"

namespace origo::rhi::d3d12
{
    Pipeline::~Pipeline()
    {
        if (owner.retainNative)
        {
            static_cast<void>(state.Detach());
        }
    }

    void Pipeline::Bind(detail::CommandStorage& storage)
    {
        static_cast<GraphicsCommands&>(storage).list->SetPipelineState(state.Get());
    }

    namespace
    {
        DXGI_FORMAT ColorFormat(TextureFormat format)
        {
            switch (format)
            {
            case TextureFormat::Rgba8Unorm:
                return DXGI_FORMAT_R8G8B8A8_UNORM;
            case TextureFormat::Bgra8Unorm:
                return DXGI_FORMAT_B8G8R8A8_UNORM;
            case TextureFormat::Rgba8Srgb:
                return DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
            case TextureFormat::Bgra8Srgb:
                return DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
            }
            return DXGI_FORMAT_UNKNOWN;
        }
    }
    detail::ComputeLimits Bindless::GetComputeLimits() const
    {
        return {
            {D3D12_CS_THREAD_GROUP_MAX_X, D3D12_CS_THREAD_GROUP_MAX_Y, D3D12_CS_THREAD_GROUP_MAX_Z},
            D3D12_CS_THREAD_GROUP_MAX_THREADS_PER_GROUP};
    }
    detail::PipelineResult Bindless::CreatePipeline(const ComputePipelineDesc& desc)
    {
        const auto code = desc.compute.bytecode;
        const D3D12_COMPUTE_PIPELINE_STATE_DESC info{.pRootSignature = m_Root.Get(),
                                                     .CS = {code.data(), code.size()}};
        auto pipeline = std::make_unique<Pipeline>(m_Owner);
        const auto result =
            m_Owner.device->CreateComputePipelineState(&info, IID_PPV_ARGS(&pipeline->state));
        if (FAILED(result))
        {
            return m_Owner.Error("ID3D12Device::CreateComputePipelineState", "compute pipeline",
                                 result);
        }
        return pipeline;
    }
    detail::PipelineResult Bindless::CreatePipeline(const GraphicsPipelineDesc& desc)
    {
        const auto format = ColorFormat(desc.colorFormat);
        D3D12_FEATURE_DATA_FORMAT_SUPPORT support{format};
        const auto queried = m_Owner.device->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT,
                                                                 &support, sizeof(support));
        if (FAILED(queried))
        {
            return m_Owner.Error("ID3D12Device::CheckFeatureSupport", "pipeline color format",
                                 queried);
        }
        if (!(support.Support1 & D3D12_FORMAT_SUPPORT1_RENDER_TARGET))
        {
            return detail::UsageError("create graphics pipeline",
                                      "unsupported color attachment format");
        }
        D3D12_GRAPHICS_PIPELINE_STATE_DESC info{};
        info.pRootSignature = m_Root.Get();
        info.VS = {desc.vertex.bytecode.data(), desc.vertex.bytecode.size()};
        info.PS = {desc.fragment.bytecode.data(), desc.fragment.bytecode.size()};
        info.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
        info.RasterizerState.CullMode =
            desc.cullMode == CullMode::Back ? D3D12_CULL_MODE_BACK : D3D12_CULL_MODE_NONE;
        info.RasterizerState.FrontCounterClockwise = TRUE;
        info.RasterizerState.DepthClipEnable = TRUE;
        info.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
        info.SampleMask = UINT_MAX;
        info.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        info.NumRenderTargets = 1;
        info.RTVFormats[0] = format;
        info.SampleDesc.Count = 1;
        auto pipeline = std::make_unique<Pipeline>(m_Owner);
        const auto result =
            m_Owner.device->CreateGraphicsPipelineState(&info, IID_PPV_ARGS(&pipeline->state));
        if (FAILED(result))
        {
            return m_Owner.Error("ID3D12Device::CreateGraphicsPipelineState", "graphics pipeline",
                                 result);
        }
        return pipeline;
    }
}
