#pragma once

#include <origo/rhi/Device.h>
#include <origo/rhi/Swapchain.h>

#include <functional>
#include <string>
#include <vector>

namespace origo::rhi::test
{
    struct RecordedDescriptor
    {
        DescriptorKind kind;
        uint32_t index;
        uint64_t resource;
        BufferRange range;
        uint32_t strideBytes;
    };

    struct RecordedDispatch
    {
        std::array<uint32_t, 3> groups;
        std::array<uint32_t, 3> threadGroupSize;
        std::string entryPoint;
        std::vector<std::byte> bytecode;
        std::vector<std::byte> push;
        std::vector<std::byte> constants;
        std::vector<RecordedDescriptor> descriptors;
    };

    struct ObservationCounts
    {
        size_t queries, waits, maps, submissions;
        size_t pageCreations, timestampReads;
        size_t livePages, liveBuffers, liveTextures, liveDescriptors, liveCommandStorage;
        bool operator==(const ObservationCounts&) const = default;
    };

    // Keeps the scripted backend alive while the public device and its children are in use.
    class TestDevice
    {
    public:
        explicit TestDevice(std::optional<BindlessDesc> bindless = {}, bool presentation = false,
                            uint64_t maxStorageRangeBytes = 64 * 1024,
                            std::optional<MeshShaderLimits> meshShader = {});
        ~TestDevice();

        [[nodiscard]] Device& GetDevice();
        [[nodiscard]] Swapchain MakeSwapchain(Extent2D extent);
        void LimitBufferSize(uint64_t bytes);
        void LimitDispatchGroups(std::array<uint32_t, 3> groups);
        [[nodiscard]] size_t GetBufferCreationAttempts() const;
        void FailNextBufferCreation(size_t skip = 0, RhiErrorKind kind = RhiErrorKind::Backend);
        void RejectNextSubmit();
        void RejectSubmitAfter(size_t precedingAttempts);
        void RejectNextPresent();
        void FailNextPresent();
        void FailNextAcquire();
        void SkipNextAcquire(AcquireStatus status);
        void MakeNextAcquireSuboptimal();
        void MakeNextPresentSuboptimal();
        void InvalidateNextPresent();
        [[nodiscard]] std::vector<AdapterCandidate>
        QueryWindowAdapters(BindlessDesc limits, std::optional<BindlessDesc> request);
        [[nodiscard]] size_t GetPresentAttempts() const;
        void FailNextPipeline();
        [[nodiscard]] const std::vector<DrawArguments>& GetRecordedDraws() const;
        [[nodiscard]] std::span<const DrawMeshIndirectArguments> GetRecordedMeshDraws() const;
        void FailNextBegin(size_t skip = 0);
        void FailNextEnd();
        void FailNextTimestampRead();
        void FailNextTimestampWrite(size_t skip = 0);
        void SetTimestampProbe(std::function<void()> probe);
        void SetTimestampValidBits(uint32_t bits);
        void SetAfterSubmit(void (*callback)());
        [[nodiscard]] std::string GetCommandTrace() const;
        [[nodiscard]] ObservationCounts GetObservationCounts() const;
        void FailNextReset(RhiErrorKind kind = RhiErrorKind::Backend);
        void FailNextSubmit(RhiErrorKind fault);
        void FailNextWrite(RhiErrorKind fault);
        void FailNextQuery(RhiErrorKind fault);
        void FailReadback(uint64_t resource, RhiErrorKind fault, void (*diagnostic)() = nullptr);
        [[nodiscard]] std::span<const uint64_t> GetReadbackIds() const;
        void SetReadbackBytes(uint64_t resource, std::span<const std::byte> bytes);
        void SetNextReadbackBytes(std::span<const std::byte> bytes);
        void Complete(SyncPoint point);
        [[nodiscard]] uint64_t GetLastSubmittedValue() const;
        [[nodiscard]] size_t GetSubmitAttempts() const;
        [[nodiscard]] size_t GetRecordedBarrierCount() const;
        [[nodiscard]] size_t GetDispatchAttempts() const;
        [[nodiscard]] uint64_t GetRecordedBufferCopyBytes() const;
        [[nodiscard]] RecordedDispatch GetRecordedDispatch(size_t index) const;
        [[nodiscard]] size_t GetBeginAttempts() const;
        [[nodiscard]] size_t GetWriteAttempts() const;
        [[nodiscard]] size_t GetWaitAttempts() const;
        [[nodiscard]] size_t GetMapAttempts() const;
        [[nodiscard]] bool RetainsNativeDevice() const;
        [[nodiscard]] std::span<const std::byte> GetRecordedConstantBytes(size_t command) const;
        [[nodiscard]] std::vector<std::vector<uint32_t>> GetRecordedDescriptorIndices() const;
        [[nodiscard]] bool HasBackendViolations() const;

    private:
        struct Impl;
        std::unique_ptr<Impl> m_Impl;
    };
}
