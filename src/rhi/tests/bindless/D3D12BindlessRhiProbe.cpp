#include "BindlessRhiProbe.h"
#include "ContractTestSupport.h"

#include "D3D12Bindless.h"
#include "D3D12CommandList.h"
#include "D3D12Device.h"
#include "D3D12Resources.h"
#include "D3D12Results.h"
#include "RhiTestAccess.h"

#include <origo/core/Require.h>
#include <origo/rhi/RhiError.h>

#include <D3D12MemAlloc.h>

#include <atomic>
#include <cstring>
#include <d3dcommon.h>
#include <string>

namespace origo::rhi::test
{
    using detail::RhiTestAccess;

    namespace
    {
        std::array<std::atomic_uint, 2> destructions{};
        std::atomic_uint attachmentDestructions{};

        void __stdcall CountDestruction(void* count)
        {
            ++*static_cast<std::atomic_uint*>(count);
        }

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
                        throw std::runtime_error(FormatError(*error));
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

    }

    std::unique_ptr<GatedReadback> BlockQueue(Device& device, BufferHandle readback)
    {
        return std::make_unique<D3D12Gate>(
            static_cast<const d3d12::Device&>(RhiTestAccess::GetDeviceBackend(device)),
            static_cast<const d3d12::Buffer&>(RhiTestAccess::GetBufferBackend(device, readback)));
    }

    void CheckPipelineRollback(Device& device, const GraphicsPipelineDesc& graphics,
                               const ComputePipelineDesc& compute)
    {
        auto& native = static_cast<d3d12::Device&>(RhiTestAccess::GetDeviceBackend(device));
        const auto& messages = native.diagnostics.messages;
        if (messages)
        {
            core::Require(messages->GetNumStoredMessages() == 0,
                          "unexpected diagnostics before PSO failure");
        }
        // Valid DXIL from the wrong stage reaches the driver's synchronous PSO validation.
        auto wrongGraphics = graphics;
        wrongGraphics.fragment.bytecode = compute.compute.bytecode;
        auto wrongCompute = compute;
        wrongCompute.compute.bytecode = graphics.vertex.bytecode;
        const auto graphicsError =
            tests::Take<RhiError>(device.CreateGraphicsPipeline(wrongGraphics));
        const auto computeError = tests::Take<RhiError>(device.CreateComputePipeline(wrongCompute));
        core::Require(graphicsError.backendCode &&
                          graphicsError.operation == "ID3D12Device::CreateGraphicsPipelineState" &&
                          computeError.backendCode &&
                          computeError.operation == "ID3D12Device::CreateComputePipelineState",
                      "wrong native PSO failure");
        if (messages)
        {
            const auto count = messages->GetNumStoredMessages();
            core::Require(count >= 2, "expected native PSO diagnostics");
            for (UINT64 i = 0; i < count; ++i)
            {
                SIZE_T size = 0;
                CheckHr(messages->GetMessage(i, nullptr, &size), "size PSO failure");
                std::vector<std::byte> bytes(size);
                auto* message = reinterpret_cast<D3D12_MESSAGE*>(bytes.data());
                CheckHr(messages->GetMessage(i, message, &size), "read PSO failure");
                core::Require(
                    message->ID == D3D12_MESSAGE_ID_CREATEPIXELSHADER_INVALIDSHADERTYPE ||
                        message->ID == D3D12_MESSAGE_ID_CREATECOMPUTEPIPELINESTATE_INVALID_SHADER ||
                        message->ID == D3D12_MESSAGE_ID_CREATECOMPUTESHADER_INVALIDSHADERBYTECODE,
                    std::string("unexpected PSO diagnostic: ") + message->pDescription);
            }
            messages->ClearStoredMessages();
        }
    }

    void ObservePipelineDestruction(Queue& queue, GraphicsPipelineHandle graphics,
                                    ComputePipelineHandle compute)
    {
        const auto observe = [&](auto handle, std::atomic_uint& count)
        {
            count = 0;
            const auto* slot =
                RhiTestAccess::PipelineRegistry<decltype(handle)>(queue).Find(handle);
            const auto& pipeline = static_cast<const d3d12::Pipeline&>(*slot->backend);
            d3d12::ComPtr<ID3DDestructionNotifier> notifier;
            CheckHr(pipeline.state.As(&notifier), "query pipeline destruction notifier");
            UINT cookie{};
            CheckHr(notifier->RegisterDestructionCallback(CountDestruction, &count, &cookie),
                    "observe pipeline destruction");
        };
        destructions[0] = 0;
        destructions[1] = 0;
        if (graphics != GraphicsPipelineHandle{})
        {
            observe(graphics, destructions[0]);
        }
        if (compute != ComputePipelineHandle{})
        {
            observe(compute, destructions[1]);
        }
    }

    std::array<unsigned, 2> NativePipelineDestructions()
    {
        return {destructions[0].load(), destructions[1].load()};
    }

    void ObserveColorAttachmentDestruction(Device& device, TextureHandle target)
    {
        const auto& slot = RhiTestAccess::GetTextureSlot(device, target);
        const auto& texture = static_cast<const d3d12::Texture&>(*slot.backend);
        attachmentDestructions = 0;
        d3d12::ComPtr<ID3DDestructionNotifier> notifier;
        CheckHr(texture.resource->QueryInterface(IID_PPV_ARGS(&notifier)),
                "query color attachment destruction notifier");
        UINT cookie{};
        CheckHr(notifier->RegisterDestructionCallback(CountDestruction, &attachmentDestructions,
                                                      &cookie),
                "observe color attachment destruction");
    }

    unsigned NativeColorAttachmentDestructions()
    {
        return attachmentDestructions.load();
    }

    void ArmDepthViewFailure()
    {
        // The debugger supplies the failure at ID3D12Device::CreateDescriptorHeap.
    }

    AllocationTotals NativeAllocationTotals(Device& device)
    {
        const auto& native =
            static_cast<const d3d12::Device&>(RhiTestAccess::GetDeviceBackend(device));
        D3D12MA::TotalStatistics statistics{};
        native.allocator->CalculateStatistics(&statistics);
        const auto& total = statistics.Total.Stats;
        return {total.AllocationCount, total.AllocationBytes};
    }

    void RecordTestDispatch(Queue& queue)
    {
        static_cast<const d3d12::GraphicsCommands&>(RhiTestAccess::GetCommands(queue))
            .list->Dispatch(1, 1, 1);
    }

    BackendKind GetProbeBackend()
    {
        return BackendKind::D3D12;
    }

    std::unique_ptr<ComputeDispatch> CreateComputeDispatch(OwnedComputePipeline pipeline)
    {
        return std::make_unique<ComputeDispatch>(std::move(pipeline));
    }
}
