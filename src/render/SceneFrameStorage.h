#pragma once

#include "SceneGpuEncoding.h"
#include "ScenePublication.h"

#include <origo/render/RenderScene.h>
#include <origo/rendergraph/Execution.h>

#include <memory>

namespace origo::render::detail
{
    struct SceneFrameBuffer
    {
        rhi::BufferHandle handle;
        std::reference_wrapper<rendergraph::ImportedResource> imported;
        uint64_t sizeBytes;
    };

    using SceneTableViews = std::array<rendergraph::ImportedStructuredView, kSceneTables.size()>;
    using SceneTableVersions = std::array<rendergraph::BufferVersion, kSceneTables.size()>;
    using SceneTableReads = std::array<rendergraph::AccessToken, kSceneTables.size()>;

    class SceneRootCommand
    {
    public:
        [[nodiscard]] std::optional<rhi::RhiError>
        Dispatch(rendergraph::ComputeContext& context, rhi::ComputePipelineHandle pipeline,
                 std::array<uint32_t, 3> groups, std::span<const std::byte> push,
                 std::span<const rendergraph::ViewBinding> pushViews, std::string_view name,
                 const rendergraph::ShaderInputLayout* layout = nullptr) const;
        [[nodiscard]] std::optional<rhi::RhiError>
        Draw(rendergraph::GraphicsContext& context, rendergraph::AccessToken color,
             rhi::GraphicsPipelineHandle pipeline, const rhi::DrawArguments& arguments,
             std::span<const std::byte> push, std::span<const rendergraph::ViewBinding> pushViews,
             const rendergraph::ShaderInputLayout& layout,
             std::string_view name = "Draw geometry section") const;
        [[nodiscard]] std::optional<rhi::RhiError>
        DrawMeshIndirect(rendergraph::GraphicsContext& context, rendergraph::AccessToken color,
                         rhi::MeshPipelineHandle pipeline, rendergraph::AccessToken arguments,
                         rhi::Viewport viewport, rhi::Scissor scissor,
                         std::span<const std::byte> push,
                         std::span<const rendergraph::ViewBinding> pushViews,
                         const rendergraph::ShaderInputLayout& layout) const;

    private:
        friend class SceneRootBinding;
        friend struct SceneRootCommandTestAccess;
        [[nodiscard]] rendergraph::ShaderBindings
        GetBindings(std::span<const std::byte> push,
                    std::span<const rendergraph::ViewBinding> pushViews) const;
        SceneRootCommand(rendergraph::ConstantBinding constants,
                         std::shared_ptr<const rendergraph::FrozenConstants> frozen,
                         const SceneTableReads& reads);

        rendergraph::ConstantBinding m_Constants;
        std::shared_ptr<const rendergraph::FrozenConstants> m_Frozen;
        std::array<rendergraph::ImportedViewBinding, kSceneTables.size()> m_Views;
    };

    class SceneRootBinding
    {
    public:
        SceneRootBinding(SceneRootBinding&&) noexcept = default;
        SceneRootBinding(const SceneRootBinding&) = delete;
        SceneRootBinding& operator=(const SceneRootBinding&) = delete;

        [[nodiscard]] rhi::BufferHandle GetBuffer() const { return m_Buffer.handle; }
        [[nodiscard]] rhi::BufferRange GetSlice() const { return m_Frozen->GetSlice(); }
        [[nodiscard]] const rendergraph::ImportSnapshot& GetSnapshot() const
        {
            return m_Frozen->GetSnapshot();
        }
        [[nodiscard]] rendergraph::BufferVersion
        Import(rendergraph::Graph& graph, std::vector<rendergraph::ImportBinding>& imports,
               std::string_view name = "Scene root") const;
        // Each pass reads the same frozen ranges with fresh graph-local credentials.
        [[nodiscard]] SceneRootCommand Read(rendergraph::Graph& graph, rendergraph::PassHandle pass,
                                            rendergraph::BufferVersion constants,
                                            const SceneTableVersions& tables,
                                            rhi::PipelineStage constantStages,
                                            rhi::PipelineStage tableStages) const;
        [[nodiscard]] SceneRootCommand Bind(rendergraph::AccessToken constant,
                                            const SceneTableReads& reads) const;

    private:
        friend class SceneFrameStorage;
        friend class PreparedSceneView;
        SceneRootBinding(SceneFrameBuffer buffer, const SceneTableViews& views);

        SceneFrameBuffer m_Buffer;
        std::shared_ptr<rendergraph::FrozenConstants> m_Frozen;
    };

    class SceneFrameStorage;

    class SceneFrameToken
    {
    public:
        bool operator==(const SceneFrameToken&) const = default;

    private:
        friend class SceneFrameStorage;

        SceneFrameToken(const SceneFrameStorage* storage, std::size_t slot, uint64_t generation)
            : m_Storage(storage), m_Slot(slot), m_Generation(generation)
        {
        }

        const SceneFrameStorage* m_Storage;
        std::size_t m_Slot;
        uint64_t m_Generation;
    };

    struct PreparedSceneFrame
    {
        SceneFrameToken token;
        SceneRootBinding root;
        std::optional<SceneFrameBuffer> updates;
        SceneScatterPlan scatter;
    };

    // Optional tighter limits for the transient scatter input, independent of resident tables.
    struct SceneScatterLimits
    {
        uint64_t alignment = 1;
        uint64_t maxRangeBytes = UINT64_MAX;
        uint32_t maxGroupsX = kSceneMaxDispatchGroupsX;
    };

    // The device outlives the storage, and the host settles all frame leases before releasing it.
    // Current RenderGraph execution uses the device's graphics queue for every frame use.
    class SceneFrameStorage
    {
    public:
        SceneFrameStorage(const SceneFrameStorage&) = delete;
        SceneFrameStorage& operator=(const SceneFrameStorage&) = delete;

        [[nodiscard]] static std::variant<std::unique_ptr<SceneFrameStorage>, SceneStorageError,
                                          SceneError, rhi::RhiError>
        Create(rhi::Device& device, const SceneDesc& desc, uint32_t slotCount,
               SceneScatterLimits scatter = {});

        [[nodiscard]] const SceneTableAllocations& GetTables() const { return m_Tables; }

        // The caller keeps the frame and its import owners together through recording and settlement.
        [[nodiscard]] std::variant<PreparedSceneFrame, SceneStorageError, SceneError, rhi::RhiError>
        Prepare(const FrozenSceneUpdate& update, const SceneTableViews& views, uint64_t serial,
                SceneBindingInputs* binding = nullptr);

        // A retry or pending cancellation preserves the prepared data and its import snapshots.
        [[nodiscard]] bool Settle(SceneFrameToken token, SceneSubmitStatus status,
                                  std::optional<rhi::SyncPoint> point = {});
        [[nodiscard]] bool CanSubmit(SceneFrameToken token) const;
        void CommitSubmitted(SceneFrameToken token, rhi::SyncPoint point) noexcept;

    private:
        struct Buffer
        {
            Buffer(rhi::OwnedBuffer owner, uint64_t sizeBytes);
            [[nodiscard]] SceneFrameBuffer View();

            rhi::OwnedBuffer owner;
            rendergraph::ImportedResource imported;
            uint64_t sizeBytes;
        };

        enum class Phase
        {
            Free,
            Prepared,
            CancelOnly,
            Submitted,
            Quarantined
        };

        struct Slot
        {
            std::unique_ptr<Buffer> root;
            std::unique_ptr<Buffer> updates;
            Phase phase = Phase::Free;
            uint64_t generation = 0;
            std::optional<rhi::SyncPoint> point;
            std::shared_ptr<rendergraph::FrozenConstants> frozen;
        };

        SceneFrameStorage(rhi::Device& device, SceneStorageLimits limits,
                          SceneTableAllocations tables, uint64_t rootBytes, uint32_t slotCount);
        [[nodiscard]] std::variant<std::size_t, SceneError, rhi::RhiError> FindAvailableSlot();
        [[nodiscard]] std::optional<rhi::RhiError> EnsureBuffer(std::unique_ptr<Buffer>& buffer,
                                                                uint64_t sizeBytes,
                                                                rhi::BufferUsage usage,
                                                                const char* name);

        rhi::Device& m_Device;
        const SceneStorageLimits m_Limits;
        SceneTableAllocations m_Tables;
        uint64_t m_RootBytes;
        std::vector<Slot> m_Slots;
    };
}
