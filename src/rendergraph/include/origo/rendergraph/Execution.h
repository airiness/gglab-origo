#pragma once

#include <origo/rendergraph/Synchronization.h>
#include <origo/rendergraph/TransientPool.h>
#include <origo/rhi/Queue.h>

#include <functional>

namespace origo::rhi
{
    class Device;
}

namespace origo::rendergraph
{
    // The host keeps the state object and physical owner alive until the batch settles.
    class ImportedResource
    {
    public:
        using Handle = std::variant<rhi::TextureHandle, rhi::BufferHandle>;

        explicit ImportedResource(Handle handle, ImportSnapshot state = {},
                                  std::optional<rhi::SyncPoint> lastUse = {});
        ImportedResource(const ImportedResource&) = delete;
        ImportedResource& operator=(const ImportedResource&) = delete;
        [[nodiscard]] const ImportSnapshot& GetSnapshot() const { return m_Snapshot; }
        [[nodiscard]] std::optional<rhi::SyncPoint> GetLastUse() const { return m_LastUse; }
        [[nodiscard]] std::optional<rhi::RhiError>
        WriteBuffer(rhi::Device& device, uint64_t offsetBytes, std::span<const std::byte> bytes);

    private:
        friend class detail::Recorder;
        friend class ExecutionBatch;
        Handle m_Handle;
        ImportSnapshot m_Snapshot;
        std::optional<rhi::SyncPoint> m_LastUse;
    };

    struct ImportBinding
    {
        ResourceIndex resource;
        std::reference_wrapper<ImportedResource> state;
    };

    struct ViewBinding
    {
        AccessToken access;
        rhi::DescriptorKind kind;
        uint32_t pushOffsetBytes;
        BufferRange bytes{};
        uint32_t strideBytes = 0;
    };

    struct ConstantBinding
    {
        AccessToken access;
        BufferRange bytes;
    };

    struct SamplerBinding
    {
        rhi::SamplerHandle sampler;
        uint32_t pushOffsetBytes;
    };

    // Recording resolves each view, patches its index in the copied push bytes, and registers
    // the corresponding descriptor for the same command.
    struct ShaderBindings
    {
        std::optional<ConstantBinding> constants;
        std::span<const std::byte> push;
        std::span<const ViewBinding> views;
        std::span<const SamplerBinding> samplers;
    };

    class GraphicsContext
    {
    public:
        GraphicsContext(const GraphicsContext&) = delete;
        GraphicsContext& operator=(const GraphicsContext&) = delete;
        [[nodiscard]] std::optional<rhi::RhiError> Draw(AccessToken color,
                                                        rhi::GraphicsPipelineHandle pipeline,
                                                        const rhi::DrawArguments& arguments,
                                                        const ShaderBindings& bindings = {});

    private:
        friend class detail::Recorder;
        explicit GraphicsContext(detail::Recorder& recorder) : m_Recorder(recorder) {}
        detail::Recorder& m_Recorder;
    };

    class ComputeContext
    {
    public:
        ComputeContext(const ComputeContext&) = delete;
        ComputeContext& operator=(const ComputeContext&) = delete;
        [[nodiscard]] std::optional<rhi::RhiError> Dispatch(rhi::ComputePipelineHandle pipeline,
                                                            std::array<uint32_t, 3> groups,
                                                            const ShaderBindings& bindings = {});

    private:
        friend class detail::Recorder;
        explicit ComputeContext(detail::Recorder& recorder) : m_Recorder(recorder) {}
        detail::Recorder& m_Recorder;
    };

    class CopyContext
    {
    public:
        CopyContext(const CopyContext&) = delete;
        CopyContext& operator=(const CopyContext&) = delete;
        [[nodiscard]] std::optional<rhi::RhiError>
        CopyBuffer(AccessToken source, AccessToken destination, rhi::BufferCopyRegion region);
        [[nodiscard]] std::optional<rhi::RhiError>
        CopyBufferToTexture(AccessToken source, AccessToken destination,
                            rhi::BufferImageLayout layout);
        [[nodiscard]] std::optional<rhi::RhiError>
        CopyTextureToReadback(AccessToken source, AccessToken destination,
                              rhi::BufferImageLayout layout);

    private:
        friend class detail::Recorder;
        explicit CopyContext(detail::Recorder& recorder) : m_Recorder(recorder) {}
        detail::Recorder& m_Recorder;
    };

    using GraphicsCallback = std::function<void(GraphicsContext&)>;
    using ComputeCallback = std::function<void(ComputeContext&)>;
    using CopyCallback = std::function<void(CopyContext&)>;
    struct PassCallback
    {
        PassHandle pass;
        std::variant<GraphicsCallback, ComputeCallback, CopyCallback> record;
    };

    struct RecordedReadback
    {
        ResourceIndex resource;
        rhi::BufferHandle buffer;
        rhi::ReadbackRecord record;
    };

    struct SubmittedGraph
    {
        rhi::SyncPoint point;
        std::vector<RecordedReadback> readbacks;
    };

    struct SubmitNotEnqueued
    {
        rhi::RhiError error;
    };

    class ExecutionBatch
    {
    public:
        ExecutionBatch(ExecutionBatch&& other) noexcept;
        ExecutionBatch& operator=(ExecutionBatch&&) = delete;
        ~ExecutionBatch();

        [[nodiscard]] const std::optional<rhi::RhiError>& GetRecordingError() const
        {
            return m_Error;
        }
        [[nodiscard]] const SynchronizationPlan& GetSynchronization() const { return m_Sync; }
        [[nodiscard]] std::span<const TransientAllocation> GetTransientAllocations() const
        {
            return m_Allocations;
        }
        [[nodiscard]] std::variant<SubmittedGraph, SubmitNotEnqueued, rhi::RhiError> Submit();
        [[nodiscard]] std::optional<rhi::RhiError> Cancel();

    private:
        friend class detail::Recorder;
        struct StateUpdate
        {
            ImportedResource* resource;
            ImportSnapshot snapshot;
        };

        struct Lease
        {
            ResourceIndex resource;
            TransientPool::Entry* entry;
            std::vector<FinalAccess> final;
        };

        void SettlePool(std::optional<rhi::SyncPoint> point, bool faulted) noexcept;

        ExecutionBatch(rhi::Queue& queue, rhi::CommandList list, SynchronizationPlan sync);
        rhi::Queue* m_Queue;
        std::optional<rhi::CommandList> m_List;
        SynchronizationPlan m_Sync;
        std::vector<StateUpdate> m_Updates;
        std::vector<RecordedReadback> m_Readbacks;
        TransientPool* m_Pool = nullptr;
        std::vector<Lease> m_Leases;
        std::vector<TransientAllocation> m_Allocations;
        std::optional<rhi::RhiError> m_Error;
        bool m_CancelOnly = false;
    };

    // Preflight failures return an error. Once a list is acquired, failures return a cancel-only batch.
    [[nodiscard]] std::variant<ExecutionBatch, rhi::RhiError>
    RecordOffscreen(const Graph& graph, const ExecutionPlan& plan, rhi::Device& device,
                    std::span<const ImportBinding> imports, std::span<const PassCallback> callbacks,
                    TransientPool* pool = nullptr);
}
