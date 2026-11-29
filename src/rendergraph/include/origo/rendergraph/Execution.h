#pragma once

#include <origo/rendergraph/Synchronization.h>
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

    class GraphicsContext
    {
    public:
        GraphicsContext(const GraphicsContext&) = delete;
        GraphicsContext& operator=(const GraphicsContext&) = delete;
        [[nodiscard]] std::optional<rhi::RhiError> Draw(AccessToken color,
                                                        rhi::GraphicsPipelineHandle pipeline,
                                                        const rhi::DrawArguments& arguments);

    private:
        friend class detail::Recorder;
        explicit GraphicsContext(detail::Recorder& recorder) : m_Recorder(recorder) {}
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
        CopyTextureToReadback(AccessToken source, AccessToken destination,
                              rhi::BufferImageLayout layout);

    private:
        friend class detail::Recorder;
        explicit CopyContext(detail::Recorder& recorder) : m_Recorder(recorder) {}
        detail::Recorder& m_Recorder;
    };

    using GraphicsCallback = std::function<void(GraphicsContext&)>;
    using CopyCallback = std::function<void(CopyContext&)>;
    struct PassCallback
    {
        PassHandle pass;
        std::variant<GraphicsCallback, CopyCallback> record;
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
        [[nodiscard]] std::variant<SubmittedGraph, SubmitNotEnqueued, rhi::RhiError> Submit();
        [[nodiscard]] std::optional<rhi::RhiError> Cancel();

    private:
        friend class detail::Recorder;
        struct StateUpdate
        {
            ImportedResource* resource;
            ImportSnapshot snapshot;
        };

        ExecutionBatch(rhi::Queue& queue, rhi::CommandList list, SynchronizationPlan sync);
        rhi::Queue* m_Queue;
        std::optional<rhi::CommandList> m_List;
        SynchronizationPlan m_Sync;
        std::vector<StateUpdate> m_Updates;
        std::vector<RecordedReadback> m_Readbacks;
        std::optional<rhi::RhiError> m_Error;
        bool m_CancelOnly = false;
    };

    // Preflight failures return an error. Once a list is acquired, failures return a cancel-only batch.
    [[nodiscard]] std::variant<ExecutionBatch, rhi::RhiError>
    RecordOffscreen(const Graph& graph, const ExecutionPlan& plan, rhi::Device& device,
                    std::span<const ImportBinding> imports,
                    std::span<const PassCallback> callbacks);
}
