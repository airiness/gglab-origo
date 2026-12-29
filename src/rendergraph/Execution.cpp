#include <origo/rendergraph/Execution.h>

#include "ResourceRange.h"
#include "ResourceSpec.h"
#include "TimingSlot.h"

#include <origo/core/CheckedArithmetic.h>
#include <origo/core/DevAssert.h>
#include <origo/rhi/Device.h>

#include <algorithm>
#include <cstring>
#include <exception>
#include <format>
#include <limits>

namespace origo::rendergraph
{
    struct ImportedStructuredView::State
    {
        const rhi::Device* device;
        rhi::BufferHandle buffer;
        rhi::BufferRange range;
        uint32_t strideBytes;
        rhi::OwnedDescriptor<rhi::DescriptorKind::StructuredBufferSrv> owner;
        Index index;
    };

    std::variant<ImportedStructuredView, rhi::RhiError>
    ImportedStructuredView::Create(rhi::Device& device, rhi::BufferHandle buffer,
                                   rhi::BufferRange range, uint32_t strideBytes)
    {
        auto created = device.CreateStructuredBufferSrv(buffer, range, strideBytes);
        if (auto* error = std::get_if<rhi::RhiError>(&created))
        {
            return std::move(*error);
        }
        auto& owner = std::get<0>(created);
        auto index = device.GetBindlessIndex(owner.GetHandle());
        if (auto* error = std::get_if<rhi::RhiError>(&index))
        {
            return std::move(*error);
        }
        return ImportedStructuredView(std::make_shared<const State>(
            State{&device, buffer, range, strideBytes, std::move(owner), std::get<Index>(index)}));
    }

    ImportedStructuredView::Index ImportedStructuredView::GetIndex() const
    {
        return m_State->index;
    }

    rhi::BufferRange ImportedStructuredView::GetRange() const
    {
        return m_State->range;
    }

    uint32_t ImportedStructuredView::GetStrideBytes() const
    {
        return m_State->strideBytes;
    }

    bool ImportedStructuredView::IsFrom(const rhi::Device& device) const
    {
        return m_State && m_State->device == &device;
    }

    FrozenConstants::FrozenConstants(const ImportedResource& owner, rhi::BufferRange slice,
                                     std::span<const ImportedStructuredView> views)
        : m_Owner(&owner), m_Handle(owner.m_Handle), m_Slice(slice),
          m_Snapshot(owner.GetSnapshot()), m_Views(views.begin(), views.end())
    {
    }

    std::shared_ptr<FrozenConstants>
    FrozenConstants::Freeze(ImportedResource& owner, rhi::BufferRange slice,
                            std::span<const ImportedStructuredView> views)
    {
        const auto previous = owner.m_Frozen.lock();
        ORIGO_DEV_ASSERT(!previous || !previous->IsActive());
        auto frozen = std::shared_ptr<FrozenConstants>(new FrozenConstants(owner, slice, views));
        owner.m_Frozen = frozen;
        owner.m_RequiresFrozenConstants = true;
        return frozen;
    }
}

namespace origo::rendergraph::detail
{
    namespace
    {
        rhi::RhiError Invalid(std::string message)
        {
            return {"record graph", std::move(message), {}, rhi::RhiErrorKind::InvalidUsage};
        }

        rhi::TextureSubresource Select(const PlannedAccess& access)
        {
            const auto& range = std::get<TextureRange>(access.ranges.front());
            return {range.firstMip, range.firstLayer};
        }

        bool Declares(const PlannedAccess& access, rhi::BufferRange bytes)
        {
            return std::holds_alternative<rhi::BufferRange>(access.ranges.front()) &&
                   CoversBytes(access.ranges, bytes);
        }

        template <typename Visit>
        bool ForEachTextureCopyRow(const rhi::TextureDesc& texture, uint32_t mip,
                                   rhi::BufferImageLayout layout, Visit visit)
        {
            const auto extent = rhi::GetMipExtent(texture, mip);
            const auto rowBytes = rhi::GetRgba8RowBytes(extent.width);
            for (uint64_t row = 0; row < extent.height; ++row)
            {
                const auto offset = core::TryAdd(layout.offsetBytes, row * layout.rowPitchBytes);
                if (!offset || !visit(rhi::BufferRange{*offset, rowBytes}))
                {
                    return false;
                }
            }
            return true;
        }

        struct ReadViewKey
        {
            AccessToken access;
            rhi::DescriptorKind kind;
            rhi::BufferRange bytes;
            uint32_t strideBytes;

            bool operator==(const ReadViewKey&) const = default;
        };

        struct ReadView
        {
            ReadViewKey key;
            std::variant<rhi::OwnedDescriptor<rhi::DescriptorKind::SampledTexture>,
                         rhi::OwnedDescriptor<rhi::DescriptorKind::RawBufferSrv>,
                         rhi::OwnedDescriptor<rhi::DescriptorKind::StructuredBufferSrv>>
                owner;
        };

        struct PreparedBindings
        {
            std::optional<rhi::PassConstants> constants;
            std::vector<std::byte> push;
            std::vector<rhi::DescriptorReference> descriptors;
            std::vector<rhi::OwnedDescriptor<rhi::DescriptorKind::StructuredBufferUav>> uavOwners;
            std::vector<uint32_t> indexOffsets;

            rhi::BindingArguments Arguments() const { return {constants, push, descriptors}; }

            bool WriteIndex(uint32_t offset, uint32_t index)
            {
                if (offset % sizeof(index) || offset > push.size() ||
                    push.size() - offset < sizeof(index) ||
                    std::ranges::find(indexOffsets, offset) != indexOffsets.end())
                {
                    return false;
                }
                std::memcpy(push.data() + offset, &index, sizeof(index));
                indexOffsets.push_back(offset);
                return true;
            }
        };
    }

    class Recorder
    {
    public:
        Recorder(const ExecutionPlan& plan, rhi::Device& device, TransientPool* pool,
                 CapturePool* capturePool = nullptr, rhi::Swapchain* swapchain = nullptr,
                 rhi::AcquiredImage* image = nullptr)
            : m_Plan(plan), m_Device(device), m_Pool(pool), m_CapturePool(capturePool),
              m_Swapchain(swapchain), m_Image(image)
        {
        }

        ~Recorder()
        {
            for (const auto& lease : m_Leases)
            {
                lease.entry->leased = false;
            }
        }

        std::variant<ExecutionBatch, rhi::RhiError, CaptureDiagnostic>
        Record(std::span<const ImportBinding> imports, std::span<const PassCallback> callbacks,
               std::span<const CaptureRequest> requests = {}, const RecordPreamble& preamble = {},
               ExecutionObservation* observation = nullptr, TimingRequest* timing = nullptr,
               bool captureShaderInputs = false)
        {
            if (observation)
            {
                observation->Reset();
#if !defined(ORIGO_DISABLE_PROFILING)
                m_Counts = observation->commands;
#endif
            }
            if (!m_CapturePool && !requests.empty())
            {
                return Invalid("capture requests require a pool");
            }
            std::vector<CopyObservation> observations;
            if (m_CapturePool)
            {
                auto captures = PlanCaptures(m_Plan, requests);
                if (const auto* error = std::get_if<CaptureDiagnostic>(&captures))
                {
                    return *error;
                }
                m_CapturePlan = std::get<std::vector<PlannedCapture>>(std::move(captures));
                observations.reserve(m_CapturePlan.size());
                for (const auto& capture : m_CapturePlan)
                {
                    observations.push_back(
                        {capture.pass, capture.position, capture.version, capture.range});
                }
            }
            auto& queue = m_Device.GetGraphicsQueue();

            if (auto error = PrepareImports(imports, queue))
            {
                return std::move(*error);
            }
            if (auto error = PrepareAcquisition(queue))
            {
                return std::move(*error);
            }
            if (auto error = PrepareCallbacks(callbacks))
            {
                return std::move(*error);
            }
            auto syncResult = PlanSynchronization(m_Plan, {}, observations);
            if (const auto* error = std::get_if<GraphDiagnostic>(&syncResult))
            {
                return SynchronizationError(*error);
            }
            if (auto* counts = Counts())
            {
                counts->baseBarriers = std::get<SynchronizationPlan>(syncResult).barriers.size();
            }
            std::vector<CaptureStorage> captureStorage;
            if (m_CapturePool)
            {
                if (m_CapturePool->m_Device != &m_Device)
                {
                    return Invalid("capture pool belongs to another device");
                }
                auto result = ReserveCaptureSlots(captureStorage);
                if (auto* error = std::get_if<rhi::RhiError>(&result))
                {
                    return std::move(*error);
                }
                if (const auto* diagnostic = std::get_if<CaptureDiagnostic>(&result))
                {
                    return *diagnostic;
                }
            }
            if (auto error = PrepareTransients())
            {
                return std::move(*error);
            }
            if (std::ranges::any_of(m_TransientAccess,
                                    [](const auto& ranges) { return !ranges.empty(); }))
            {
                syncResult = PlanSynchronization(m_Plan, m_TransientAccess, observations);
                if (const auto* error = std::get_if<GraphDiagnostic>(&syncResult))
                {
                    return SynchronizationError(*error);
                }
            }
            auto& sync = std::get<SynchronizationPlan>(syncResult);
            if (auto* counts = Counts())
            {
                counts->resolvedBarriers = sync.barriers.size();
            }
            for (auto& lease : m_Leases)
            {
                lease.final = sync.finalAccess[lease.resource];
            }
            auto updates = PrepareUpdates(sync);
            if (auto* error = std::get_if<rhi::RhiError>(&updates))
            {
                return std::move(*error);
            }
            std::vector<CaptureReadback> captures;
            captures.reserve(captureStorage.size());
            for (size_t index = 0; index < captureStorage.size(); ++index)
            {
                auto& storage = captureStorage[index];
                captures.push_back(CaptureReadback(m_Device, std::move(m_CapturePlan[index]),
                                                   std::move(storage.slot), storage.layout));
            }
            ExecutionBatch batch(queue);
            if (captureShaderInputs)
            {
                batch.m_Recording->run.inputStatus = ShaderInputStatus::Available;
            }
            batch.m_Recording->sync = std::move(sync);
            batch.m_Recording->updates =
                std::get<std::vector<ExecutionBatch::StateUpdate>>(std::move(updates));
            batch.m_Recording->run.allocations = std::move(m_Allocations);
            batch.m_Recording->captures = std::move(captures);
            if (timing && timing->mode != TimingMode::Off)
            {
                if (&timing->pool.m_Device != &m_Device)
                {
                    return Invalid("timing pool belongs to another device");
                }
                auto reserved = timing->pool.Reserve(m_Plan, *timing);
                if (auto* error = std::get_if<rhi::RhiError>(&reserved))
                {
                    return std::move(*error);
                }
                batch.m_Timing = std::get<detail::TimingSlot*>(reserved);
            }
            auto begun = queue.Begin();
            if (auto* error = std::get_if<rhi::RhiError>(&begun))
            {
                return std::move(*error);
            }
            batch.m_List.emplace(std::get<rhi::CommandList>(std::move(begun)));
            batch.m_Swapchain = m_Swapchain;
            if (m_Image)
            {
                batch.m_Image.emplace(std::move(*m_Image));
            }
            batch.m_Pool = m_Pool;
            batch.m_Recording->leases.swap(m_Leases);
            m_Batch = &batch;
            if (observation && observation->operation)
            {
                const auto id = observation->ids.Next();
                if (id)
                {
                    batch.m_Execution.key = {observation->ids.Run(), observation->operation, id};
                    batch.Report(observation, ExecutionStatus::Recorded);
                }
            }
            ORIGO_PROFILE_SCOPE(observation ? observation->cpu : profiling::Context{},
                                observation->recordScope);
            try
            {
                if (preamble && Fail(preamble()))
                {
                    batch.Report(observation, ExecutionStatus::Failed);
                    return batch;
                }
                Execute();
                if (batch.m_Timing && !batch.m_Failure)
                {
                    auto& result = *batch.m_Timing->result;
                    timing->decision.recording = result.recording;
                    result.plan.decision = timing->decision;
                }
            }
            catch (const std::exception& error)
            {
                RecordException(&error);
            }
            catch (...)
            {
                RecordException(nullptr);
            }
            if (auto* counts = Counts())
            {
                counts->passes = batch.m_Recording->run.passes.size();
            }
            if (batch.m_Failure)
            {
                batch.Report(observation, ExecutionStatus::Failed);
            }
            return batch;
        }

        std::optional<rhi::RhiError> Draw(AccessToken token, rhi::GraphicsPipelineHandle pipeline,
                                          const rhi::DrawArguments& arguments,
                                          const ShaderBindings& bindings, std::string_view name)
        {
            if (m_Batch->m_Recording->error)
            {
                return m_Batch->m_Recording->error;
            }
            if (!Resolve(token, Usage::ColorAttachment))
            {
                return Fail(Invalid("draw requires the current pass's color attachment token"));
            }
            PreparedBindings prepared;
            if (auto error = PrepareBindings(bindings, prepared, rhi::PipelineStage::MeshShader))
            {
                return Fail(std::move(error));
            }
            if (auto error = List().Draw(pipeline, prepared.Arguments(), arguments))
            {
                return Fail(std::move(error));
            }
            if (auto* counts = Counts())
            {
                ++counts->draws;
            }
            auto& command = m_Batch->m_Recording->run.commands.emplace_back(
                RecordedCommand{m_Pass, std::string(name), arguments, {token.m_Access}});
            RecordBindings(command, bindings);
            RecordShaderInputs(bindings, prepared);
            return {};
        }

        std::optional<rhi::RhiError>
        DrawMeshIndirect(AccessToken color, rhi::MeshPipelineHandle pipeline, AccessToken arguments,
                         rhi::Viewport viewport, rhi::Scissor scissor,
                         const ShaderBindings& bindings, std::string_view name)
        {
            if (m_Batch->m_Recording->error)
            {
                return m_Batch->m_Recording->error;
            }
            if (!Resolve(color, Usage::ColorAttachment))
            {
                return Fail(
                    Invalid("mesh draw requires the current pass's color attachment token"));
            }
            const auto* read = Resolve(arguments, Usage::IndirectArgument);
            if (!read)
            {
                return Fail(
                    Invalid("mesh draw requires the current pass's indirect argument token"));
            }
            PreparedBindings prepared;
            if (auto error = PrepareBindings(bindings, prepared, rhi::PipelineStage::VertexShader))
            {
                return Fail(std::move(error));
            }
            const auto bytes = std::get<rhi::BufferRange>(read->ranges.front());
            const rhi::DrawMeshIndirectArguments draw{Buffer(read->input.resource),
                                                      bytes.offsetBytes, viewport, scissor};
            if (auto error = List().DrawMeshIndirect(pipeline, prepared.Arguments(), draw))
            {
                return Fail(std::move(error));
            }
            m_Read[arguments.m_Access] = true;
            if (auto* counts = Counts())
            {
                ++counts->draws;
            }
            auto& command = m_Batch->m_Recording->run.commands.emplace_back(
                RecordedCommand{m_Pass,
                                std::string(name),
                                RecordedMeshDraw{arguments.m_Access, bytes, viewport, scissor},
                                {color.m_Access, arguments.m_Access}});
            RecordBindings(command, bindings);
            RecordShaderInputs(bindings, prepared);
            return {};
        }

        std::optional<rhi::RhiError> Dispatch(rhi::ComputePipelineHandle pipeline,
                                              std::array<uint32_t, 3> groups,
                                              const ShaderBindings& bindings, std::string_view name)
        {
            if (m_Batch->m_Recording->error)
            {
                return m_Batch->m_Recording->error;
            }
            PreparedBindings prepared;
            if (auto error = PrepareBindings(bindings, prepared))
            {
                return Fail(std::move(error));
            }
            if (auto error = List().Dispatch(pipeline, prepared.Arguments(), groups))
            {
                return Fail(std::move(error));
            }
            if (auto* counts = Counts())
            {
                ++counts->dispatches;
                const auto count = core::TryMultiply(uint64_t{groups[0]} * groups[1], groups[2]);
                if (count)
                {
                    counts->dispatchGroups.Add(*count);
                }
                else
                {
                    counts->dispatchGroups.MarkOverflow();
                }
            }
            auto& command = m_Batch->m_Recording->run.commands.emplace_back(
                RecordedCommand{m_Pass, std::string(name), groups, {}});
            RecordBindings(command, bindings);
            RecordShaderInputs(bindings, prepared);
            return {};
        }

        std::optional<rhi::RhiError> CopyBuffer(AccessToken source, AccessToken destination,
                                                rhi::BufferCopyRegion region)
        {
            if (m_Batch->m_Recording->error)
            {
                return m_Batch->m_Recording->error;
            }
            const auto* read = Resolve(source, Usage::CopySource);
            const auto* write = Resolve(destination, Usage::CopyDestination);
            const rhi::BufferRange input{region.sourceOffsetBytes, region.sizeBytes};
            const rhi::BufferRange output{region.destinationOffsetBytes, region.sizeBytes};
            if (!read || !write || !Declares(*read, input) || !Declares(*write, output) ||
                !AddWrite(destination, *write, output))
            {
                return Fail(Invalid(
                    "buffer copy exceeds its declared access or overlaps a recorded write"));
            }

            const auto sourceBuffer = Buffer(read->input.resource);
            const auto targetBuffer = Buffer(write->input.resource);
            if (IsReadback(write->input.resource))
            {
                if (auto error = ValidateReadback(write->input.resource))
                {
                    return Fail(std::move(error));
                }
                auto copied = List().CopyBufferToReadback(sourceBuffer, targetBuffer, region);
                if (auto error = RegisterReadback(write->input.resource, std::move(copied)))
                {
                    return error;
                }
            }
            else if (auto error = List().CopyBuffer(sourceBuffer, targetBuffer, region))
            {
                return Fail(std::move(error));
            }
            if (auto* counts = Counts())
            {
                counts->bufferCopyBytes.Add(region.sizeBytes);
            }
            m_Read[source.m_Access] = true;
            return {};
        }

        std::optional<rhi::RhiError> CopyBufferToTexture(AccessToken source,
                                                         AccessToken destination,
                                                         rhi::BufferImageLayout layout)
        {
            if (m_Batch->m_Recording->error)
            {
                return m_Batch->m_Recording->error;
            }
            const auto* read = Resolve(source, Usage::CopySource);
            const auto* write = Resolve(destination, Usage::CopyDestination);
            if (!read || !write || !std::holds_alternative<TextureRange>(write->ranges.front()) ||
                m_TextureWritten[destination.m_Access])
            {
                return Fail(
                    Invalid("texture upload requires a declared buffer and a fresh texture write"));
            }
            const auto subresource = Select(*write);
            const auto& texture =
                std::get<rhi::TextureDesc>(m_Plan.GetResources()[write->input.resource].spec);
            if (!ForEachTextureCopyRow(texture, subresource.mip, layout,
                                       [&](rhi::BufferRange row) { return Declares(*read, row); }))
            {
                return Fail(Invalid("texture upload rows exceed their declared source"));
            }
            if (auto error =
                    List().CopyBufferToTexture(Buffer(read->input.resource),
                                               Texture(write->input.resource), subresource, layout))
            {
                return Fail(std::move(error));
            }
            m_Read[source.m_Access] = true;
            m_TextureWritten[destination.m_Access] = true;
            return {};
        }

        std::optional<rhi::RhiError> CopyTextureToReadback(AccessToken source,
                                                           AccessToken destination,
                                                           rhi::BufferImageLayout layout)
        {
            if (m_Batch->m_Recording->error)
            {
                return m_Batch->m_Recording->error;
            }
            const auto* read = Resolve(source, Usage::CopySource);
            const auto* write = Resolve(destination, Usage::CopyDestination);
            if (!read || !write || !std::holds_alternative<TextureRange>(read->ranges.front()) ||
                !std::holds_alternative<rhi::BufferRange>(write->ranges.front()) ||
                !IsReadback(write->input.resource))
            {
                return Fail(Invalid(
                    "texture readback requires the current pass's texture and readback tokens"));
            }
            if (auto error = ValidateReadback(write->input.resource))
            {
                return Fail(std::move(error));
            }

            const auto subresource = Select(*read);
            const auto& texture =
                std::get<rhi::TextureDesc>(m_Plan.GetResources()[read->input.resource].spec);
            if (!ForEachTextureCopyRow(texture, subresource.mip, layout, [&](rhi::BufferRange row)
                                       { return AddWrite(destination, *write, row); }))
            {
                return Fail(Invalid("texture readback rows exceed their declared destination"));
            }
            auto result = List().CopyTextureToBuffer(Texture(read->input.resource), subresource,
                                                     Buffer(write->input.resource), layout);
            if (auto error = RegisterReadback(write->input.resource, std::move(result)))
            {
                return error;
            }
            m_Read[source.m_Access] = true;
            return {};
        }

    private:
        template <rhi::DescriptorKind Kind>
        std::optional<rhi::RhiError> BindView(PreparedBindings& prepared, uint32_t offset,
                                              const rhi::OwnedDescriptor<Kind>& owner)
        {
            const auto handle = owner.GetHandle();
            auto index = m_Device.GetBindlessIndex(handle);
            if (auto* error = std::get_if<rhi::RhiError>(&index))
            {
                return std::move(*error);
            }
            if (!prepared.WriteIndex(offset, std::get<0>(index).GetValue()))
            {
                return Invalid("bindless index does not have a unique aligned push-data slot");
            }
            prepared.descriptors.emplace_back(handle);
            return {};
        }

        template <typename CreateView>
        std::optional<rhi::RhiError> BindReadView(const ViewBinding& view,
                                                  PreparedBindings& prepared, CreateView create)
        {
            const ReadViewKey key{view.access, view.kind, view.bytes, view.strideBytes};
            auto cached = std::ranges::find(m_ReadViews, key, &ReadView::key);
            if (cached == m_ReadViews.end())
            {
                auto result = create();
                if (auto* error = std::get_if<rhi::RhiError>(&result))
                {
                    return std::move(*error);
                }
                m_ReadViews.push_back({key, std::get<0>(std::move(result))});
                cached = m_ReadViews.end() - 1;
            }
            return std::visit([&](const auto& owner)
                              { return BindView(prepared, view.pushOffsetBytes, owner); },
                              cached->owner);
        }

        std::optional<rhi::RhiError> PrepareView(const ViewBinding& view,
                                                 PreparedBindings& prepared)
        {
            using Kind = rhi::DescriptorKind;
            if (view.kind == Kind::SampledTexture)
            {
                const auto* access = Resolve(view.access, Usage::Sampled);
                if (!access || view.bytes != rhi::BufferRange{} || view.strideBytes != 0)
                {
                    return Invalid("sampled view requires a declared texture access");
                }
                m_Read[view.access.m_Access] = true;
                return BindReadView(view, prepared,
                                    [&]
                                    {
                                        return m_Device.CreateSampledTextureView(
                                            Texture(access->input.resource), Select(*access).mip,
                                            {});
                                    });
            }
            const bool writes = view.kind == Kind::StructuredBufferUav;
            const auto* access =
                Resolve(view.access, writes ? Usage::StructuredUav : Usage::ShaderResource);
            if (!access || !Declares(*access, view.bytes))
            {
                return Invalid("buffer view exceeds its declared access");
            }
            const auto buffer = Buffer(access->input.resource);
            if (writes)
            {
                if (!AddWrite(view.access, *access, view.bytes))
                {
                    return Invalid("unordered view overlaps an earlier write in this pass");
                }
                auto result =
                    m_Device.CreateStructuredBufferUav(buffer, view.bytes, view.strideBytes);
                if (auto* error = std::get_if<rhi::RhiError>(&result))
                {
                    return std::move(*error);
                }
                const auto& owner = prepared.uavOwners.emplace_back(std::get<0>(std::move(result)));
                return BindView(prepared, view.pushOffsetBytes, owner);
            }
            m_Read[view.access.m_Access] = true;
            if (view.kind == Kind::StructuredBufferSrv)
            {
                return BindReadView(view, prepared,
                                    [&]
                                    {
                                        return m_Device.CreateStructuredBufferSrv(
                                            buffer, view.bytes, view.strideBytes);
                                    });
            }
            if (view.kind == Kind::RawBufferSrv && view.strideBytes == 0)
            {
                return BindReadView(view, prepared, [&]
                                    { return m_Device.CreateRawBufferSrv(buffer, view.bytes); });
            }
            return Invalid("unsupported buffer view kind or stride");
        }

        std::optional<rhi::RhiError> PrepareFrozenViews(const FrozenConstantUse& use,
                                                        const ConstantBinding& constants,
                                                        const PlannedAccess& access,
                                                        PreparedBindings& prepared)
        {
            const auto& frozen = use.frozen.get();
            const auto resource = access.input.resource;
            const auto* owner = m_Imports[resource];
            if (!frozen.IsActive() || !owner || owner->m_Frozen.lock().get() != &frozen ||
                constants.bytes != frozen.m_Slice || owner != frozen.m_Owner ||
                m_Handles[resource] != frozen.m_Handle ||
                owner->GetSnapshot() != frozen.m_Snapshot ||
                std::ranges::any_of(access.sources,
                                    [](const auto& source) { return source.producer.has_value(); }))
            {
                return Invalid(
                    "frozen constant slice does not match its imported buffer and snapshot");
            }

            const auto count = std::min(use.views.size(), frozen.m_Views.size());
            for (size_t item = 0; item < count; ++item)
            {
                const auto& entry = use.views[item];
                const auto& view = entry.view.get();
                if (view.m_State != frozen.m_Views[item].m_State || !view.IsFrom(m_Device))
                {
                    return Invalid(std::format(
                        "frozen view item {} has a different descriptor or device", item));
                }
                const auto* read = Resolve(entry.access, Usage::ShaderResource);
                if (!read || !m_Imports[read->input.resource] ||
                    !Declares(*read, view.GetRange()) ||
                    Buffer(read->input.resource) != view.m_State->buffer)
                {
                    return Invalid(std::format("frozen view item {} does not match its imported "
                                               "shader-resource token and range",
                                               item));
                }
                // Identity also fixes the structured stride. Keep the original handle rather
                // than creating a new descriptor whose index would differ from the constants.
                prepared.descriptors.emplace_back(view.m_State->owner.GetHandle());
                m_Read[entry.access.m_Access] = true;
            }
            if (use.views.size() != frozen.m_Views.size())
            {
                return Invalid(std::format(
                    "frozen view item {} is {}", count,
                    use.views.size() < frozen.m_Views.size() ? "missing" : "unexpected"));
            }
            return {};
        }

        std::optional<rhi::RhiError>
        PrepareBindings(const ShaderBindings& bindings, PreparedBindings& prepared,
                        rhi::PipelineStage excluded = rhi::PipelineStage::None)
        {
            // A graphics pass may issue both kinds of draw. Check each command's bindings.
            const auto incompatible = [&](const auto& binding)
            {
                const auto* access = m_Plan.FindAccess(binding.access);
                return access && (access->use.stages & excluded) != rhi::PipelineStage::None;
            };
            if (excluded != rhi::PipelineStage::None &&
                ((bindings.constants && incompatible(*bindings.constants)) ||
                 std::ranges::any_of(bindings.views, incompatible) ||
                 (bindings.frozenConstants &&
                  std::ranges::any_of(bindings.frozenConstants->views, incompatible))))
            {
                return Invalid("shader read stage does not match the draw pipeline");
            }
            prepared.push.assign(bindings.push.begin(), bindings.push.end());
            if (bindings.frozenConstants && !bindings.constants)
            {
                return Invalid("frozen constant slice requires a constant-buffer token");
            }
            if (bindings.constants)
            {
                const auto& constants = *bindings.constants;
                const auto* access = Resolve(constants.access, Usage::ConstantBuffer);
                if (!access || !Declares(*access, constants.bytes))
                {
                    return Invalid(bindings.frozenConstants
                                       ? "frozen constant slice exceeds its declared access"
                                       : "constant range exceeds its declared access");
                }
                const auto* owner = m_Imports[access->input.resource];
                if (owner && owner->m_RequiresFrozenConstants && !bindings.frozenConstants)
                {
                    return Invalid("frozen constant slice requires its view manifest");
                }
                if (bindings.frozenConstants)
                {
                    if (auto error = PrepareFrozenViews(*bindings.frozenConstants, constants,
                                                        *access, prepared))
                    {
                        return error;
                    }
                }
                prepared.constants =
                    rhi::PassConstants{Buffer(access->input.resource), constants.bytes.offsetBytes,
                                       constants.bytes.sizeBytes};
                m_Read[constants.access.m_Access] = true;
            }
            for (const auto& view : bindings.views)
            {
                if (auto error = PrepareView(view, prepared))
                {
                    return error;
                }
            }
            for (const auto& sampler : bindings.samplers)
            {
                auto index = m_Device.GetBindlessIndex(sampler.sampler);
                if (auto* error = std::get_if<rhi::RhiError>(&index))
                {
                    return std::move(*error);
                }
                if (!prepared.WriteIndex(sampler.pushOffsetBytes, std::get<0>(index).GetValue()))
                {
                    return Invalid("sampler index does not have a unique aligned push-data slot");
                }
                prepared.descriptors.emplace_back(sampler.sampler);
            }
            return {};
        }

        std::variant<ExecutionBatch, rhi::RhiError, CaptureDiagnostic>
        SynchronizationError(const GraphDiagnostic& error) const
        {
            if (error.observationIndex)
            {
                const auto& capture = m_CapturePlan[*error.observationIndex];
                return CaptureDiagnostic{CaptureErrorCode::UnsupportedSynchronization,
                                         capture.requests.front(), capture.pass, capture.version,
                                         capture.range};
            }
            if (error.missingScope)
            {
                using Stage = rhi::PipelineStage;
                const auto mask = error.missingScope->stage;
                std::string stages;
                for (const auto& [flag, name] :
                     {std::pair{Stage::VertexShader, " Vertex"},
                      std::pair{Stage::MeshShader, " Mesh"},
                      std::pair{Stage::DrawIndirect, " DrawIndirect"},
                      std::pair{Stage::FragmentShader, " Fragment"},
                      std::pair{Stage::ComputeShader, " Compute"}, std::pair{Stage::Copy, " Copy"},
                      std::pair{Stage::Host, " Host"}})
                {
                    if ((mask & flag) != Stage::None)
                    {
                        stages += name;
                    }
                }
                return Invalid(std::format("resource {} lacks visibility for{}",
                                           error.requestedVersion->resource, stages));
            }
            return Invalid(std::format("cannot express synchronization for resource {}",
                                       error.requestedVersion->resource));
        }

        std::optional<rhi::RhiError> PrepareImports(std::span<const ImportBinding> imports,
                                                    const rhi::Queue& queue)
        {
            const auto resources = m_Plan.GetResources();
            const auto importedCount =
                std::ranges::count_if(resources, [](const PlannedResource& resource)
                                      { return resource.origin == ResourceOrigin::Imported; });
            if (imports.size() != static_cast<size_t>(importedCount))
            {
                return Invalid("imports must match the resources of the compiled graph");
            }

            m_Imports.resize(resources.size());
            m_Handles.resize(resources.size());
            for (const auto& binding : imports)
            {
                const auto index = binding.resource;
                auto& owner = binding.state.get();
                if (index >= resources.size() || m_Imports[index] ||
                    resources[index].origin != ResourceOrigin::Imported)
                {
                    return Invalid("recording requires one binding per imported resource");
                }
                const auto& resource = resources[index];
                const auto checkHandle = [&](auto handle) -> std::optional<rhi::RhiError>
                {
                    using Handle = decltype(handle);
                    const auto* compiled = std::get_if<Handle>(&m_Plan.m_ImportHandles[index]);
                    if (!compiled || *compiled != handle)
                    {
                        return Invalid("import handle differs from the declared resource");
                    }
                    auto desc = [&]
                    {
                        if constexpr (std::is_same_v<Handle, rhi::TextureHandle>)
                        {
                            return m_Device.GetTextureDesc(handle);
                        }
                        else
                        {
                            return m_Device.GetBufferDesc(handle);
                        }
                    }();
                    if (auto* error = std::get_if<rhi::RhiError>(&desc))
                    {
                        return std::move(*error);
                    }
                    if (!MatchesResourceSpec(resource.spec, std::get<0>(desc)))
                    {
                        return Invalid("physical resource does not match the plan specification");
                    }
                    return {};
                };
                if (auto error = std::visit(checkHandle, owner.m_Handle))
                {
                    return error;
                }
                auto snapshot = owner.m_Snapshot;
                NormalizeImportSnapshot(snapshot, resource);
                if (snapshot != resource.initial ||
                    (owner.m_LastUse && !queue.Owns(*owner.m_LastUse)))
                {
                    return Invalid("import is stale or its use belongs to another queue");
                }
                m_Imports[index] = &owner;
                m_Handles[index] = owner.m_Handle;
            }
            return {};
        }

        struct CaptureStorage
        {
            rhi::BufferImageLayout layout{};
            uint64_t requiredBytes = 0;
            CapturePool::Slot slot;
        };

        std::variant<std::monostate, rhi::RhiError, CaptureDiagnostic>
        ReserveCaptureSlots(std::vector<CaptureStorage>& storage)
        {
            const auto budgetExceeded = [](const PlannedCapture& capture)
            {
                return CaptureDiagnostic{CaptureErrorCode::BudgetExceeded, capture.requests.front(),
                                         capture.pass, capture.version, capture.range};
            };
            const auto budget = m_CapturePool->m_Budget;
            storage.reserve(m_CapturePlan.size());
            uint64_t remainingBytes = 0;
            for (const auto& capture : m_CapturePlan)
            {
                CaptureStorage required;
                if (const auto* buffer = std::get_if<rhi::BufferRange>(&capture.range))
                {
                    required.requiredBytes = buffer->sizeBytes;
                }
                else
                {
                    const auto& texture = std::get<rhi::TextureDesc>(
                        m_Plan.GetResources()[capture.version.resource].spec);
                    const auto& range = std::get<TextureRange>(capture.range);
                    auto footprint = m_Device.GetCopyFootprint(
                        texture, rhi::TextureSubresource{range.firstMip, range.firstLayer});
                    if (auto* error = std::get_if<rhi::RhiError>(&footprint))
                    {
                        return std::move(*error);
                    }
                    const auto copy = std::get<rhi::CopyFootprint>(footprint);
                    required.layout.rowPitchBytes = copy.rowPitchBytes;
                    required.requiredBytes = copy.sizeBytes;
                }
                if (storage.size() == budget.slots ||
                    required.requiredBytes > budget.bytes - remainingBytes)
                {
                    return budgetExceeded(capture);
                }
                remainingBytes += required.requiredBytes;
                storage.push_back(std::move(required));
            }

            for (size_t index = 0; index < storage.size(); ++index)
            {
                auto& required = storage[index];
                remainingBytes -= required.requiredBytes;
                auto slot = m_CapturePool->Acquire(required.requiredBytes, remainingBytes);
                if (auto* error = std::get_if<rhi::RhiError>(&slot))
                {
                    return std::move(*error);
                }
                if (const auto* code = std::get_if<CaptureErrorCode>(&slot))
                {
                    const auto& capture = m_CapturePlan[index];
                    return CaptureDiagnostic{
                        *code,         capture.requests.front(),
                        capture.pass,  capture.version,
                        capture.range, *code == CaptureErrorCode::BudgetExceeded};
                }
                required.slot = std::get<CapturePool::Slot>(std::move(slot));
            }
            return {};
        }

        std::optional<rhi::RhiError> PrepareAcquisition(rhi::Queue& queue)
        {
            const auto resources = m_Plan.GetResources();
            for (ResourceIndex index = 0; index < resources.size(); ++index)
            {
                const auto& resource = resources[index];
                if (resource.origin != ResourceOrigin::Acquired)
                {
                    continue;
                }
                if (!m_Image || m_AcquiredResource)
                {
                    return Invalid("window recording requires exactly one acquired image");
                }
                m_AcquiredResource = index;
                if (auto error = m_Swapchain->ValidateAcquiredImage(queue, *m_Image))
                {
                    return error;
                }
                const auto info = m_Swapchain->GetInfo();
                const auto& texture = std::get<rhi::TextureDesc>(resource.spec);
                if (texture.mipCount != 1 || texture.layerCount != 1 ||
                    texture.width != info.extent.width || texture.height != info.extent.height ||
                    texture.format != info.format ||
                    texture.usage != rhi::TextureUsage::ColorAttachment ||
                    !resource.initial.ranges.empty() || resource.initial.stateRevision ||
                    resource.initial.borrowedRange != WholeRange(resource))
                {
                    return Invalid("the acquired image does not match the compiled window target");
                }
                if (std::ranges::none_of(m_Plan.GetExports(),
                                         [index](const PlannedAccess& entry)
                                         {
                                             return entry.input.resource == index &&
                                                    entry.use.usage == Usage::Present;
                                         }))
                {
                    return Invalid("the window target must export Present");
                }
            }
            if (m_Image && !m_AcquiredResource)
            {
                return Invalid("the graph has no acquired window target");
            }
            return {};
        }

        std::optional<rhi::RhiError> PrepareTransients()
        {
            const auto resources = m_Plan.GetResources();
            m_TransientAccess.resize(resources.size());
            m_Leases.reserve(resources.size());
            for (ResourceIndex index = 0; index < resources.size(); ++index)
            {
                if (resources[index].origin != ResourceOrigin::Transient)
                {
                    continue;
                }
                if (!m_Pool || m_Pool->m_Device != &m_Device)
                {
                    return Invalid("transient resources require a pool for the recording device");
                }
                auto spec = resources[index];
                if (std::ranges::any_of(m_CapturePlan, [index](const PlannedCapture& capture)
                                        { return capture.version.resource == index; }))
                {
                    if (auto* texture = std::get_if<rhi::TextureDesc>(&spec.spec))
                    {
                        texture->usage = texture->usage | rhi::TextureUsage::CopySource;
                    }
                    else
                    {
                        auto& buffer = std::get<rhi::BufferDesc>(spec.spec);
                        buffer.usage = buffer.usage | rhi::BufferUsage::CopySource;
                    }
                }
                auto acquired = m_Pool->Acquire(spec);
                if (auto* error = std::get_if<rhi::RhiError>(&acquired))
                {
                    return std::move(*error);
                }
                auto* entry = std::get<TransientPool::Entry*>(acquired);
                m_Leases.push_back({index, entry, {}});
                m_Allocations.push_back(
                    {index, entry->id, std::move(spec.name), std::move(spec.spec)});
                m_TransientAccess[index] = entry->access;
                m_Handles[index] = std::visit([](const auto& owned) -> ImportedResource::Handle
                                              { return owned.GetHandle(); }, entry->physical);
            }
            return {};
        }

        std::optional<rhi::RhiError> PrepareCallbacks(std::span<const PassCallback> callbacks)
        {
            const auto passes = m_Plan.GetPasses();
            m_Callbacks.resize(passes.size());
            for (const auto& callback : callbacks)
            {
                const auto& pass = callback.pass;
                if (pass.m_Graph != m_Plan.m_GraphId || pass.m_Index >= passes.size() ||
                    m_Callbacks[pass.m_Index])
                {
                    return Invalid("callback does not name a unique pass in the plan");
                }
                const auto kind = passes[pass.m_Index].kind;
                if ((kind == PassKind::Graphics &&
                     !std::holds_alternative<GraphicsCallback>(callback.record)) ||
                    (kind == PassKind::Compute &&
                     !std::holds_alternative<ComputeCallback>(callback.record)) ||
                    (kind == PassKind::Copy &&
                     !std::holds_alternative<CopyCallback>(callback.record)) ||
                    !std::visit([](const auto& record) { return static_cast<bool>(record); },
                                callback.record))
                {
                    return Invalid("callback does not match its pass kind");
                }
                m_Callbacks[pass.m_Index] = &callback;
            }

            return {};
        }

        std::variant<std::vector<ExecutionBatch::StateUpdate>, rhi::RhiError>
        PrepareUpdates(const SynchronizationPlan& sync) const
        {
            std::vector<ExecutionBatch::StateUpdate> updates;
            const auto resources = m_Plan.GetResources();
            std::vector<bool> touched(resources.size());
            for (const auto& pass : m_Plan.GetPasses())
            {
                for (const auto& access : pass.accesses)
                {
                    touched[access.input.resource] = true;
                }
            }
            for (const auto& barrier : sync.barriers)
            {
                touched[barrier.resource] = true;
            }
            for (ResourceIndex resource = 0; resource < resources.size(); ++resource)
            {
                if (!touched[resource] || !m_Imports[resource])
                {
                    continue;
                }
                const auto& initial = resources[resource].initial;
                const auto& accesses = sync.finalAccess[resource];
                auto previousRevision = initial.stateRevision;
                for (const auto& piece : initial.ranges)
                {
                    previousRevision =
                        std::max(previousRevision, piece.contentRevision.value_or(0));
                }
                if (previousRevision == std::numeric_limits<uint64_t>::max())
                {
                    return Invalid("cannot advance the import revision");
                }
                ImportSnapshot snapshot{previousRevision + 1, initial.borrowedRange, {}};
                const auto& contents = m_Plan.GetFinalContents()[resource];
                for (const auto& access : accesses)
                {
                    const auto borrowed = Intersect(*initial.borrowedRange, access.range);
                    if (!borrowed)
                    {
                        continue;
                    }
                    const auto scope = access.last.value_or(rhi::AccessScope{});
                    std::vector<ResourceRange> undefined{*borrowed};
                    for (const auto& content : contents)
                    {
                        const auto overlap = Intersect(content.range, *borrowed);
                        if (!overlap)
                        {
                            continue;
                        }
                        snapshot.ranges.push_back(
                            {*overlap, content.importedRevision.value_or(snapshot.stateRevision),
                             access.layout, scope, access.gpu});
                        if (!access.layout)
                        {
                            continue;
                        }
                        std::vector<ResourceRange> remaining;
                        for (const auto& piece : undefined)
                        {
                            const auto intersection = Intersect(piece, *overlap);
                            if (intersection)
                            {
                                auto rest = Subtract(piece, *intersection);
                                remaining.insert(remaining.end(), rest.begin(), rest.end());
                            }
                            else
                            {
                                remaining.push_back(piece);
                            }
                        }
                        undefined = std::move(remaining);
                    }
                    if (access.layout || snapshot.ranges.empty())
                    {
                        for (const auto& piece : undefined)
                        {
                            snapshot.ranges.push_back(
                                {piece, {}, access.layout, scope, access.gpu});
                        }
                    }
                }
                std::ranges::sort(snapshot.ranges, RangeLess, &ImportedRange::range);
                updates.push_back({m_Imports[resource], std::move(snapshot)});
            }
            return updates;
        }

        void Execute()
        {
            const auto passes = m_Plan.GetPasses();
            auto* timing = m_Batch->m_Timing;
            std::span<const TimedPass> timed;
            if (timing)
            {
                m_Stage = RecordingStage::Timestamps;
                if (Fail(timing->Begin(List())))
                {
                    return;
                }
                timed = timing->result->plan.passes;
            }
            const auto writeBodyMarker = [&](uint32_t index)
            {
                m_Stage = RecordingStage::Timestamps;
                m_TimestampPass = m_Pass;
                if (Fail(List().WriteTimestamp(timing->result->recording, index)))
                {
                    return false;
                }
                m_TimestampPass.reset();
                m_Stage = RecordingStage::Pass;
                return true;
            };
            m_Stage = RecordingStage::Pass;
            size_t nextCapture = 0;
            for (m_Pass = 0; m_Pass < passes.size(); ++m_Pass)
            {
                if (auto error = RecordCaptures(PassBoundary::Before, nextCapture))
                {
                    static_cast<void>(Fail(std::move(error)));
                    return;
                }
                if (auto error = RecordBarriers(m_Pass))
                {
                    static_cast<void>(Fail(std::move(error)));
                    return;
                }

                const auto& pass = passes[m_Pass];
                m_Written.assign(pass.accesses.size(), {});
                m_TextureWritten.assign(pass.accesses.size(), false);
                m_Read.assign(pass.accesses.size(), false);
                const auto* callback = m_Callbacks[m_Pass];
                const bool measureBody = !timed.empty() && timed.front().pass == m_Pass;
                if (measureBody && !writeBodyMarker(timed.front().body.begin))
                {
                    return;
                }
                if (pass.kind == PassKind::Graphics)
                {
                    const auto attachment = [&](Usage use)
                    {
                        return std::ranges::find_if(pass.accesses, [&](const PlannedAccess& access)
                                                    { return access.use.usage == use; });
                    };
                    const auto color = attachment(Usage::ColorAttachment);
                    const auto depth = attachment(Usage::DepthAttachment);
                    using ColorTarget = decltype(rhi::RenderingDesc::color);
                    rhi::RenderingDesc rendering{
                        m_AcquiredResource == color->input.resource
                            ? ColorTarget{std::cref(*m_Batch->m_Image)}
                            : ColorTarget{rhi::TextureAttachment{Texture(color->input.resource),
                                                                 Select(*color)}},
                        {color->attachment->load, color->attachment->store,
                         color->attachment->clearColor},
                        {}};
                    if (depth != pass.accesses.end())
                    {
                        rendering.depth =
                            rhi::DepthAttachment{{Texture(depth->input.resource), Select(*depth)},
                                                 depth->attachment->load,
                                                 depth->attachment->store,
                                                 depth->attachment->clearDepth};
                    }
                    if (auto error = List().BeginRendering(rendering))
                    {
                        static_cast<void>(Fail(std::move(error)));
                        return;
                    }
                    if (callback)
                    {
                        GraphicsContext context(*this);
                        std::get<GraphicsCallback>(callback->record)(context);
                    }
                    if (!m_Batch->m_Recording->error)
                    {
                        static_cast<void>(Fail(List().EndRendering()));
                    }
                }
                else if (callback)
                {
                    if (pass.kind == PassKind::Compute)
                    {
                        ComputeContext context(*this);
                        std::get<ComputeCallback>(callback->record)(context);
                    }
                    else
                    {
                        CopyContext context(*this);
                        std::get<CopyCallback>(callback->record)(context);
                    }
                }
                if (measureBody && !m_Batch->m_Failure)
                {
                    if (!writeBodyMarker(timed.front().body.end))
                    {
                        return;
                    }
                    timed = timed.subspan(1);
                }
                // Commands hold their own references after these pass-local owners retire.
                m_ReadViews.clear();
                if (!m_Batch->m_Recording->error)
                {
                    static_cast<void>(Fail(CheckCoverage(pass)));
                }
                if (m_Batch->m_Recording->error)
                {
                    return;
                }
                m_Batch->m_Recording->run.passes.push_back(m_Pass);
                if (auto error = RecordCaptures(PassBoundary::After, nextCapture))
                {
                    static_cast<void>(Fail(std::move(error)));
                    return;
                }
            }
            m_Stage = RecordingStage::FinalBarriers;
            if (Fail(RecordBarriers({})) || !timing)
            {
                return;
            }
            m_Stage = RecordingStage::Timestamps;
            const auto& result = *timing->result;
            if (!Fail(List().WriteTimestamp(result.recording, result.plan.graph.end)))
            {
                static_cast<void>(Fail(List().EndTimestamps(result.recording)));
            }
        }

        static bool ReadFields(const ShaderBindings& bindings, const PreparedBindings& prepared,
                               RecordedShaderInputs& inputs)
        {
            const auto fields = bindings.inputLayout->fields;
            if (fields.empty() || fields.size() > prepared.push.size() / sizeof(uint32_t))
            {
                return false;
            }
            inputs.fields.reserve(fields.size());
            for (const auto& field : fields)
            {
                const auto offset = field.offsetBytes;
                if (field.name.empty() || offset % sizeof(uint32_t) ||
                    offset > prepared.push.size() - sizeof(uint32_t) ||
                    std::ranges::find(inputs.fields, field.name, &RecordedPushField::name) !=
                        inputs.fields.end())
                {
                    return false;
                }
                if (field.kind == PushFieldKind::Uint32)
                {
                    // Descriptor indices are device-local and never portable scalar evidence.
                    if (std::ranges::find(prepared.indexOffsets, offset) !=
                        prepared.indexOffsets.end())
                    {
                        return false;
                    }
                    uint32_t value;
                    std::memcpy(&value, prepared.push.data() + offset, sizeof(value));
                    inputs.fields.push_back({std::string(field.name), value});
                    continue;
                }
                const auto view =
                    std::ranges::find(bindings.views, offset, &ViewBinding::pushOffsetBytes);
                if (field.kind != PushFieldKind::View || view == bindings.views.end())
                {
                    return false;
                }
                inputs.fields.push_back(
                    {std::string(field.name), RecordedView{view->access.m_Access, view->kind,
                                                           view->bytes, view->strideBytes}});
            }
            return true;
        }

        void RecordShaderInputs(const ShaderBindings& bindings, const PreparedBindings& prepared)
        {
            const auto* layout = bindings.inputLayout;
            auto& run = m_Batch->m_Recording->run;
            if (!layout || run.inputStatus != ShaderInputStatus::Available)
            {
                return;
            }
            try
            {
                RecordedShaderInputs inputs{
                    run.commands.size() - 1, layout->programId, layout->variantId, {}};
                if (ReadFields(bindings, prepared, inputs))
                {
                    run.shaderInputs.push_back(std::move(inputs));
                    return;
                }
                run.inputStatus = ShaderInputStatus::InvalidLayout;
            }
            catch (const std::bad_alloc&)
            {
                run.inputStatus = ShaderInputStatus::OutOfMemory;
            }
            run.shaderInputs.clear();
        }

        void RecordBindings(RecordedCommand& command, const ShaderBindings& bindings)
        {
            if (bindings.constants)
            {
                command.accesses.push_back(bindings.constants->access.m_Access);
            }
            if (bindings.frozenConstants)
            {
                for (const auto& view : bindings.frozenConstants->views)
                {
                    command.accesses.push_back(view.access.m_Access);
                }
            }
            for (const auto& view : bindings.views)
            {
                command.accesses.push_back(view.access.m_Access);
            }
        }

        std::optional<rhi::RhiError> RecordCaptures(PassBoundary position, size_t& nextCapture)
        {
            constexpr rhi::AccessScope copyWrite{rhi::PipelineStage::Copy, rhi::Access::CopyWrite};
            constexpr rhi::AccessScope hostRead{rhi::PipelineStage::Host, rhi::Access::HostRead};
            // PlanCaptures sorts the tickets in the order Execute visits the pass boundaries.
            const auto boundary = std::pair{m_Pass, position};
            for (; nextCapture < m_Batch->m_Recording->captures.size(); ++nextCapture)
            {
                const auto index = nextCapture;
                auto& ticket = m_Batch->m_Recording->captures[index];
                const auto& capture = ticket.GetCapture();
                const auto scheduled = std::pair{capture.pass, capture.position};
                if (scheduled > boundary)
                {
                    break;
                }
                if (scheduled < boundary)
                {
                    continue;
                }
                const auto& barriers = m_Batch->m_Recording->sync.observations[index];
                for (const auto& barrier : barriers.beforeCopy)
                {
                    if (auto error = RecordBarrier(barrier, index))
                    {
                        return error;
                    }
                }
                const auto resource = capture.version.resource;
                const auto target = ticket.Buffer();
                auto copied = std::visit(
                    [&](const auto& range) -> std::variant<rhi::ReadbackRecord, rhi::RhiError>
                    {
                        if constexpr (std::is_same_v<std::decay_t<decltype(range)>,
                                                     rhi::BufferRange>)
                        {
                            return List().CopyBufferToReadback(
                                Buffer(resource), target, {range.offsetBytes, 0, range.sizeBytes});
                        }
                        else
                        {
                            return List().CopyTextureToBuffer(Texture(resource),
                                                              {range.firstMip, range.firstLayer},
                                                              target, ticket.m_Layout);
                        }
                    },
                    capture.range);
                if (auto* error = std::get_if<rhi::RhiError>(&copied))
                {
                    return std::move(*error);
                }
                ticket.m_Record = std::get<rhi::ReadbackRecord>(copied);
                if (auto error = EmitBarrier(target, copyWrite, hostRead))
                {
                    return error;
                }
                m_Batch->m_Recording->run.captures.push_back({index, capture, copyWrite, hostRead});
                for (const auto& barrier : barriers.afterCopy)
                {
                    if (auto error = RecordBarrier(barrier, index, true))
                    {
                        return error;
                    }
                }
            }
            return {};
        }

        // Count successful RHI calls, including host visibility barriers outside the sync plan.
        std::optional<rhi::RhiError> EmitBarrier(const auto&... args)
        {
            auto error = List().Barrier(args...);
            if (auto* counts = Counts(); counts && !error)
            {
                ++counts->barriers;
            }
            return error;
        }

        std::optional<rhi::RhiError> RecordBarrier(const PlannedBarrier& barrier,
                                                   std::optional<size_t> capture = {},
                                                   bool afterCopy = false)
        {
            std::optional<rhi::RhiError> error;
            if (barrier.texture)
            {
                const rhi::TextureTransition transition{barrier.texture->before,
                                                        barrier.texture->after, barrier.source,
                                                        barrier.destination};
                if (m_AcquiredResource == barrier.resource)
                {
                    error = EmitBarrier(*m_Batch->m_Image, transition);
                }
                else
                {
                    const auto& range = std::get<TextureRange>(barrier.physicalRange);
                    const rhi::TextureSubresourceRange subresources{
                        range.firstMip, range.mipCount, range.firstLayer, range.layerCount};
                    error = EmitBarrier(Texture(barrier.resource), subresources, transition);
                }
            }
            else
            {
                error = EmitBarrier(Buffer(barrier.resource), barrier.source, barrier.destination);
            }
            if (!error)
            {
                m_Batch->m_Recording->run.barriers.push_back({barrier, capture, afterCopy});
            }
            return error;
        }

        std::optional<rhi::RhiError> RecordBarriers(std::optional<PassIndex> before)
        {
            for (const auto& barrier : m_Batch->m_Recording->sync.barriers)
            {
                if (barrier.beforePass != before)
                {
                    continue;
                }
                if (auto error = RecordBarrier(barrier))
                {
                    return error;
                }
            }
            return {};
        }

        const PlannedAccess* Resolve(AccessToken token, Usage usage) const
        {
            if (token.m_Pass != m_Pass)
            {
                return nullptr;
            }
            const auto* access = m_Plan.FindAccess(token);
            return access && access->use.usage == usage ? access : nullptr;
        }

        bool AddWrite(AccessToken destination, const PlannedAccess& access, rhi::BufferRange bytes)
        {
            if (!Declares(access, bytes))
            {
                return false;
            }
            auto& recorded = m_Written[destination.m_Access];
            const auto after = std::ranges::lower_bound(recorded, bytes.offsetBytes, {},
                                                        &rhi::BufferRange::offsetBytes);
            if ((after != recorded.end() && BufferRangeEnd(bytes) > after->offsetBytes) ||
                (after != recorded.begin() &&
                 BufferRangeEnd(*std::prev(after)) > bytes.offsetBytes))
            {
                return false;
            }
            recorded.insert(after, bytes);
            return true;
        }

        std::optional<rhi::RhiError> CheckCoverage(const PlannedPass& pass) const
        {
            for (size_t index = 0; index < pass.accesses.size(); ++index)
            {
                const auto& access = pass.accesses[index];
                if (access.attachment)
                {
                    continue;
                }
                if (access.mode == AccessMode::Read && !m_Read[index])
                {
                    return Invalid("pass did not record a declared read");
                }
                if (!access.output)
                {
                    continue;
                }
                if (std::holds_alternative<TextureRange>(access.ranges.front()))
                {
                    if (!m_TextureWritten[index])
                    {
                        return Invalid("pass did not record its texture write");
                    }
                    continue;
                }
                const auto& writes = m_Written[index];
                if (writes.empty())
                {
                    return Invalid("pass did not record a declared write");
                }
                if (access.coverage == WriteCoverage::FullOverwrite)
                {
                    for (const auto& range : access.ranges)
                    {
                        const auto declared = std::get<rhi::BufferRange>(range);
                        if (!CoversBytes(writes, declared))
                        {
                            return Invalid("pass did not cover its full-overwrite declaration");
                        }
                    }
                }
            }
            return {};
        }

        std::optional<rhi::RhiError> ValidateReadback(ResourceIndex resource) const
        {
            if (std::ranges::find(m_Batch->m_Recording->readbacks, resource,
                                  &RecordedReadback::resource) !=
                m_Batch->m_Recording->readbacks.end())
            {
                return Invalid("one readback buffer supports one recorded copy per batch");
            }
            if (std::ranges::none_of(m_Plan.GetExports(),
                                     [&](const PlannedAccess& access)
                                     {
                                         return access.input.resource == resource &&
                                                access.use.usage == Usage::HostRead;
                                     }))
            {
                return Invalid("readback copy requires a host-read export");
            }
            return {};
        }

        std::optional<rhi::RhiError>
        RegisterReadback(ResourceIndex resource,
                         std::variant<rhi::ReadbackRecord, rhi::RhiError> copied)
        {
            if (auto* error = std::get_if<rhi::RhiError>(&copied))
            {
                return Fail(std::move(*error));
            }
            m_Batch->m_Recording->readbacks.push_back(
                {resource, Buffer(resource), std::get<rhi::ReadbackRecord>(copied)});
            return {};
        }

        void MarkFailure(rhi::RhiErrorKind kind) noexcept
        {
            m_Batch->m_CancelOnly = true;
            m_Batch->m_Failure = RecordingFailure{
                m_Stage, m_Stage == RecordingStage::Pass ? std::optional{m_Pass} : m_TimestampPass,
                kind};
            m_Batch->m_Recording->fallback->kind = kind;
        }

        void RecordException(const std::exception* exception) noexcept
        {
            if (m_Batch->m_Failure)
            {
                return;
            }
            MarkFailure(rhi::RhiErrorKind::InvalidUsage);
            if (exception)
            {
                try
                {
                    m_Batch->m_Recording->error =
                        Invalid(std::format("graph recording threw: {}", exception->what()));
                }
                catch (...)
                {
                    // The preallocated diagnostic and the original acquisition remain usable.
                }
            }
        }

        std::optional<rhi::RhiError> Fail(std::optional<rhi::RhiError> error)
        {
            if (error && !m_Batch->m_Failure)
            {
                MarkFailure(error->kind);
                m_Batch->m_Recording->error = std::move(error);
            }
            return m_Batch->m_Recording->error;
        }

        bool IsReadback(ResourceIndex index) const
        {
            const auto& buffer = std::get<rhi::BufferDesc>(m_Plan.GetResources()[index].spec);
            return buffer.memoryUsage == rhi::MemoryUsage::Readback;
        }

        rhi::BufferHandle Buffer(ResourceIndex index) const
        {
            return std::get<rhi::BufferHandle>(m_Handles[index]);
        }

        rhi::TextureHandle Texture(ResourceIndex index) const
        {
            return std::get<rhi::TextureHandle>(m_Handles[index]);
        }

        rhi::CommandList& List() const { return *m_Batch->m_List; }

        CommandCounts* Counts() const noexcept
        {
#if defined(ORIGO_DISABLE_PROFILING)
            return nullptr;
#else
            return m_Counts;
#endif
        }

        const ExecutionPlan& m_Plan;
        rhi::Device& m_Device;
        TransientPool* m_Pool;
        std::vector<ImportedResource*> m_Imports;
        std::vector<ImportedResource::Handle> m_Handles;
        std::vector<ExecutionBatch::Lease> m_Leases;
        std::vector<std::vector<FinalAccess>> m_TransientAccess;
        std::vector<const PassCallback*> m_Callbacks;
        CapturePool* m_CapturePool;
        std::vector<PlannedCapture> m_CapturePlan;
        std::vector<TransientAllocation> m_Allocations;
        rhi::Swapchain* m_Swapchain;
        rhi::AcquiredImage* m_Image;
        std::optional<ResourceIndex> m_AcquiredResource;
        ExecutionBatch* m_Batch = nullptr;
#if !defined(ORIGO_DISABLE_PROFILING)
        CommandCounts* m_Counts = nullptr;
#endif
        RecordingStage m_Stage = RecordingStage::Preamble;
        std::optional<PassIndex> m_TimestampPass;
        PassIndex m_Pass = 0;
        std::vector<ReadView> m_ReadViews;
        std::vector<std::vector<rhi::BufferRange>> m_Written;
        std::vector<bool> m_TextureWritten;
        std::vector<bool> m_Read;
    };
}

namespace origo::rendergraph
{
    void AddImportBinding(std::vector<ImportBinding>& bindings, ImportBinding binding)
    {
        if (std::ranges::none_of(bindings,
                                 [&](const ImportBinding& prior)
                                 {
                                     return prior.resource == binding.resource &&
                                            &prior.state.get() == &binding.state.get();
                                 }))
        {
            bindings.push_back(binding);
        }
    }

    std::optional<rhi::RhiError> GraphicsContext::Draw(AccessToken color,
                                                       rhi::GraphicsPipelineHandle pipeline,
                                                       const rhi::DrawArguments& arguments,
                                                       const ShaderBindings& bindings,
                                                       std::string_view name)
    {
        return m_Recorder.Draw(color, pipeline, arguments, bindings, name);
    }

    std::optional<rhi::RhiError>
    GraphicsContext::DrawMeshIndirect(AccessToken color, rhi::MeshPipelineHandle pipeline,
                                      AccessToken arguments, rhi::Viewport viewport,
                                      rhi::Scissor scissor, const ShaderBindings& bindings,
                                      std::string_view name)
    {
        return m_Recorder.DrawMeshIndirect(color, pipeline, arguments, viewport, scissor, bindings,
                                           name);
    }

    std::optional<rhi::RhiError> ComputeContext::Dispatch(rhi::ComputePipelineHandle pipeline,
                                                          std::array<uint32_t, 3> groups,
                                                          const ShaderBindings& bindings,
                                                          std::string_view name)
    {
        return m_Recorder.Dispatch(pipeline, groups, bindings, name);
    }

    std::optional<rhi::RhiError> CopyContext::CopyBuffer(AccessToken source,
                                                         AccessToken destination,
                                                         rhi::BufferCopyRegion region)
    {
        return m_Recorder.CopyBuffer(source, destination, region);
    }

    std::optional<rhi::RhiError> CopyContext::CopyTextureToReadback(AccessToken source,
                                                                    AccessToken destination,
                                                                    rhi::BufferImageLayout layout)
    {
        return m_Recorder.CopyTextureToReadback(source, destination, layout);
    }

    std::optional<rhi::RhiError> CopyContext::CopyBufferToTexture(AccessToken source,
                                                                  AccessToken destination,
                                                                  rhi::BufferImageLayout layout)
    {
        return m_Recorder.CopyBufferToTexture(source, destination, layout);
    }

    namespace
    {
        RecordingResult RecordGraph(const ExecutionPlan& plan, rhi::Device& device,
                                    rhi::Swapchain* swapchain, rhi::AcquiredImage* image,
                                    std::span<const ImportBinding> imports,
                                    std::span<const PassCallback> callbacks,
                                    const RecordingOptions& options)
        {
            if (options.timing)
            {
                options.timing->decision = {options.timing->mode};
            }
            if (options.skippedCapture)
            {
                options.skippedCapture->reset();
            }
            const auto record = [&](CapturePool* pool, std::span<const CaptureRequest> requests)
            {
                return detail::Recorder(plan, device, options.transients, pool, swapchain, image)
                    .Record(imports, callbacks, requests, options.preamble, options.observation,
                            options.timing, options.captureShaderInputs);
            };
            auto result = record(options.capturePool, options.captures);
            if (auto* error = std::get_if<CaptureDiagnostic>(&result);
                error && options.skippedCapture)
            {
                *options.skippedCapture = std::move(*error);
                return record(nullptr, {});
            }
            return result;
        }
    }

    RecordingResult RecordOffscreen(const ExecutionPlan& plan, rhi::Device& device,
                                    std::span<const ImportBinding> imports,
                                    std::span<const PassCallback> callbacks,
                                    const RecordingOptions& options)
    {
        return RecordGraph(plan, device, nullptr, nullptr, imports, callbacks, options);
    }

    RecordingResult RecordWindowed(const ExecutionPlan& plan, rhi::Device& device,
                                   rhi::Swapchain& swapchain, rhi::AcquiredImage&& image,
                                   std::span<const ImportBinding> imports,
                                   std::span<const PassCallback> callbacks,
                                   const RecordingOptions& options)
    {
        return RecordGraph(plan, device, &swapchain, &image, imports, callbacks, options);
    }

    std::variant<ExecutionBatch, rhi::RhiError>
    RecordOffscreen(const ExecutionPlan& plan, rhi::Device& device,
                    std::span<const ImportBinding> imports, std::span<const PassCallback> callbacks,
                    TransientPool* pool, const RecordPreamble& preamble,
                    ExecutionObservation* observation)
    {
        auto result = detail::Recorder(plan, device, pool)
                          .Record(imports, callbacks, {}, preamble, observation);
        if (auto* error = std::get_if<rhi::RhiError>(&result))
        {
            return std::move(*error);
        }
        return std::get<ExecutionBatch>(std::move(result));
    }

    std::variant<ExecutionBatch, rhi::RhiError, CaptureDiagnostic>
    RecordOffscreen(const ExecutionPlan& plan, rhi::Device& device,
                    std::span<const ImportBinding> imports, std::span<const PassCallback> callbacks,
                    TransientPool* pool, CapturePool& capturePool,
                    std::span<const CaptureRequest> requests, ExecutionObservation* observation)
    {
        return detail::Recorder(plan, device, pool, &capturePool)
            .Record(imports, callbacks, requests, {}, observation);
    }

    std::variant<ExecutionBatch, rhi::RhiError>
    RecordWindowed(const ExecutionPlan& plan, rhi::Device& device, rhi::Swapchain& swapchain,
                   rhi::AcquiredImage&& image, std::span<const ImportBinding> imports,
                   std::span<const PassCallback> callbacks, TransientPool* pool,
                   ExecutionObservation* observation)
    {
        auto result = detail::Recorder(plan, device, pool, nullptr, &swapchain, &image)
                          .Record(imports, callbacks, {}, {}, observation);
        if (auto* error = std::get_if<rhi::RhiError>(&result))
        {
            return std::move(*error);
        }
        return std::get<ExecutionBatch>(std::move(result));
    }

    std::variant<ExecutionBatch, rhi::RhiError, CaptureDiagnostic>
    RecordWindowed(const ExecutionPlan& plan, rhi::Device& device, rhi::Swapchain& swapchain,
                   rhi::AcquiredImage&& image, std::span<const ImportBinding> imports,
                   std::span<const PassCallback> callbacks, TransientPool* pool,
                   CapturePool& capturePool, std::span<const CaptureRequest> requests,
                   ExecutionObservation* observation)
    {
        return detail::Recorder(plan, device, pool, &capturePool, &swapchain, &image)
            .Record(imports, callbacks, requests, {}, observation);
    }
}
