#pragma once

#include "../Backend.h"
#include "D3D12Diagnostics.h"

namespace origo::rhi::d3d12
{
    constexpr HRESULT kCompletionTimeout = HRESULT_FROM_WIN32(WAIT_TIMEOUT);

    [[nodiscard]] RhiError ClassifyFailure(const char* operation, std::string context,
                                           HRESULT result, HRESULT removalReason,
                                           bool executionMayHaveStarted = false);
    [[nodiscard]] std::variant<uint64_t, RhiError> InterpretCompletedValue(uint64_t value,
                                                                           HRESULT removalReason);

    struct Device;
    struct Instance;

    [[nodiscard]] std::variant<CompletionStatus, RhiError>
    WaitForFence(Device& owner, ID3D12Fence& fence, HANDLE event, uint64_t value,
                 uint64_t timeoutNs, const char* context);

    struct GraphicsQueue final : detail::QueueBackend
    {
        explicit GraphicsQueue(Device& owner) : owner(owner) {}
        ~GraphicsQueue() override;

        uint64_t MaxSignalValue() const override { return UINT64_MAX - 1; }
        std::variant<std::unique_ptr<detail::CommandStorage>, RhiError> CreateStorage() override;
        std::variant<uint64_t, RhiError> Query() override;
        std::variant<CompletionStatus, RhiError>
        Wait(uint64_t value, uint64_t timeoutNs, detail::WaitKind, const char* context) override;
        RhiError DescribeTimeout(const char* context) const override;
        std::variant<std::monostate, detail::NativeNotEnqueued, RhiError>
        Submit(detail::CommandStorage& storage, uint64_t value, const detail::SubmissionSync* sync,
               const char* context) override;

        Device& owner;
        ComPtr<ID3D12CommandQueue> queue;
        ComPtr<ID3D12Fence> fence;
        HANDLE event = nullptr;
    };

    struct Device final : detail::DeviceBackend
    {
        explicit Device(Instance& instance) : instance(instance) {}
        ~Device() override;

        detail::QueueBackend& Graphics() override { return graphics; }
        Extent2D MaxColorExtent() const override;
        uint64_t MaxBufferSize() const override;
        uint32_t CopyRowAlignment() const override { return D3D12_TEXTURE_DATA_PITCH_ALIGNMENT; }
        uint32_t CopyOffsetAlignment() const override
        {
            return D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT;
        }
        uint32_t MaxCopyRowPitch() const override { return UINT32_MAX; }
        std::variant<std::unique_ptr<detail::TextureBackend>, RhiError>
        CreateTexture(const TextureDesc& desc) override;
        std::variant<std::unique_ptr<detail::BufferBackend>, RhiError>
        CreateReadbackBuffer(uint64_t size) override;
        std::variant<std::unique_ptr<detail::SwapchainBackend>, RhiError>
        CreateSwapchain(detail::SurfaceBackend&, const SwapchainDesc&) override;
        void RetainNativeUntilExit() override { retainNative = true; }
        void DisableSimulation() override {}
        [[nodiscard]] RhiError Error(const char* operation, const char* context, HRESULT result,
                                     bool executionMayHaveStarted = false) const;

        Instance& instance;
        ComPtr<ID3D12Device10> device;
        bool retainNative = false;
        DeviceDiagnostics diagnostics{"device"};
        GraphicsQueue graphics{*this};
    };

    // Native recording payload. The allocation and descriptor live in the owning texture or
    // swapchain generation.
    struct Texture : detail::TextureBackend
    {
        ID3D12Resource* resource = nullptr;
        D3D12_CPU_DESCRIPTOR_HANDLE rtv{};
        D3D12_SUBRESOURCE_FOOTPRINT footprint{};
    };

    struct Buffer final : detail::BufferBackend
    {
        explicit Buffer(Device& owner) : owner(owner) {}
        ~Buffer() override;

        std::variant<std::span<const std::byte>, RhiError> Map(uint64_t offset,
                                                               size_t size) override;
        void Unmap() override;

        Device& owner;
        ComPtr<ID3D12Resource> resource;
    };

    struct GraphicsCommands final : detail::CommandStorage
    {
        explicit GraphicsCommands(Device& owner) : owner(owner) {}
        ~GraphicsCommands() override;

        std::optional<RhiError> Reset() override;
        std::optional<RhiError> Begin() override;
        std::optional<RhiError> End() override;
        void Barrier(detail::TextureBackend& texture, const TextureTransition& transition) override;
        void Barrier(detail::BufferBackend& buffer, AccessScope source,
                     AccessScope destination) override;
        void BeginClear(detail::TextureBackend& texture, const TextureDesc& desc,
                        const std::array<float, 4>& color) override;
        void EndClear() override {}
        void Copy(detail::TextureBackend& texture, const TextureDesc& desc,
                  detail::BufferBackend& buffer, BufferImageLayout layout) override;

        Device& owner;
        ComPtr<ID3D12CommandAllocator> allocator;
        ComPtr<ID3D12GraphicsCommandList7> list;
        bool open = false;
    };
}
