#include "TestExitCode.h"

#include "../d3d12/D3D12Device.h"
#include "../d3d12/D3D12Fence.h"
#include "../d3d12/D3D12Resources.h"
#include "../d3d12/D3D12Results.h"
#include "DynamicBufferTests.h"
#include "RhiTestAccess.h"

#include <origo/core/Require.h>
#include <origo/rhi/RhiError.h>
#include <origo/rhi/test/ResultTestSupport.h>

#include <iostream>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <vector>

namespace
{
    namespace rhi = origo::rhi;
    namespace d3d12 = rhi::d3d12;
    using rhi::CompletionStatus;
    using rhi::RhiErrorKind;
    using rhi::detail::RhiTestAccess;

    constexpr uint64_t kShortWaitNs = 2'000'000;
    constexpr uint64_t kWaitNs = 5'000'000'000;

    d3d12::Device& GetNativeDevice(rhi::Device& device)
    {
        return static_cast<d3d12::Device&>(RhiTestAccess::GetDeviceBackend(device));
    }

    void Check(HRESULT result, const char* operation)
    {
        if (FAILED(result))
        {
            rhi::tests::CheckError({operation, "queue test", d3d12::Code(result)});
        }
    }

    struct QueueGate
    {
        explicit QueueGate(rhi::Device& device) : native(GetNativeDevice(device))
        {
            Check(native.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)),
                  "create test gate");
        }

        ~QueueGate()
        {
            // Release queued waits even when a check throws. RHI teardown still owns completion.
            if (released < queued)
            {
                static_cast<void>(fence->Signal(queued));
            }
        }

        void Block()
        {
            Check(native.graphics.queue->Wait(fence.Get(), ++queued), "block graphics queue");
        }

        void Release() { Check(fence->Signal(++released), "release graphics queue"); }

        d3d12::Device& native;
        d3d12::ComPtr<ID3D12Fence> fence;
        uint64_t queued = 0;
        uint64_t released = 0;
    };

    void CheckDynamicBuffers(rhi::Device& device)
    {
        QueueGate gate(device);
        rhi::tests::CheckDynamicBufferSlots(
            device, {[&] { gate.Block(); }, [&] { gate.Release(); },
                     [&](size_t slot, rhi::BufferHandle handle)
                     {
                         const auto& buffer = static_cast<const d3d12::Buffer&>(
                             RhiTestAccess::GetBufferBackend(device, handle));
                         D3D12_HEAP_PROPERTIES properties{};
                         Check(buffer.resource->GetHeapProperties(&properties, nullptr),
                               "get Dynamic buffer heap properties");
                         origo::core::Require(properties.Type == D3D12_HEAP_TYPE_UPLOAD,
                                              "Dynamic buffer did not use a D3D12 UPLOAD heap");
                         std::cout << "Dynamic slot " << slot
                                   << " allocation: D3D12_HEAP_TYPE_UPLOAD\n";
                     }});
    }

    void CheckClassification()
    {
        origo::core::Require(rhi::tests::Take(d3d12::InterpretCompletedValue(7, S_OK)) == 7,
                             "normal fence completion was not returned");
        const auto removed = std::get<rhi::RhiError>(
            d3d12::InterpretCompletedValue(UINT64_MAX, DXGI_ERROR_DEVICE_HUNG));
        origo::core::Require(
            removed.kind == RhiErrorKind::DeviceLost &&
                removed.message.find("0x887A0006") != std::string::npos,
            "the removal sentinel was published or the removal reason was omitted");
        const auto unknown = d3d12::ClassifyFailure("Signal", "queue test", E_FAIL, S_OK, true);
        origo::core::Require(unknown.kind == RhiErrorKind::ExecutionUnknown &&
                                 unknown.backendCode->value == E_FAIL,
                             "failed post-execute signal did not retain the original failure");
        const auto lost =
            d3d12::ClassifyFailure("Signal", "queue test", E_FAIL, DXGI_ERROR_DEVICE_RESET, true);
        origo::core::Require(lost.kind == RhiErrorKind::DeviceLost &&
                                 lost.backendCode->value == E_FAIL,
                             "failed post-execute signal did not recognize removal");
        const auto close = d3d12::ClassifyFailure("Close", "queue test", E_FAIL, S_OK);
        origo::core::Require(close.kind == RhiErrorKind::Backend,
                             "pre-execute failure was marked uncertain");
    }

    // Cancellation resets a pending batch's storage before releasing its recorded resources.
    void CheckStorageReset(rhi::Device& device)
    {
        auto& native = GetNativeDevice(device);
        auto storage = rhi::tests::Take(native.graphics.CreateStorage());
        const rhi::TextureDesc target{2, 2};
        constexpr rhi::AccessScope color{rhi::PipelineStage::ColorAttachmentOutput,
                                         rhi::Access::ColorAttachmentWrite};
        for (int round = 0; round < 2; ++round)
        {
            rhi::tests::Check(storage->Reset());
            rhi::tests::Check(storage->Begin());
            auto texture = rhi::tests::Take(native.CreateTexture(target));
            storage->Barrier(
                *texture,
                {rhi::ImageLayout::Undefined, rhi::ImageLayout::ColorAttachment, {}, color});
            storage->BeginRendering(*texture, target, {.clearColor = {1.0f, 0.0f, 0.0f, 1.0f}});
            if (round == 0)
            {
                storage->EndRendering();
            }
            rhi::tests::Check(storage->Reset());
        }
        rhi::tests::Check(storage->Begin());
        rhi::tests::Check(storage->End());
    }

    rhi::SyncPoint SubmitEmpty(rhi::Queue& queue)
    {
        return rhi::tests::Take(queue.Submit(rhi::tests::Take(queue.Begin())));
    }

    void CheckCancelAfterCloseFailure(rhi::Device& device)
    {
        const auto& messages = GetNativeDevice(device).diagnostics.messages;
        origo::core::Require(messages.Get() != nullptr,
                             "the close failure test requires the Debug Layer");
        auto texture = rhi::tests::Take(device.CreateTexture({2, 2}));
        auto& queue = device.GetGraphicsQueue();

        // The Debug Layer rejects copy access in a render-target layout and makes Close fail.
        constexpr rhi::AccessScope copyRead{rhi::PipelineStage::Copy, rhi::Access::CopyRead};
        constexpr rhi::TextureTransition invalid{
            rhi::ImageLayout::Undefined, rhi::ImageLayout::ColorAttachment, {}, copyRead};
        for (const bool submitBeforeCancel : {false, true})
        {
            auto list = rhi::tests::Take(queue.Begin());
            const auto messageIndex = messages->GetNumStoredMessagesAllowedByRetrievalFilter();
            const auto rejected = list.Barrier(texture.GetHandle(), invalid);
            origo::core::Require(rejected && rejected->kind == RhiErrorKind::InvalidUsage,
                                 "the public RHI accepted an incompatible barrier");
            origo::core::Require(messages->GetNumStoredMessagesAllowedByRetrievalFilter() ==
                                     messageIndex,
                                 "the rejected public barrier reached native recording");
            RhiTestAccess::RecordUncheckedTextureBarrier(device, texture.GetHandle(), invalid);
            if (submitBeforeCancel)
            {
                const auto submit = queue.Submit(std::move(list));
                const auto* failed = std::get_if<rhi::RhiError>(&submit);
                origo::core::Require(failed && failed->kind == RhiErrorKind::Backend &&
                                         failed->operation == "ID3D12GraphicsCommandList::Close",
                                     "the invalid native list did not fail at Close");
            }
            origo::core::Require(!rhi::tests::Take(queue.Cancel(std::move(list))),
                                 "cancelling the invalid list submitted work");

            SIZE_T size = 0;
            Check(messages->GetMessage(messageIndex, nullptr, &size), "size of barrier diagnostic");
            std::vector<std::byte> storage(size);
            auto* message = reinterpret_cast<D3D12_MESSAGE*>(storage.data());
            Check(messages->GetMessage(messageIndex, message, &size), "read barrier diagnostic");
            origo::core::Require(message->ID == D3D12_MESSAGE_ID_INCOMPATIBLE_BARRIER_VALUES &&
                                     message->Severity == D3D12_MESSAGE_SEVERITY_ERROR,
                                 "the Debug Layer did not reject the incompatible barrier");
        }

        const auto point = SubmitEmpty(queue);
        origo::core::Require(point.GetValue() == 1,
                             "cancelling the invalid list consumed a reservation");
        origo::core::Require(rhi::tests::Take(queue.Wait(point, kWaitNs)) ==
                                 CompletionStatus::Completed,
                             "the first batch after cancellation did not complete");
    }

    void CheckWaits(rhi::Device& device)
    {
        auto& queue = device.GetGraphicsQueue();
        const rhi::TextureDesc target{2, 2};
        const auto footprint = rhi::tests::Take(device.GetCopyFootprint(target));
        auto texture = rhi::tests::Take(device.CreateTexture(target));
        auto buffer = rhi::tests::Take(device.CreateReadbackBuffer(footprint.sizeBytes));
        QueueGate gate(device);
        gate.Block();
        const auto first = SubmitEmpty(queue);
        gate.Block();
        auto list = rhi::tests::Take(queue.Begin());
        constexpr rhi::AccessScope color{rhi::PipelineStage::ColorAttachmentOutput,
                                         rhi::Access::ColorAttachmentWrite};
        constexpr rhi::AccessScope copyRead{rhi::PipelineStage::Copy, rhi::Access::CopyRead};
        constexpr rhi::AccessScope copyWrite{rhi::PipelineStage::Copy, rhi::Access::CopyWrite};
        constexpr rhi::AccessScope hostRead{rhi::PipelineStage::Host, rhi::Access::HostRead};
        rhi::tests::Check(list.Barrier(
            texture.GetHandle(),
            {rhi::ImageLayout::Undefined, rhi::ImageLayout::ColorAttachment, {}, color}));
        rhi::tests::Check(list.BeginRendering(texture.GetHandle(), {1.0f, 0.0f, 0.0f, 1.0f}));
        rhi::tests::Check(list.EndRendering());
        rhi::tests::Check(
            list.Barrier(texture.GetHandle(), {rhi::ImageLayout::ColorAttachment,
                                               rhi::ImageLayout::CopySource, color, copyRead}));
        const auto record = rhi::tests::Take(list.CopyTextureToBuffer(
            texture.GetHandle(), buffer.GetHandle(), {0, footprint.rowPitchBytes}));
        rhi::tests::Check(list.Barrier(buffer.GetHandle(), copyWrite, hostRead));
        texture.Reset();
        const auto second = rhi::tests::Take(queue.Submit(std::move(list)));
        origo::core::Require(first.GetValue() + 1 == second.GetValue(),
                             "graphics fence did not advance");
        origo::core::Require(rhi::tests::Take(queue.Wait(first, 0)) == CompletionStatus::Timeout,
                             "zero timeout did not report pending work");
        origo::core::Require(rhi::tests::Take(queue.Wait(first, kShortWaitNs)) ==
                                 CompletionStatus::Timeout,
                             "first gated point did not time out");
        origo::core::Require(rhi::tests::Take(queue.Wait(second, kShortWaitNs)) ==
                                 CompletionStatus::Timeout,
                             "second gated point did not time out");
        gate.Release();
        origo::core::Require(rhi::tests::Take(queue.Wait(first, kWaitNs)) ==
                                 CompletionStatus::Completed,
                             "retry could not confirm the original point");
        const auto unready = device.MapReadback(buffer.GetHandle(), record);
        origo::core::Require(std::get<rhi::RhiError>(unready).kind == RhiErrorKind::InvalidUsage,
                             "the earlier completion allowed a pending copy to be mapped");
        origo::core::Require(rhi::tests::Take(queue.Wait(second, kShortWaitNs)) ==
                                 CompletionStatus::Timeout,
                             "notification for the earlier point completed the wrong point");
        gate.Release();
        origo::core::Require(rhi::tests::Take(queue.Wait(second, kWaitNs)) ==
                                 CompletionStatus::Completed,
                             "second gated point did not complete");
        origo::core::Require(
            rhi::tests::Take(device.MapReadback(buffer.GetHandle(), record)).GetBytes().size() ==
                footprint.sizeBytes,
            "the completed copy did not map the recorded range");
        // The gate fence must outlive the native waits queued on it.
    }

#if ORIGO_DEVELOPMENT_BUILD
    void CheckRemoval(rhi::Device& device, rhi::Device& other)
    {
        auto& queue = device.GetGraphicsQueue();
        auto& otherQueue = other.GetGraphicsQueue();
        {
            QueueGate gate(device);
            gate.Block();
            const auto pending = SubmitEmpty(queue);
            origo::core::Require(std::get<rhi::RhiError>(otherQueue.Wait(pending, 0)).kind ==
                                     RhiErrorKind::InvalidUsage,
                                 "another device accepted the gated queue's point");
            GetNativeDevice(device).device->RemoveDevice();
            const auto removed = std::get<rhi::RhiError>(queue.Wait(pending, kWaitNs));
            origo::core::Require(removed.kind == RhiErrorKind::DeviceLost &&
                                     removed.operation == "ID3D12Fence::GetCompletedValue",
                                 "real device removal was not reported by the fence");
            const auto latched = std::get<rhi::RhiError>(queue.Begin());
            origo::core::Require(latched.kind == RhiErrorKind::DeviceLost &&
                                     latched.operation == removed.operation &&
                                     latched.message == removed.message,
                                 "the first device fault was not latched");
            const auto healthy = SubmitEmpty(otherQueue);
            origo::core::Require(rhi::tests::Take(otherQueue.Wait(healthy, kWaitNs)) ==
                                     CompletionStatus::Completed,
                                 "device removal affected another device on the same adapter");
        }
        const auto shutdown = std::move(device).Shutdown();
        origo::core::Require(shutdown && shutdown->kind == RhiErrorKind::DeviceLost &&
                                 shutdown->message.find("last confirmed timeline 0") !=
                                     std::string::npos,
                             "the removal sentinel advanced shared completion");
    }
#endif
}

int main(int argc, char** argv)
{
    try
    {
        origo::core::Require(argc == 2 || (argc == 4 && std::string_view(argv[2]) == "--adapter"),
                             "Usage: origo-rhi-d3d12-queue-tests TEST [--adapter ID]");
        const std::string_view mode = argv[1];
        std::optional<rhi::AdapterRequest> requested;
        if (argc == 4)
        {
            requested = rhi::ParseAdapterRequest(argv[3]);
            origo::core::Require(requested.has_value(), "Expected an adapter UUID or LUID");
        }
        if (mode == "classification")
        {
            CheckClassification();
            return 0;
        }
        // Keep the native error code intact in the MSVC Debug build.
        auto instanceResult = rhi::Instance::Create({.backend = rhi::BackendKind::D3D12});
        auto instance = rhi::tests::Take(std::move(instanceResult));
        size_t tested = 0;
        const auto selection =
            rhi::SelectAdapters(rhi::tests::Take(instance.EnumerateAdapters()), requested);
        for (const size_t index : selection.attempts)
        {
            const auto& candidate = selection.candidates[index];
            std::cout << "Adapter: " << candidate.adapter.name << '\n';
            auto device = rhi::tests::Take(instance.CreateDevice(candidate.id));
            if (mode == "waits" || mode == "storage" || mode == "cancel-close-error" ||
                mode == "dynamic")
            {
                if (mode == "waits")
                {
                    CheckWaits(device);
                }
                else if (mode == "storage")
                {
                    CheckStorageReset(device);
                }
                else if (mode == "dynamic")
                {
                    CheckDynamicBuffers(device);
                }
                else
                {
                    CheckCancelAfterCloseFailure(device);
                }
                if (const auto error = std::move(device).Shutdown())
                {
                    rhi::tests::CheckError(*error);
                }
            }
#if ORIGO_DEVELOPMENT_BUILD
            else if (mode == "removal")
            {
                auto other = rhi::tests::Take(instance.CreateDevice(candidate.id));
                CheckRemoval(device, other);
                if (const auto error = std::move(other).Shutdown())
                {
                    rhi::tests::CheckError(*error);
                }
            }
#endif
            else
            {
                throw std::runtime_error("unknown queue test");
            }
            std::cout << mode << ": passed\n";
            ++tested;
        }
        return tested ? 0 : static_cast<int>(origo::rhi::tests::ExitCode::NoAdapter);
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
