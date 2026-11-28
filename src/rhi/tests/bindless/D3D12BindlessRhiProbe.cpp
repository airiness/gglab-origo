#include "BindlessRhiProbe.h"

#include "D3D12Bindless.h"
#include "D3D12CommandList.h"
#include "D3D12Device.h"
#include "D3D12Resources.h"
#include "D3D12Results.h"
#include "RhiTestAccess.h"

#include <cstring>
#include <string>

namespace origo::rhi::test
{
    using detail::RhiTestAccess;

    namespace
    {
        void CheckHr(HRESULT result, const char* operation)
        {
            if (FAILED(result))
            {
                throw std::runtime_error(std::string(operation) + ": " + d3d12::Code(result).text);
            }
        }

        class D3D12Gate final : public GatedReadback
        {
        public:
            D3D12Gate(const d3d12::Device& device, const d3d12::Buffer& readback)
                : m_Timeline(device.graphics.fence.Get()), m_Native(device.device.Get()),
                  m_Readback(readback.resource.Get()),
                  m_CheckDiagnostics(device.diagnostics.messages.Get() != nullptr)
            {
                CheckHr(m_Native->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&m_Gate)),
                        "create queue gate");
                CheckHr(device.graphics.queue->Wait(m_Gate.Get(), 1), "enqueue gate fence wait");
            }

            ~D3D12Gate() override
            {
                if (!m_Opened)
                {
                    static_cast<void>(m_Gate->Signal(1));
                }
            }

            void Release() override
            {
                CheckHr(m_Gate->Signal(1), "release queue gate");
                m_Opened = true;
            }

            std::vector<std::byte> Finish(uint64_t value) override
            {
                Release();
                CheckHr(m_Timeline->SetEventOnCompletion(value, nullptr),
                        "wait on retained queue timeline");
                CheckHr(m_Native->GetDeviceRemovedReason(), "retained device state");
                // The original Device's InfoQueue was reported before the gate opened.
                d3d12::DeviceDiagnostics diagnostics{"retained dispatch"};
                if (m_CheckDiagnostics)
                {
                    if (const auto error = diagnostics.Start(*m_Native))
                    {
                        throw std::runtime_error(error->operation + ": " + error->message);
                    }
                }
                std::vector<std::byte> bytes(kOutputSize);
                void* data = nullptr;
                const D3D12_RANGE read{0, bytes.size()};
                CheckHr(m_Readback->Map(0, &read, &data), "map retained readback");
                std::memcpy(bytes.data(), data, bytes.size());
                const D3D12_RANGE noWrites{};
                m_Readback->Unmap(0, &noWrites);
                return bytes;
            }

        private:
            ID3D12Fence* m_Timeline;
            ID3D12Device* m_Native;
            ID3D12Resource* m_Readback;
            bool m_CheckDiagnostics;
            d3d12::ComPtr<ID3D12Fence> m_Gate;
            bool m_Opened = false;
        };

        class D3D12Compute final : public ComputeDispatch
        {
        public:
            void Dispatch(Queue& queue) override
            {
                const auto& commands =
                    static_cast<const d3d12::GraphicsCommands&>(RhiTestAccess::GetCommands(queue));
                commands.list->SetPipelineState(pipeline.Get());
                commands.list->Dispatch(1, 1, 1);
            }

            std::unique_ptr<GatedReadback> Block(Device& device, BufferHandle readback) override
            {
                return std::make_unique<D3D12Gate>(
                    static_cast<const d3d12::Device&>(RhiTestAccess::GetDeviceBackend(device)),
                    static_cast<const d3d12::Buffer&>(
                        RhiTestAccess::GetBufferBackend(device, readback)));
            }

            d3d12::ComPtr<ID3D12PipelineState> pipeline;
        };
    }

    BackendKind GetProbeBackend()
    {
        return BackendKind::D3D12;
    }

    std::unique_ptr<ComputeDispatch> CreateCompute(Device& device, std::span<const uint32_t> shader,
                                                   std::string_view)
    {
        const auto& native =
            static_cast<const d3d12::Device&>(RhiTestAccess::GetDeviceBackend(device));
        const auto& bindless =
            static_cast<const d3d12::Bindless&>(RhiTestAccess::GetBindlessBackend(device));
        auto compute = std::make_unique<D3D12Compute>();
        const D3D12_COMPUTE_PIPELINE_STATE_DESC info{.pRootSignature = bindless.GetRootSignature(),
                                                     .CS = {shader.data(), shader.size_bytes()}};
        CheckHr(native.device->CreateComputePipelineState(&info, IID_PPV_ARGS(&compute->pipeline)),
                "create compute pipeline using the production root signature");
        return compute;
    }
}
