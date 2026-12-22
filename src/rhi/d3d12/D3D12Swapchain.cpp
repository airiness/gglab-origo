#include "D3D12Device.h"
#include "D3D12Fence.h"
#include "D3D12Instance.h"
#include "D3D12Resources.h"
#include "D3D12Results.h"

#include <chrono>
#include <cstdio>
#include <utility>

namespace origo::rhi::d3d12
{
    namespace
    {
        constexpr UINT kBufferCount = 2;
        constexpr DXGI_FORMAT kFormat = DXGI_FORMAT_R8G8B8A8_UNORM;

        bool FitsBackBuffer(Extent2D extent)
        {
            return extent.width <= D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION &&
                   extent.height <= D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION;
        }

        struct BackBuffer
        {
            ComPtr<ID3D12Resource> resource;
            D3D12_CPU_DESCRIPTOR_HANDLE rtv{};
            uint64_t lastSubmission = 0;
        };

        struct WindowSwapchain final : detail::SwapchainBackend
        {
            explicit WindowSwapchain(Device& owner) : owner(owner) {}
            ~WindowSwapchain() override;

            SwapchainInfo GetInfo() const override { return info; }
            std::unique_ptr<detail::TextureBackend> BorrowImage(uint32_t index) override;
            std::variant<detail::AcquiredIndex, AcquireStatus, RhiError>
            Acquire(uint64_t timeoutNs, detail::QueueProgress& progress) override;
            std::variant<const detail::SubmissionSync*, RhiError> PrepareSubmit(uint32_t) override
            {
                return nullptr;
            }
            void Submitted(uint32_t index, uint64_t value) override
            {
                buffers[index].lastSubmission = value;
            }
            detail::RecordReturnCommands GetReturnRecorder() const override { return nullptr; }
            std::variant<PresentStatus, detail::NativeNotEnqueued, detail::NativePresentError,
                         RhiError>
            Present(uint32_t index, detail::QueueProgress& progress) override;
            std::variant<RebuildStatus, RhiError> Rebuild(Extent2D extent,
                                                          detail::QueueProgress& progress) override;
            std::optional<RhiError> DrainPresentation(detail::QueueProgress& progress) override;

            [[nodiscard]] std::optional<RhiError> LoadBuffers(Extent2D extent);
            [[nodiscard]] std::optional<RhiError> DrainQueue(detail::QueueProgress& progress,
                                                             const char* context);
            void ReleaseBuffers(const char* reason = nullptr);

            Device& owner;
            ComPtr<IDXGISwapChain3> swapchain;
            ComPtr<ID3D12Fence> tail;
            HANDLE tailEvent = nullptr;
            uint64_t tailValue = 0;
            std::array<BackBuffer, kBufferCount> buffers;
            ComPtr<ID3D12DescriptorHeap> views;
            SwapchainInfo info{{}, kBufferCount, TextureFormat::Rgba8Unorm, PresentMode::Fifo, 0};
            std::optional<RhiError> failure;
        };

        WindowSwapchain::~WindowSwapchain()
        {
            if (owner.retainNative)
            {
                for (auto& buffer : buffers)
                {
                    static_cast<void>(buffer.resource.Detach());
                }
                static_cast<void>(views.Detach());
                static_cast<void>(swapchain.Detach());
                static_cast<void>(tail.Detach());
                std::fputs("Retained D3D12 swapchain until process exit\n", stderr);
                return;
            }
            ReleaseBuffers();
            swapchain.Reset();
            tail.Reset();
            if (tailEvent)
            {
                CloseHandle(tailEvent);
            }
        }

        std::optional<RhiError> WindowSwapchain::LoadBuffers(Extent2D extent)
        {
            std::array<BackBuffer, kBufferCount> fresh;
            ComPtr<ID3D12DescriptorHeap> heap;
            const D3D12_DESCRIPTOR_HEAP_DESC desc{.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV,
                                                  .NumDescriptors = kBufferCount};
            auto result = owner.device->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&heap));
            if (FAILED(result))
            {
                return owner.Error("ID3D12Device::CreateDescriptorHeap", "swapchain RTVs", result);
            }
            auto view = heap->GetCPUDescriptorHandleForHeapStart();
            const UINT stride =
                owner.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
            for (UINT index = 0; index < kBufferCount; ++index)
            {
                auto& buffer = fresh[index];
                result = swapchain->GetBuffer(index, IID_PPV_ARGS(&buffer.resource));
                if (FAILED(result))
                {
                    return owner.Error("IDXGISwapChain::GetBuffer", "swapchain back buffer",
                                       result);
                }
                owner.device->CreateRenderTargetView(buffer.resource.Get(), nullptr, view);
                buffer.rtv = view;
                view.ptr += stride;
            }
            buffers = std::move(fresh);
            views = std::move(heap);
            info.extent = extent;
            ++info.generation;
            return {};
        }

        void WindowSwapchain::ReleaseBuffers(const char* reason)
        {
            const bool hadBuffers = views.Get() != nullptr;
            if (hadBuffers)
            {
                ReleaseImageBorrows(info.generation);
            }
            views.Reset();
            for (auto& buffer : buffers)
            {
                buffer.resource.Reset();
            }
            if (hadBuffers && reason)
            {
                std::printf("Released swapchain generation %llu: %s\n", info.generation, reason);
                std::fflush(stdout);
            }
        }

        std::unique_ptr<detail::TextureBackend> WindowSwapchain::BorrowImage(uint32_t index)
        {
            auto texture = std::make_unique<Texture>();
            texture->resource = buffers[index].resource.Get();
            texture->rtv = buffers[index].rtv;
            return texture;
        }

        std::variant<detail::AcquiredIndex, AcquireStatus, RhiError>
        WindowSwapchain::Acquire(uint64_t timeoutNs, detail::QueueProgress& progress)
        {
            if (failure)
            {
                return *failure;
            }
            const auto start = std::chrono::steady_clock::now();
            const UINT index = swapchain->GetCurrentBackBufferIndex();
            const auto elapsed =
                static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                          std::chrono::steady_clock::now() - start)
                                          .count());
            const auto remaining = elapsed < timeoutNs ? timeoutNs - elapsed : 0;
            auto waited = progress.Wait(buffers[index].lastSubmission, remaining);
            if (auto* error = std::get_if<RhiError>(&waited))
            {
                return std::move(*error);
            }
            if (std::get<CompletionStatus>(waited) != CompletionStatus::Completed)
            {
                return timeoutNs ? AcquireStatus::Timeout : AcquireStatus::NotReady;
            }
            return detail::AcquiredIndex{index, false};
        }

        std::variant<PresentStatus, detail::NativeNotEnqueued, detail::NativePresentError, RhiError>
        WindowSwapchain::Present(uint32_t, detail::QueueProgress&)
        {
            const auto result = swapchain->Present(1, 0);
            if (FAILED(result))
            {
                failure = owner.Error("IDXGISwapChain::Present", "DXGI FIFO present", result);
                // DXGI does not lend an acquire semaphore or require a return submission.
                return detail::NativePresentError{*failure, true};
            }
            if (result != S_OK)
            {
                std::fprintf(stderr, "DXGI Present status: %s\n", Code(result).text.c_str());
            }
            return PresentStatus::Presented;
        }

        std::optional<RhiError> WindowSwapchain::DrainQueue(detail::QueueProgress& progress,
                                                            const char* context)
        {
            constexpr const char* signal = "ID3D12CommandQueue::Signal";
            if (tailValue == UINT64_MAX - 1)
            {
                return RhiError{signal, "swapchain tail fence is exhausted", {}};
            }
            // Signal after the queued Presents, independently of the public graphics timeline.
            const auto result = owner.graphics.queue->Signal(tail.Get(), tailValue + 1);
            if (FAILED(result))
            {
                return owner.Error(signal, context, result);
            }
            ++tailValue;
            auto waited = WaitForFence(owner, *tail.Get(), tailEvent, tailValue,
                                       detail::kGraphicsWaitTimeoutNs, context);
            if (auto* error = std::get_if<RhiError>(&waited))
            {
                return std::move(*error);
            }
            if (std::get<CompletionStatus>(waited) != CompletionStatus::Completed)
            {
                return RhiError{"WaitForSingleObject", context, Code(kCompletionTimeout)};
            }
            if (auto error = progress.Poll())
            {
                return error;
            }
            progress.ReleaseCompletedStorage();
            return {};
        }

        std::optional<RhiError> WindowSwapchain::DrainPresentation(detail::QueueProgress& progress)
        {
            if (auto error = DrainQueue(progress, "swapchain shutdown: DXGI queue tail"))
            {
                return error;
            }
            ReleaseBuffers("shutdown");
            return {};
        }

        std::variant<RebuildStatus, RhiError>
        WindowSwapchain::Rebuild(Extent2D extent, detail::QueueProgress& progress)
        {
            if (failure)
            {
                return *failure;
            }
            if (!extent.width || !extent.height)
            {
                return RebuildStatus::Deferred;
            }
            if (!FitsBackBuffer(extent))
            {
                return detail::UsageError("rebuild swapchain",
                                          "extent exceeds the back buffer limit");
            }
            if (auto error = DrainQueue(progress, "swapchain rebuild: DXGI queue tail"))
            {
                return std::move(*error);
            }
            ReleaseBuffers("DXGI queue tail");
            const auto result =
                swapchain->ResizeBuffers(kBufferCount, extent.width, extent.height, kFormat, 0);
            if (FAILED(result))
            {
                failure = owner.Error("IDXGISwapChain::ResizeBuffers", "DXGI swapchain", result);
                return *failure;
            }
            if (auto error = LoadBuffers(extent))
            {
                failure = std::move(*error);
                return *failure;
            }
            return RebuildStatus::Rebuilt;
        }
    }

    std::variant<std::unique_ptr<detail::SwapchainBackend>, RhiError>
    Device::CreateSwapchain(detail::SurfaceBackend& surface, const SwapchainDesc& desc)
    {
        constexpr const char* operation = "create swapchain";
        switch (desc.presentMode)
        {
        case PresentMode::Fifo:
            break;
        case PresentMode::Mailbox:
            return detail::UsageError(operation, "DXGI swapchains support FIFO only");
        case PresentMode::Immediate:
            return RhiError{operation, "the D3D12 backend does not implement IMMEDIATE"};
        default:
            return detail::UsageError(operation, "unknown present mode");
        }
        if (!desc.extent.width || !desc.extent.height || !FitsBackBuffer(desc.extent))
        {
            return detail::UsageError(operation, "unsupported swapchain extent");
        }

        auto state = std::make_unique<WindowSwapchain>(*this);
        const HWND window = static_cast<const Surface&>(surface).window;
        const DXGI_SWAP_CHAIN_DESC1 native{.Width = desc.extent.width,
                                           .Height = desc.extent.height,
                                           .Format = kFormat,
                                           .SampleDesc = {1, 0},
                                           .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT,
                                           .BufferCount = kBufferCount,
                                           .Scaling = DXGI_SCALING_STRETCH,
                                           .SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD,
                                           .AlphaMode = DXGI_ALPHA_MODE_IGNORE};
        ComPtr<IDXGISwapChain1> created;
        auto result = instance.factory->CreateSwapChainForHwnd(graphics.queue.Get(), window,
                                                               &native, nullptr, nullptr, &created);
        if (FAILED(result))
        {
            return Error("IDXGIFactory2::CreateSwapChainForHwnd", "DXGI FIFO swapchain", result);
        }
        result = created.As(&state->swapchain);
        if (FAILED(result))
        {
            return Error("IDXGISwapChain3", "DXGI back-buffer indexing", result);
        }
        result = instance.factory->MakeWindowAssociation(window, DXGI_MWA_NO_ALT_ENTER);
        if (FAILED(result))
        {
            return Error("IDXGIFactory::MakeWindowAssociation", "disable fullscreen toggle",
                         result);
        }
        result = device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&state->tail));
        if (FAILED(result))
        {
            return Error("ID3D12Device::CreateFence", "swapchain queue tail", result);
        }
        state->tailEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!state->tailEvent)
        {
            return Error("CreateEventW", "swapchain queue tail",
                         HRESULT_FROM_WIN32(GetLastError()));
        }
        if (auto error = state->LoadBuffers(desc.extent))
        {
            return std::move(*error);
        }
        return state;
    }
}
