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
    using SceneTableReads = std::array<rendergraph::AccessToken, kSceneTables.size()>;

    class SceneRootCommand
    {
    public:
        [[nodiscard]] rendergraph::ShaderBindings
        GetBindings(std::span<const std::byte> push = {},
                    std::span<const rendergraph::ViewBinding> pushViews = {}) const&;
        rendergraph::ShaderBindings
            GetBindings(std::span<const std::byte> = {},
                        std::span<const rendergraph::ViewBinding> = {}) const&& = delete;

    private:
        friend class SceneRootBinding;
        SceneRootCommand(rendergraph::ConstantBinding constants,
                         const rendergraph::FrozenConstants& frozen, const SceneTableReads& reads);

        rendergraph::ConstantBinding m_Constants;
        std::reference_wrapper<const rendergraph::FrozenConstants> m_Frozen;
        std::array<rendergraph::ImportedViewBinding, kSceneTables.size()> m_Views;
    };

    class SceneRootBinding
    {
    public:
        [[nodiscard]] rhi::BufferHandle GetBuffer() const { return m_Buffer.handle; }
        [[nodiscard]] rhi::BufferRange GetSlice() const { return m_Frozen.GetSlice(); }
        [[nodiscard]] const rendergraph::ImportSnapshot& GetSnapshot() const
        {
            return m_Frozen.GetSnapshot();
        }
        [[nodiscard]] rendergraph::BufferVersion
        Import(rendergraph::Graph& graph, std::vector<rendergraph::ImportBinding>& imports) const;
        [[nodiscard]] SceneRootCommand Bind(rendergraph::AccessToken constant,
                                            const SceneTableReads& reads) const;

    private:
        friend class SceneFrameStorage;
        SceneRootBinding(SceneFrameBuffer buffer, const SceneTableViews& views);

        SceneFrameBuffer m_Buffer;
        rendergraph::FrozenConstants m_Frozen;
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

    // The device outlives the storage, and the host settles all frame leases before releasing it.
    // Current RenderGraph execution uses the device's graphics queue for every frame use.
    class SceneFrameStorage
    {
    public:
        SceneFrameStorage(const SceneFrameStorage&) = delete;
        SceneFrameStorage& operator=(const SceneFrameStorage&) = delete;

        [[nodiscard]] static std::variant<std::unique_ptr<SceneFrameStorage>, SceneStorageError,
                                          SceneError, rhi::RhiError>
        Create(rhi::Device& device, const SceneDesc& desc, uint32_t slotCount);

        [[nodiscard]] const SceneTableAllocations& GetTables() const { return m_Tables; }

        // The caller keeps the frame and its import owners together through recording and settlement.
        [[nodiscard]] std::variant<PreparedSceneFrame, SceneStorageError, SceneError, rhi::RhiError>
        Prepare(const FrozenSceneUpdate& update, const SceneTableViews& views, uint64_t serial);

        // A retry or pending cancellation preserves the prepared data and its import snapshots.
        [[nodiscard]] bool Settle(SceneFrameToken token, SceneSubmitStatus status,
                                  std::optional<rhi::SyncPoint> point = {});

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
        };

        SceneFrameStorage(rhi::Device& device, SceneStorageLimits limits,
                          SceneTableAllocations tables, uint64_t rootBytes, uint32_t slotCount);
        [[nodiscard]] std::variant<std::size_t, SceneError, rhi::RhiError> FindAvailableSlot();
        [[nodiscard]] std::optional<rhi::RhiError> EnsureBuffer(std::unique_ptr<Buffer>& buffer,
                                                                uint64_t sizeBytes,
                                                                rhi::BufferUsage usage,
                                                                const char* name);

        rhi::Device& m_Device;
        SceneStorageLimits m_Limits;
        SceneTableAllocations m_Tables;
        uint64_t m_RootBytes;
        std::vector<Slot> m_Slots;
    };
}
