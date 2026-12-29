#include "D3D12Bindless.h"
#include "D3D12CommandList.h"
#include "D3D12Device.h"
#include "D3D12Resources.h"

#include <d3dx12/d3dx12_pipeline_state_stream.h>

#include <utility>

namespace origo::rhi::d3d12
{
    Pipeline::~Pipeline()
    {
        if (owner.retainNative)
        {
            static_cast<void>(state.Detach());
            static_cast<void>(meshSignature.Detach());
        }
    }

    void Pipeline::Bind(detail::CommandStorage& storage)
    {
        static_cast<GraphicsCommands&>(storage).list->SetPipelineState(state.Get());
    }

    void GraphicsCommands::DrawMeshIndirect(detail::PipelineBackend& pipeline,
                                            detail::BufferBackend& buffer,
                                            const DrawMeshIndirectArguments& arguments)
    {
        SetRasterArea(arguments.viewport, arguments.scissor);
        list->ExecuteIndirect(static_cast<Pipeline&>(pipeline).meshSignature.Get(), 1,
                              static_cast<Buffer&>(buffer).resource.Get(), arguments.offsetBytes,
                              nullptr, 0);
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
    detail::PipelineResult Bindless::CreatePipeline(const detail::RasterPipelineDesc& desc)
    {
        const bool mesh = desc.geometry.stage == ShaderStage::Mesh;
        const auto operation = mesh ? "create mesh pipeline" : "create graphics pipeline";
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
            return detail::UsageError(operation, "unsupported color attachment format");
        }
        const bool alpha = desc.colorBlend == ColorBlendMode::Alpha;
        if (alpha && !(support.Support1 & D3D12_FORMAT_SUPPORT1_BLENDABLE))
        {
            return detail::UsageError(operation,
                                      "color attachment format does not support blending");
        }
        if (desc.depthFormat)
        {
            if (auto error = m_Owner.CheckDepthAttachmentSupport())
            {
                return std::move(*error);
            }
        }
        const auto describe = [&](auto& info)
        {
            info.pRootSignature = m_Root.Get();
            info.PS = {desc.fragment.bytecode.data(), desc.fragment.bytecode.size()};
            info.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
            info.RasterizerState.CullMode =
                desc.cullMode == CullMode::Back ? D3D12_CULL_MODE_BACK : D3D12_CULL_MODE_NONE;
            info.RasterizerState.FrontCounterClockwise = TRUE;
            info.RasterizerState.DepthClipEnable = TRUE;
            auto& blend = info.BlendState.RenderTarget[0];
            blend.BlendEnable = alpha;
            blend.SrcBlend = D3D12_BLEND_SRC_ALPHA;
            blend.DestBlend = D3D12_BLEND_INV_SRC_ALPHA;
            blend.BlendOp = D3D12_BLEND_OP_ADD;
            blend.SrcBlendAlpha = D3D12_BLEND_ONE;
            blend.DestBlendAlpha = D3D12_BLEND_INV_SRC_ALPHA;
            blend.BlendOpAlpha = D3D12_BLEND_OP_ADD;
            blend.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
            info.SampleMask = UINT_MAX;
            info.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
            info.NumRenderTargets = 1;
            info.RTVFormats[0] = format;
            info.SampleDesc.Count = 1;
            if (desc.depthFormat)
            {
                info.DSVFormat = DXGI_FORMAT_D32_FLOAT;
                info.DepthStencilState.DepthEnable = TRUE;
                info.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
                info.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_GREATER;
            }
        };
        auto pipeline = std::make_unique<Pipeline>(m_Owner);
        const auto code = desc.geometry.bytecode;
        if (mesh)
        {
            D3DX12_MESH_SHADER_PIPELINE_STATE_DESC info{};
            describe(info);
            info.MS = {code.data(), code.size()};
            CD3DX12_PIPELINE_STATE_STREAM2 stream(info);
            const D3D12_PIPELINE_STATE_STREAM_DESC description{sizeof(stream), &stream};
            const auto result =
                m_Owner.device->CreatePipelineState(&description, IID_PPV_ARGS(&pipeline->state));
            if (FAILED(result))
            {
                return m_Owner.Error("ID3D12Device2::CreatePipelineState", "mesh pipeline", result);
            }
            // No root arguments. The pipeline's queue reference protects both objects.
            static_assert(sizeof(D3D12_DISPATCH_MESH_ARGUMENTS) == sizeof(MeshIndirectRecord));
            const D3D12_INDIRECT_ARGUMENT_DESC argument{
                .Type = D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH_MESH};
            const D3D12_COMMAND_SIGNATURE_DESC signature{sizeof(MeshIndirectRecord), 1, &argument,
                                                         0};
            const auto created = m_Owner.device->CreateCommandSignature(
                &signature, nullptr, IID_PPV_ARGS(&pipeline->meshSignature));
            if (FAILED(created))
            {
                return m_Owner.Error("ID3D12Device::CreateCommandSignature", "dispatch mesh",
                                     created);
            }
            return pipeline;
        }
        D3D12_GRAPHICS_PIPELINE_STATE_DESC info{};
        describe(info);
        info.VS = {code.data(), code.size()};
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
