#include "SceneFrameStorage.h"

#include "SceneDeviceError.h"

#include <origo/core/CheckedArithmetic.h>
#include <origo/core/DevAssert.h>
#include <origo/rhi/Device.h>
#include <origo/rhi/Queue.h>

#include <algorithm>
#include <cstring>
#include <format>
#include <limits>
#include <numeric>

namespace origo::render::detail
{
    SceneFrameStorage::Buffer::Buffer(rhi::OwnedBuffer buffer, uint64_t bytes)
        : owner(std::move(buffer)), imported(owner.GetHandle()), sizeBytes(bytes)
    {
    }

    SceneFrameBuffer SceneFrameStorage::Buffer::View()
    {
        return {owner.GetHandle(), imported, sizeBytes};
    }

    SceneRootCommand::SceneRootCommand(rendergraph::ConstantBinding constants,
                                       std::shared_ptr<const rendergraph::FrozenConstants> frozen,
                                       const SceneTableReads& reads)
        : m_Constants(constants), m_Frozen(std::move(frozen)),
          m_Views{{{reads[0], m_Frozen->GetViews()[0]},
                   {reads[1], m_Frozen->GetViews()[1]},
                   {reads[2], m_Frozen->GetViews()[2]},
                   {reads[3], m_Frozen->GetViews()[3]}}}
    {
    }

    rendergraph::ShaderBindings
    SceneRootCommand::GetBindings(std::span<const std::byte> push,
                                  std::span<const rendergraph::ViewBinding> pushViews) const
    {
        return {.constants = m_Constants,
                .push = push,
                .views = pushViews,
                .frozenConstants = rendergraph::FrozenConstantUse{*m_Frozen, m_Views}};
    }

    std::optional<rhi::RhiError> SceneRootCommand::Dispatch(
        rendergraph::ComputeContext& context, rhi::ComputePipelineHandle pipeline,
        std::array<uint32_t, 3> groups, std::span<const std::byte> push,
        std::span<const rendergraph::ViewBinding> pushViews, std::string_view name,
        const rendergraph::ShaderInputLayout* layout) const
    {
        auto bindings = GetBindings(push, pushViews);
        bindings.inputLayout = layout;
        return context.Dispatch(pipeline, groups, bindings, name);
    }

    std::optional<rhi::RhiError> SceneRootCommand::Draw(
        rendergraph::GraphicsContext& context, rendergraph::AccessToken color,
        rhi::GraphicsPipelineHandle pipeline, const rhi::DrawArguments& arguments,
        std::span<const std::byte> push, std::span<const rendergraph::ViewBinding> pushViews,
        const rendergraph::ShaderInputLayout& layout, std::string_view name) const
    {
        auto bindings = GetBindings(push, pushViews);
        bindings.inputLayout = &layout;
        return context.Draw(color, pipeline, arguments, bindings, name);
    }

    std::optional<rhi::RhiError> SceneRootCommand::DrawMeshIndirect(
        rendergraph::GraphicsContext& context, rendergraph::AccessToken color,
        rhi::MeshPipelineHandle pipeline, rendergraph::AccessToken arguments,
        rhi::Viewport viewport, rhi::Scissor scissor, std::span<const std::byte> push,
        std::span<const rendergraph::ViewBinding> pushViews,
        const rendergraph::ShaderInputLayout& layout) const
    {
        auto bindings = GetBindings(push, pushViews);
        bindings.inputLayout = &layout;
        return context.DrawMeshIndirect(color, pipeline, arguments, viewport, scissor, bindings,
                                        "Draw mesh visibility");
    }

    SceneRootBinding::SceneRootBinding(SceneFrameBuffer buffer, const SceneTableViews& views)
        : m_Buffer(buffer), m_Frozen(rendergraph::FrozenConstants::Freeze(
                                buffer.imported.get(), {0, buffer.sizeBytes}, views))
    {
    }

    rendergraph::BufferVersion
    SceneRootBinding::Import(rendergraph::Graph& graph,
                             std::vector<rendergraph::ImportBinding>& imports,
                             std::string_view name) const
    {
        const auto version = graph.ImportBuffer(
            std::string(name), GetBuffer(),
            {m_Buffer.sizeBytes, rhi::MemoryUsage::Dynamic, rhi::BufferUsage::ConstantBuffer},
            GetSnapshot());
        rendergraph::AddImportBinding(imports, {version.GetResourceIndex(), m_Buffer.imported});
        return version;
    }

    SceneRootCommand SceneRootBinding::Read(rendergraph::Graph& graph, rendergraph::PassHandle pass,
                                            rendergraph::BufferVersion constants,
                                            const SceneTableVersions& tables,
                                            rhi::PipelineStage constantStages,
                                            rhi::PipelineStage tableStages) const
    {
        const auto constant = graph.Read(
            pass, constants, {rendergraph::Usage::ConstantBuffer, constantStages}, GetSlice());
        const auto read = [&](size_t i)
        {
            return graph.Read(pass, tables[i], {rendergraph::Usage::ShaderResource, tableStages},
                              m_Frozen->GetViews()[i].GetRange());
        };
        return Bind(constant, {read(0), read(1), read(2), read(3)});
    }

    SceneRootCommand SceneRootBinding::Bind(rendergraph::AccessToken constant,
                                            const SceneTableReads& reads) const
    {
        return {{constant, GetSlice()}, m_Frozen, reads};
    }

    SceneFrameStorage::SceneFrameStorage(rhi::Device& device, SceneStorageLimits limits,
                                         SceneTableAllocations tables, uint64_t rootBytes,
                                         uint32_t slotCount)
        : m_Device(device), m_Limits(limits), m_Tables(tables), m_RootBytes(rootBytes),
          m_Slots(slotCount)
    {
    }

    std::variant<std::unique_ptr<SceneFrameStorage>, SceneStorageError, SceneError, rhi::RhiError>
    SceneFrameStorage::Create(rhi::Device& device, const SceneDesc& desc, uint32_t slotCount,
                              SceneScatterLimits scatter)
    {
        constexpr auto operation = "create scene frame storage";
        if (slotCount == 0)
        {
            return SceneError{SceneErrorKind::InvalidCapacity, operation, "frameSlotCount"};
        }
        const auto bindless = device.GetBindlessInfo();
        if (!bindless)
        {
            return rhi::RhiError{operation,
                                 "scene tables require a bindless device",
                                 {},
                                 rhi::RhiErrorKind::InvalidUsage};
        }
        SceneStorageLimits limits{
            .maxStorageRangeBytes =
                std::min(bindless->maxStorageRangeBytes, device.GetMaxBufferSize()),
            .storageOffsetAlignmentBytes = bindless->storageOffsetAlignmentBytes,
            .maxConstantRangeBytes = bindless->maxConstantRangeBytes,
            .constantOffsetAlignmentBytes = bindless->constantOffsetAlignmentBytes,
            .maxDispatchGroupsX = device.GetMaxDispatchGroups()[0]};
        const auto tables = PlanSceneTables(desc, limits);
        if (const auto* error = std::get_if<SceneStorageError>(&tables))
        {
            return *error;
        }
        const auto rootBytes = PlanSceneRootSlice(limits);
        if (!rootBytes || *rootBytes > device.GetMaxBufferSize() ||
            *rootBytes > std::numeric_limits<std::size_t>::max())
        {
            return SceneError{SceneErrorKind::InvalidCapacity, operation, "sceneRootSlice"};
        }
        const auto alignment = limits.storageOffsetAlignmentBytes;
        if (!alignment || !scatter.alignment)
        {
            return SceneError{SceneErrorKind::InvalidCapacity, operation, "scatterAlignment"};
        }
        const auto combined = core::TryMultiply(alignment / std::gcd(alignment, scatter.alignment),
                                                scatter.alignment);
        if (!combined)
        {
            return SceneError{SceneErrorKind::InvalidCapacity, operation, "scatterAlignment"};
        }
        limits.storageOffsetAlignmentBytes = *combined;
        limits.maxStorageRangeBytes = std::min(limits.maxStorageRangeBytes, scatter.maxRangeBytes);
        limits.maxDispatchGroupsX = std::min(limits.maxDispatchGroupsX, scatter.maxGroupsX);
        return std::unique_ptr<SceneFrameStorage>(new SceneFrameStorage(
            device, limits, std::get<SceneTableAllocations>(tables), *rootBytes, slotCount));
    }

    std::variant<std::size_t, SceneError, rhi::RhiError> SceneFrameStorage::FindAvailableSlot()
    {
        for (std::size_t i = 0; i < m_Slots.size(); ++i)
        {
            auto& slot = m_Slots[i];
            if (slot.phase == Phase::Submitted)
            {
                auto completion = m_Device.GetGraphicsQueue().Query(*slot.point);
                if (auto* error = std::get_if<rhi::RhiError>(&completion))
                {
                    if (RequiresQuarantine(*error))
                    {
                        slot.phase = Phase::Quarantined;
                    }
                    return std::move(*error);
                }
                if (std::get<rhi::CompletionStatus>(completion) == rhi::CompletionStatus::Completed)
                {
                    slot.phase = Phase::Free;
                    slot.point.reset();
                }
            }
            if (slot.phase == Phase::Free && slot.generation < std::numeric_limits<uint64_t>::max())
            {
                return i;
            }
        }
        return SceneError{SceneErrorKind::InUse, "prepare scene frame", "frameSlots"};
    }

    std::optional<rhi::RhiError> SceneFrameStorage::EnsureBuffer(std::unique_ptr<Buffer>& buffer,
                                                                 uint64_t sizeBytes,
                                                                 rhi::BufferUsage usage,
                                                                 const char* name)
    {
        if (sizeBytes == 0 || (buffer && buffer->sizeBytes >= sizeBytes))
        {
            return {};
        }
        auto created = m_Device.CreateBuffer({sizeBytes, rhi::MemoryUsage::Dynamic, usage, name});
        if (auto* error = std::get_if<rhi::RhiError>(&created))
        {
            return std::move(*error);
        }
        buffer =
            std::make_unique<Buffer>(std::get<rhi::OwnedBuffer>(std::move(created)), sizeBytes);
        return {};
    }

    std::variant<PreparedSceneFrame, SceneStorageError, SceneError, rhi::RhiError>
    SceneFrameStorage::Prepare(const FrozenSceneUpdate& update, const SceneTableViews& views,
                               uint64_t serial, SceneBindingInputs* binding)
    {
        auto available = FindAvailableSlot();
        if (auto* error = std::get_if<rhi::RhiError>(&available))
        {
            return std::move(*error);
        }
        if (const auto* error = std::get_if<SceneError>(&available))
        {
            return *error;
        }
        const auto index = std::get<std::size_t>(available);
        auto& slot = m_Slots[index];
        std::array<uint32_t, kSceneTables.size()> descriptors;
        for (std::size_t i = 0; i < views.size(); ++i)
        {
            const auto& view = views[i];
            const auto& table = DescribeSceneTable(kSceneTables[i]);
            if (!view.IsFrom(m_Device) || view.GetStrideBytes() != table.recordStride ||
                view.GetRange() != rhi::BufferRange{0, m_Tables[i].sizeBytes})
            {
                return rhi::RhiError{"prepare scene frame",
                                     std::format("invalid structured view for {}", table.name),
                                     {},
                                     rhi::RhiErrorKind::InvalidUsage};
            }
            descriptors[i] = view.GetIndex().GetValue();
        }
        auto plan = PlanSceneScatter(CountSceneUpdates(update), m_Limits);
        if (const auto* error = std::get_if<SceneStorageError>(&plan))
        {
            return *error;
        }
        auto& scatter = std::get<SceneScatterPlan>(plan);
        // Each view may fit while the combined, aligned staging allocation does not.
        if (scatter.bufferBytes > m_Device.GetMaxBufferSize())
        {
            return SceneError{SceneErrorKind::InvalidCapacity, "prepare scene scatter",
                              "maxBufferSize"};
        }
        const auto failed = [&slot](rhi::RhiError error)
        {
            if (RequiresQuarantine(error))
            {
                slot.phase = Phase::Quarantined;
            }
            return error;
        };
        if (auto error = EnsureBuffer(slot.root, m_RootBytes, rhi::BufferUsage::ConstantBuffer,
                                      "Scene root"))
        {
            return failed(std::move(*error));
        }
        if (auto error = EnsureBuffer(slot.updates, scatter.bufferBytes,
                                      rhi::BufferUsage::ShaderRead, "Scene scatter input"))
        {
            return failed(std::move(*error));
        }

        const auto root = EncodeSceneRoot(m_Tables, descriptors, update.revision, serial);
        const auto rootBytes = EncodeSceneRootSlice(root, static_cast<std::size_t>(m_RootBytes));
        if (auto error = slot.root->imported.WriteBuffer(m_Device, 0, rootBytes))
        {
            return failed(std::move(*error));
        }
        for (const auto& batch : scatter.batches)
        {
            const auto bytes = EncodeSceneScatterBatch(update, batch);
            if (auto error = slot.updates->imported.WriteBuffer(m_Device, batch.offsetBytes, bytes))
            {
                return failed(std::move(*error));
            }
            if (binding && batch.table == SceneTable::MaterialMap)
            {
                // Map writes are sorted by destination slot. Read the actual staged
                // record at its batch-relative offset, including after a split.
                const auto writes = std::span{update.materialMaps}.subspan(
                    static_cast<size_t>(batch.firstUpdate), batch.count);
                const auto write = std::ranges::lower_bound(writes, binding->mapSlot, {},
                                                            &SceneMaterialMapWrite::slot);
                if (write != writes.end() && write->slot == binding->mapSlot)
                {
                    SceneAbi::MaterialMapUpdate encoded;
                    const auto offset =
                        static_cast<size_t>(write - writes.begin()) * sizeof(encoded);
                    std::memcpy(&encoded, bytes.data() + offset, sizeof(encoded));
                    binding->upload.emplace(write->revision, encoded.slot,
                                            encoded.record.materialSlot,
                                            encoded.record.materialGeneration, sizeof(encoded));
                }
            }
        }

        SceneRootBinding rootBinding(slot.root->View(), views);
        slot.frozen = rootBinding.m_Frozen;
        std::optional<SceneFrameBuffer> updates;
        if (!scatter.batches.empty())
        {
            updates = slot.updates->View();
        }
        slot.phase = Phase::Prepared;
        // The caller can now use one final import snapshot for every scatter batch.
        return PreparedSceneFrame{
            {this, index, ++slot.generation}, std::move(rootBinding), updates, std::move(scatter)};
    }

    bool SceneFrameStorage::Settle(SceneFrameToken token, SceneSubmitStatus status,
                                   std::optional<rhi::SyncPoint> point)
    {
        if (token.m_Storage != this)
        {
            return false;
        }
        auto& slot = m_Slots[token.m_Slot];
        if ((slot.phase != Phase::Prepared && slot.phase != Phase::CancelOnly) ||
            slot.generation != token.m_Generation)
        {
            return false;
        }
        switch (status)
        {
        case SceneSubmitStatus::Submitted:
            if (!point || !CanSubmit(token) || !m_Device.GetGraphicsQueue().Owns(*point))
            {
                return false;
            }
            CommitSubmitted(token, *point);
            break;
        case SceneSubmitStatus::Cancelled:
            slot.frozen->Release();
            slot.frozen.reset();
            slot.phase = Phase::Free;
            break;
        case SceneSubmitStatus::ExecutionUnknown:
            slot.frozen->Release();
            slot.frozen.reset();
            slot.phase = Phase::Quarantined;
            break;
        case SceneSubmitStatus::NotEnqueued:
            return slot.phase == Phase::Prepared;
        case SceneSubmitStatus::CancelOnly:
        case SceneSubmitStatus::CancelPending:
            slot.phase = Phase::CancelOnly;
            break;
        }
        return true;
    }

    bool SceneFrameStorage::CanSubmit(SceneFrameToken token) const
    {
        return token.m_Storage == this && m_Slots[token.m_Slot].phase == Phase::Prepared &&
               m_Slots[token.m_Slot].generation == token.m_Generation;
    }

    void SceneFrameStorage::CommitSubmitted(SceneFrameToken token, rhi::SyncPoint point) noexcept
    {
        ORIGO_DEV_ASSERT(CanSubmit(token) && m_Device.GetGraphicsQueue().Owns(point));
        auto& slot = m_Slots[token.m_Slot];
        slot.frozen->Release();
        slot.frozen.reset();
        slot.phase = Phase::Submitted;
        slot.point = point;
    }
}
