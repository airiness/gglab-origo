#include <origo/rendergraph/Execution.h>

#include "ResourceRange.h"

#include <origo/rhi/Device.h>

#include <algorithm>
#include <exception>
#include <format>
#include <limits>

namespace origo::rendergraph::detail
{
    namespace
    {
        rhi::RhiError Invalid(std::string message)
        {
            return {"record graph", std::move(message), {}, rhi::RhiErrorKind::InvalidUsage};
        }

        bool Bindable(const PlannedResource& resource, const rhi::TextureDesc& actual)
        {
            const auto* spec = std::get_if<TextureSpec>(&resource.spec);
            return spec && spec->mipCount == 1 && spec->layerCount == 1 &&
                   spec->texture.width == actual.width && spec->texture.height == actual.height &&
                   spec->texture.format == actual.format && spec->texture.usage == actual.usage;
        }

        bool Bindable(const PlannedResource& resource, const rhi::BufferDesc& actual)
        {
            const auto* spec = std::get_if<rhi::BufferDesc>(&resource.spec);
            return spec && spec->sizeBytes == actual.sizeBytes && spec->usage == actual.usage &&
                   spec->memoryUsage == actual.memoryUsage;
        }

        uint64_t End(BufferRange range)
        {
            return range.offsetBytes + range.sizeBytes;
        }

        template <typename Range, typename Projection>
        bool CoversBytes(const Range& ranges, BufferRange wanted, Projection bytes)
        {
            if (wanted.sizeBytes == 0 ||
                wanted.offsetBytes > std::numeric_limits<uint64_t>::max() - wanted.sizeBytes)
            {
                return false;
            }
            auto cursor = wanted.offsetBytes;
            for (const auto& range : ranges)
            {
                const auto current = bytes(range);
                if (current.offsetBytes > cursor)
                {
                    return false;
                }
                cursor = std::max(cursor, End(current));
                if (cursor >= End(wanted))
                {
                    return true;
                }
            }
            return false;
        }

        bool Declares(const PlannedAccess& access, BufferRange bytes)
        {
            return std::holds_alternative<BufferRange>(access.ranges.front()) &&
                   CoversBytes(access.ranges, bytes, [](const ResourceRange& range)
                               { return std::get<BufferRange>(range); });
        }
    }

    class Recorder
    {
    public:
        Recorder(const Graph& graph, const ExecutionPlan& plan, rhi::Device& device)
            : m_Graph(graph), m_Plan(plan), m_Device(device)
        {
        }

        std::variant<ExecutionBatch, rhi::RhiError> Record(std::span<const ImportBinding> imports,
                                                           std::span<const PassCallback> callbacks)
        {
            auto syncResult = PlanSynchronization(m_Plan);
            if (const auto* error = std::get_if<GraphDiagnostic>(&syncResult))
            {
                return Invalid(std::format("cannot express synchronization for resource {}",
                                           error->requestedVersion->resource));
            }
            auto& sync = std::get<SynchronizationPlan>(syncResult);
            auto& queue = m_Device.GetGraphicsQueue();

            if (auto error = PrepareImports(imports, queue))
            {
                return std::move(*error);
            }
            if (auto error = PrepareCallbacks(callbacks))
            {
                return std::move(*error);
            }
            auto updates = PrepareUpdates(sync);
            if (auto* error = std::get_if<rhi::RhiError>(&updates))
            {
                return std::move(*error);
            }
            auto begun = queue.Begin();
            if (auto* error = std::get_if<rhi::RhiError>(&begun))
            {
                return std::move(*error);
            }
            ExecutionBatch batch(queue, std::get<rhi::CommandList>(std::move(begun)),
                                 std::move(sync));
            batch.m_Updates =
                std::get<std::vector<ExecutionBatch::StateUpdate>>(std::move(updates));
            m_Batch = &batch;
            try
            {
                Execute();
            }
            catch (const std::exception& error)
            {
                static_cast<void>(
                    Fail(Invalid(std::format("graph recording threw: {}", error.what()))));
            }
            catch (...)
            {
                static_cast<void>(Fail(Invalid("graph recording threw")));
            }
            return batch;
        }

        std::optional<rhi::RhiError> Draw(AccessToken token, rhi::GraphicsPipelineHandle pipeline,
                                          const rhi::DrawArguments& arguments)
        {
            if (m_Batch->m_Error)
            {
                return m_Batch->m_Error;
            }
            if (!Resolve(token, Usage::ColorAttachment))
            {
                return Fail(Invalid("draw requires the current pass's color attachment token"));
            }
            return Fail(List().Draw(pipeline, {}, arguments));
        }

        std::optional<rhi::RhiError> CopyBuffer(AccessToken source, AccessToken destination,
                                                rhi::BufferCopyRegion region)
        {
            if (m_Batch->m_Error)
            {
                return m_Batch->m_Error;
            }
            const auto* read = Resolve(source, Usage::CopySource);
            const auto* write = Resolve(destination, Usage::CopyDestination);
            const BufferRange input{region.sourceOffsetBytes, region.sizeBytes};
            const BufferRange output{region.destinationOffsetBytes, region.sizeBytes};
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
            m_Read[source.m_Access] = true;
            return {};
        }

        std::optional<rhi::RhiError> CopyTextureToReadback(AccessToken source,
                                                           AccessToken destination,
                                                           rhi::BufferImageLayout layout)
        {
            if (m_Batch->m_Error)
            {
                return m_Batch->m_Error;
            }
            const auto* read = Resolve(source, Usage::CopySource);
            const auto* write = Resolve(destination, Usage::CopyDestination);
            if (!read || !write || !std::holds_alternative<TextureRange>(read->ranges.front()) ||
                !std::holds_alternative<BufferRange>(write->ranges.front()) ||
                !IsReadback(write->input.resource))
            {
                return Fail(Invalid(
                    "texture readback requires the current pass's texture and readback tokens"));
            }
            if (auto error = ValidateReadback(write->input.resource))
            {
                return Fail(std::move(error));
            }

            const auto& desc =
                std::get<TextureSpec>(m_Plan.GetResources()[read->input.resource].spec).texture;
            constexpr uint64_t rgba8BytesPerTexel = 4;
            const auto rowBytes = rgba8BytesPerTexel * desc.width;
            for (uint64_t row = 0; row < desc.height; ++row)
            {
                const auto offset = row * layout.rowPitchBytes;
                if (offset > std::numeric_limits<uint64_t>::max() - layout.offsetBytes ||
                    !AddWrite(destination, *write, {layout.offsetBytes + offset, rowBytes}))
                {
                    return Fail(Invalid("texture readback rows exceed their declared destination"));
                }
            }
            auto result = List().CopyTextureToBuffer(Texture(read->input.resource),
                                                     Buffer(write->input.resource), layout);
            if (auto error = RegisterReadback(write->input.resource, std::move(result)))
            {
                return error;
            }
            m_Read[source.m_Access] = true;
            return {};
        }

    private:
        std::optional<rhi::RhiError> PrepareImports(std::span<const ImportBinding> imports,
                                                    const rhi::Queue& queue)
        {
            const auto resources = m_Plan.GetResources();
            if (m_Graph.m_Id != m_Plan.m_GraphId ||
                m_Graph.m_Resources.size() != resources.size() ||
                imports.size() != resources.size())
            {
                return Invalid("imports must match the resources of the compiled graph");
            }

            m_Imports.resize(resources.size());
            for (const auto& binding : imports)
            {
                const auto index = binding.resource;
                auto& owner = binding.state.get();
                if (index >= resources.size() || m_Imports[index] ||
                    resources[index].origin != ResourceOrigin::Imported)
                {
                    return Invalid(
                        "offscreen recording requires one imported binding per resource");
                }
                const auto& resource = resources[index];
                const auto checkHandle = [&](auto handle) -> std::optional<rhi::RhiError>
                {
                    using Handle = decltype(handle);
                    const auto* compiled =
                        std::get_if<Handle>(&m_Graph.m_Resources[index].identity);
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
                    if (!Bindable(resource, std::get<0>(desc)))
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
                if (!snapshot.borrowedRange)
                {
                    snapshot.borrowedRange = WholeRange(resource);
                }
                std::ranges::stable_sort(snapshot.ranges, RangeLess, &ImportedRange::range);
                if (snapshot != resource.initial ||
                    (owner.m_LastUse && !queue.Owns(*owner.m_LastUse)))
                {
                    return Invalid("import is stale or its use belongs to another queue");
                }
                m_Imports[index] = &owner;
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
                if (pass.m_Graph != m_Graph.m_Id || pass.m_Index >= passes.size() ||
                    m_Callbacks[pass.m_Index])
                {
                    return Invalid("callback does not name a unique pass in the plan");
                }
                const auto kind = passes[pass.m_Index].kind;
                if ((kind == PassKind::Graphics &&
                     !std::holds_alternative<GraphicsCallback>(callback.record)) ||
                    (kind == PassKind::Copy &&
                     !std::holds_alternative<CopyCallback>(callback.record)) ||
                    !std::visit([](const auto& record) { return static_cast<bool>(record); },
                                callback.record))
                {
                    return Invalid("callback does not match its pass kind");
                }
                m_Callbacks[pass.m_Index] = &callback;
            }

            for (const auto& pass : passes)
            {
                if (pass.kind == PassKind::Compute)
                {
                    return Invalid("offscreen recording supports graphics and copy passes");
                }
                if (pass.kind == PassKind::Graphics &&
                    (pass.accesses.size() != 1 ||
                     pass.accesses.front().use.usage != Usage::ColorAttachment ||
                     !pass.accesses.front().attachment ||
                     pass.accesses.front().attachment->load != AttachmentLoad::Clear ||
                     pass.accesses.front().attachment->store != AttachmentStore::Store))
                {
                    return Invalid("graphics recording requires one clear/store color attachment");
                }
                if (pass.kind == PassKind::Copy &&
                    std::ranges::any_of(pass.accesses,
                                        [](const PlannedAccess& access)
                                        {
                                            return access.output &&
                                                   std::holds_alternative<TextureRange>(
                                                       access.ranges.front());
                                        }))
                {
                    return Invalid("offscreen copy recording requires a buffer destination");
                }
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
                if (!touched[resource])
                {
                    continue;
                }
                const auto& initial = resources[resource].initial;
                const auto& access = sync.finalAccess[resource];
                auto previousRevision = initial.stateRevision;
                for (const auto& piece : initial.ranges)
                {
                    previousRevision =
                        std::max(previousRevision, piece.contentRevision.value_or(0));
                }
                if (access.scopes.size() != 1 ||
                    previousRevision == std::numeric_limits<uint64_t>::max())
                {
                    return Invalid("cannot publish the final access scope or revision");
                }
                ImportSnapshot snapshot{previousRevision + 1, initial.borrowedRange, {}};
                const auto scope = access.scopes.front();
                for (const auto& content : m_Plan.GetFinalContents()[resource])
                {
                    snapshot.ranges.push_back(
                        {content.range, content.importedRevision.value_or(snapshot.stateRevision),
                         access.layout, scope.stage, scope.access});
                }
                if (snapshot.ranges.empty())
                {
                    snapshot.ranges.push_back(
                        {*initial.borrowedRange, {}, access.layout, scope.stage, scope.access});
                }
                updates.push_back({m_Imports[resource], std::move(snapshot)});
            }
            return updates;
        }

        void Execute()
        {
            const auto passes = m_Plan.GetPasses();
            for (m_Pass = 0; m_Pass < passes.size(); ++m_Pass)
            {
                if (auto error = RecordBarriers(m_Pass))
                {
                    static_cast<void>(Fail(std::move(error)));
                    return;
                }

                const auto& pass = passes[m_Pass];
                m_Written.assign(pass.accesses.size(), {});
                m_Read.assign(pass.accesses.size(), false);
                const auto* callback = m_Callbacks[m_Pass];
                if (pass.kind == PassKind::Graphics)
                {
                    const auto& access = pass.accesses.front();
                    if (auto error = List().BeginRendering(Texture(access.input.resource),
                                                           access.attachment->clearColor))
                    {
                        static_cast<void>(Fail(std::move(error)));
                        return;
                    }
                    if (callback)
                    {
                        GraphicsContext context(*this);
                        std::get<GraphicsCallback>(callback->record)(context);
                    }
                    if (!m_Batch->m_Error)
                    {
                        static_cast<void>(Fail(List().EndRendering()));
                    }
                }
                else
                {
                    if (callback)
                    {
                        CopyContext context(*this);
                        std::get<CopyCallback>(callback->record)(context);
                    }
                    if (!m_Batch->m_Error)
                    {
                        static_cast<void>(Fail(CheckCopyCoverage(pass)));
                    }
                }
                if (m_Batch->m_Error)
                {
                    return;
                }
            }
            static_cast<void>(Fail(RecordBarriers({})));
        }

        std::optional<rhi::RhiError> RecordBarriers(std::optional<PassIndex> before)
        {
            for (const auto& barrier : m_Batch->m_Sync.barriers)
            {
                if (barrier.beforePass != before)
                {
                    continue;
                }
                auto error = barrier.texture
                                 ? List().Barrier(Texture(barrier.resource), *barrier.texture)
                                 : List().Barrier(Buffer(barrier.resource), barrier.source,
                                                  barrier.destination);
                if (error)
                {
                    return error;
                }
            }
            return {};
        }

        const PlannedAccess* Resolve(AccessToken token, Usage usage) const
        {
            const auto& accesses = m_Plan.GetPasses()[m_Pass].accesses;
            if (token.m_Graph != m_Plan.m_GraphId || token.m_Pass != m_Pass ||
                token.m_Access >= accesses.size() || accesses[token.m_Access].use.usage != usage)
            {
                return nullptr;
            }
            return &accesses[token.m_Access];
        }

        bool AddWrite(AccessToken destination, const PlannedAccess& access, BufferRange bytes)
        {
            if (!Declares(access, bytes))
            {
                return false;
            }
            auto& recorded = m_Written[destination.m_Access];
            const auto after = std::ranges::lower_bound(recorded, bytes.offsetBytes, {},
                                                        &BufferRange::offsetBytes);
            if ((after != recorded.end() && End(bytes) > after->offsetBytes) ||
                (after != recorded.begin() && End(*std::prev(after)) > bytes.offsetBytes))
            {
                return false;
            }
            recorded.insert(after, bytes);
            return true;
        }

        std::optional<rhi::RhiError> CheckCopyCoverage(const PlannedPass& pass) const
        {
            for (size_t index = 0; index < pass.accesses.size(); ++index)
            {
                const auto& access = pass.accesses[index];
                if (access.mode == AccessMode::Read && !m_Read[index])
                {
                    return Invalid("copy pass did not record a declared source");
                }
                if (!access.output)
                {
                    continue;
                }
                const auto& writes = m_Written[index];
                if (writes.empty())
                {
                    return Invalid("copy pass did not record a declared destination");
                }
                if (access.coverage == WriteCoverage::FullOverwrite)
                {
                    for (const auto& range : access.ranges)
                    {
                        const auto declared = std::get<BufferRange>(range);
                        if (!CoversBytes(writes, declared, std::identity{}))
                        {
                            return Invalid(
                                "copy pass did not cover its full-overwrite declaration");
                        }
                    }
                }
            }
            return {};
        }

        std::optional<rhi::RhiError> ValidateReadback(ResourceIndex resource) const
        {
            if (std::ranges::find(m_Batch->m_Readbacks, resource, &RecordedReadback::resource) !=
                m_Batch->m_Readbacks.end())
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
            m_Batch->m_Readbacks.push_back(
                {resource, Buffer(resource), std::get<rhi::ReadbackRecord>(copied)});
            return {};
        }

        std::optional<rhi::RhiError> Fail(std::optional<rhi::RhiError> error)
        {
            if (error && !m_Batch->m_Error)
            {
                m_Batch->m_Error = std::move(error);
                m_Batch->m_CancelOnly = true;
            }
            return m_Batch->m_Error;
        }

        bool IsReadback(ResourceIndex index) const
        {
            const auto& buffer = std::get<rhi::BufferDesc>(m_Plan.GetResources()[index].spec);
            return buffer.memoryUsage == rhi::MemoryUsage::Readback;
        }

        rhi::BufferHandle Buffer(ResourceIndex index) const
        {
            return std::get<rhi::BufferHandle>(m_Imports[index]->m_Handle);
        }

        rhi::TextureHandle Texture(ResourceIndex index) const
        {
            return std::get<rhi::TextureHandle>(m_Imports[index]->m_Handle);
        }

        rhi::CommandList& List() const { return *m_Batch->m_List; }

        const Graph& m_Graph;
        const ExecutionPlan& m_Plan;
        rhi::Device& m_Device;
        std::vector<ImportedResource*> m_Imports;
        std::vector<const PassCallback*> m_Callbacks;
        ExecutionBatch* m_Batch = nullptr;
        PassIndex m_Pass = 0;
        std::vector<std::vector<BufferRange>> m_Written;
        std::vector<bool> m_Read;
    };
}

namespace origo::rendergraph
{
    std::optional<rhi::RhiError> GraphicsContext::Draw(AccessToken color,
                                                       rhi::GraphicsPipelineHandle pipeline,
                                                       const rhi::DrawArguments& arguments)
    {
        return m_Recorder.Draw(color, pipeline, arguments);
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

    std::variant<ExecutionBatch, rhi::RhiError>
    RecordOffscreen(const Graph& graph, const ExecutionPlan& plan, rhi::Device& device,
                    std::span<const ImportBinding> imports, std::span<const PassCallback> callbacks)
    {
        return detail::Recorder(graph, plan, device).Record(imports, callbacks);
    }
}
