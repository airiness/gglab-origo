#include "SceneSessionImpl.h"

#include <origo/core/DevAssert.h>
#include <origo/rhi/Device.h>

#include <cstring>

namespace origo::render
{
    namespace
    {
        SceneSessionError MakeError(const SceneError& error)
        {
            auto kind = SceneSessionErrorKind::InvalidWork;
            if (error.kind == SceneErrorKind::ExecutionUnknown)
            {
                kind = SceneSessionErrorKind::Terminal;
            }
            else if (error.kind == SceneErrorKind::InUse)
            {
                kind = SceneSessionErrorKind::Retry;
            }
            return {kind, error};
        }

        SceneSessionError MakeError(rhi::RhiError error,
                                    SceneSessionErrorKind kind = SceneSessionErrorKind::InvalidWork)
        {
            if (error.kind == rhi::RhiErrorKind::DeviceLost ||
                error.kind == rhi::RhiErrorKind::ExecutionUnknown)
            {
                kind = SceneSessionErrorKind::Terminal;
            }
            else if (error.kind == rhi::RhiErrorKind::OutOfDescriptors)
            {
                kind = SceneSessionErrorKind::Retry;
            }
            return {kind, std::move(error)};
        }

        SceneSessionError MakeError(rendergraph::SubmitNotEnqueued rejected)
        {
            return MakeError(std::move(rejected.error), SceneSessionErrorKind::Retry);
        }

        SceneSessionError MakeError(const SceneResidencyError& error)
        {
            return {error.reason == SceneResidencyFailure::Retry
                        ? SceneSessionErrorKind::Retry
                        : SceneSessionErrorKind::InvalidWork,
                    error};
        }

        SceneSessionError MakeError(const SceneDescriptorCapacityError& error)
        {
            return {SceneSessionErrorKind::InvalidWork, error};
        }

        SceneSessionError MakeError(const detail::SceneStorageError& error)
        {
            const auto field = error.boundary == detail::SceneStorageBoundary::Dispatch
                                   ? "maxDispatchGroupsX"
                                   : "storage";
            return MakeError({SceneErrorKind::OutOfCapacity, "allocate scene tables", field});
        }

        SceneSessionError MakeError(const rendergraph::GraphDiagnostic& error)
        {
            return {SceneSessionErrorKind::InvalidWork, error};
        }

        SceneSessionError MakeError(const rendergraph::CaptureDiagnostic& error)
        {
            return {SceneSessionErrorKind::InvalidWork, error};
        }

        uint64_t JoinWords(uint32_t low, uint32_t high)
        {
            return uint64_t{low} | (uint64_t{high} << 32);
        }

        glm::vec4 ToVector(const shader::SharedVector<float, 4>& value)
        {
            const auto& v = value.components;
            return {v[0], v[1], v[2], v[3]};
        }
    }

    SceneSession::Impl::Impl(rhi::Device& device, RenderScene::Impl& scene,
                             std::unique_ptr<detail::SceneGpu> gpu)
        : device(device), scene(scene), gpu(std::move(gpu))
    {
    }

    SceneSession::SceneSession(std::unique_ptr<Impl> impl) : m_Impl(std::move(impl))
    {
    }

    SceneSession::~SceneSession()
    {
        ORIGO_DEV_ASSERT(m_Impl->closed || (!m_Impl->published && !m_Impl->fault &&
                                            !m_Impl->gpu->HasPendingPublishCancellation() &&
                                            !m_Impl->gpu->GetPendingCompletion()));
    }

    std::variant<std::unique_ptr<SceneSession>, SceneSessionError>
    SceneSession::Create(rhi::Device& device, RenderScene& scene,
                         const SceneShaderArtifacts& shaders, uint64_t geometryStorageBytes)
    {
        return std::visit(
            [&](auto result) -> std::variant<std::unique_ptr<SceneSession>, SceneSessionError>
            {
                if constexpr (std::is_same_v<decltype(result), std::unique_ptr<detail::SceneGpu>>)
                {
                    return std::unique_ptr<SceneSession>(new SceneSession(
                        std::make_unique<Impl>(device, *scene.m_Impl, std::move(result))));
                }
                else
                {
                    return MakeError(std::move(result));
                }
            },
            detail::SceneGpu::Create(scene, device, shaders, geometryStorageBytes));
    }

    SceneSessionState SceneSession::GetState() const
    {
        const auto& impl = *m_Impl;
        return {impl.scene.id, impl.scene.acceptedRevision,
                impl.published ? std::optional{impl.published->revision} : std::nullopt,
                impl.published ? impl.published->sequence : 0};
    }

    std::variant<ScenePublishReceipt, SceneSessionError>
    SceneSession::Publish(std::span<const SceneProbeRequest> probes, bool includeGraphDiagnostics)
    {
        return PublishInternal(probes, includeGraphDiagnostics, nullptr, nullptr);
    }

    std::variant<SceneViewReceipt, SceneSessionError>
    SceneSession::SubmitView(const SceneViewDesc& view, std::span<const SceneProbeRequest> probes,
                             bool includeGraphDiagnostics)
    {
        std::optional<SceneViewReceipt> rendered;
        auto published = PublishInternal(probes, includeGraphDiagnostics, &view, &rendered);
        if (auto* error = std::get_if<SceneSessionError>(&published))
        {
            return std::move(*error);
        }
        ORIGO_DEV_ASSERT(rendered);
        return std::move(*rendered);
    }

    std::variant<SceneCompositeResult, SceneSessionError>
    SceneSession::AddCompositePass(rendergraph::Graph& graph,
                                   std::vector<rendergraph::ImportBinding>& imports,
                                   std::vector<rendergraph::PassCallback>& callbacks,
                                   SceneColor& color, const SceneOutputTarget& target)
    {
        auto* raster = m_Impl->gpu->GetRaster();
        if (!raster || m_Impl->closing)
        {
            return MakeError({SceneErrorKind::InvalidScene, "add scene composite", "session"});
        }
        auto result = raster->AddCompositePass(graph, imports, callbacks, color, target);
        if (const auto* error = std::get_if<SceneError>(&result))
        {
            return MakeError(*error);
        }
        return std::get<SceneCompositeResult>(result);
    }

    std::variant<ScenePublishReceipt, SceneSessionError>
    SceneSession::PublishInternal(std::span<const SceneProbeRequest> probes,
                                  bool includeGraphDiagnostics, const SceneViewDesc* view,
                                  std::optional<SceneViewReceipt>* rendered)
    {
        auto& impl = *m_Impl;
        if (impl.fault)
        {
            return *impl.fault;
        }
        constexpr auto operation = "publish scene";
        if (impl.closing)
        {
            return MakeError({SceneErrorKind::InvalidScene, operation, "closing"});
        }
        if (probes.size() > Impl::kProbeLimit)
        {
            return MakeError({SceneErrorKind::OutOfCapacity, operation, "probes"});
        }

        std::array<detail::SceneProbeQuery, Impl::kProbeLimit> queries{};
        std::array<Impl::ProbeIdentity, Impl::kProbeLimit> identities{};
        for (size_t index = 0; index < probes.size(); ++index)
        {
            const auto request = probes[index];
            if (auto error = RenderScene::Impl::ValidateId(&impl.scene, request.instance,
                                                           &RenderScene::Impl::instances, operation,
                                                           "probeInstance"))
            {
                return SceneSessionError{SceneSessionErrorKind::InvalidWork, *error, index};
            }
            const auto slot = request.instance.GetSlot();
            const auto& instance = *impl.scene.instances[slot].value;
            if (request.sectionIndex >= instance.sections.size())
            {
                return SceneSessionError{SceneSessionErrorKind::InvalidWork,
                                         SceneError{SceneErrorKind::InvalidSection, operation,
                                                    "probeSection", request.instance,
                                                    request.sectionIndex},
                                         index};
            }
            queries[index] = {slot, request.sectionIndex};
            identities[index] = {request, instance.geometry,
                                 instance.sections[request.sectionIndex].material};
        }

        const bool budgetFull = impl.probes.size() == Impl::kProbeGroups;
        const auto probeCount = budgetFull ? 0 : probes.size();
        const auto probeStatus = probes.empty() ? SceneProbeStatus::None
                                 : budgetFull   ? SceneProbeStatus::BudgetFull
                                                : SceneProbeStatus::Submitted;
        // Allocate the record before submit so successful GPU work always has an owner.
        std::list<Impl::ProbeGroup> prepared;
        if (probeCount)
        {
            prepared.emplace_back(Impl::ProbeGroup{{}, identities, probeCount, {}});
        }

        return std::visit(
            [&](auto result) -> std::variant<ScenePublishReceipt, SceneSessionError>
            {
                if constexpr (std::is_same_v<decltype(result), detail::SceneSubmission>)
                {
                    const ScenePublishReceipt receipt{
                        impl.scene.id,   result.revision,
                        result.sequence, result.point,
                        result.uploads,  result.uploadBytes,
                        probeStatus,     std::move(result.graphDiagnostics)};
                    impl.published = receipt;
                    if (!prepared.empty())
                    {
                        prepared.front().publication = receipt;
                        auto& readbacks = prepared.front().readbacks;
                        readbacks.buffers.swap(result.data->probes.buffers);
                        readbacks.records.swap(result.data->probes.records);
                        impl.probes.splice(impl.probes.end(), prepared);
                    }
                    if (rendered)
                    {
                        ORIGO_DEV_ASSERT(result.color);
                        rendered->emplace(SceneViewReceipt{
                            receipt, SceneColor(std::move(result.color)), result.raster});
                    }
                    return receipt;
                }
                else
                {
                    auto error = MakeError(std::move(result));
                    if (error.kind == SceneSessionErrorKind::Terminal)
                    {
                        impl.fault = std::move(error);
                        impl.SettleFault();
                        return *impl.fault;
                    }
                    if (impl.gpu->HasPendingPublishCancellation())
                    {
                        error.kind = SceneSessionErrorKind::CancellationPending;
                    }
                    return error;
                }
            },
            impl.gpu->Publish(std::span(queries).first(probeCount), includeGraphDiagnostics, view));
    }

    SceneSettlement SceneSession::Impl::Report(std::optional<SceneSessionError> diagnostic) const
    {
        return {gpu->HasPendingPublishCancellation(), !probes.empty(),
                fault ? std::nullopt : gpu->GetPendingCompletion(),
                fault ? fault : std::move(diagnostic)};
    }

    void SceneSession::Impl::SettleFault()
    {
        closing = true;
        if (closed)
        {
            return;
        }
        gpu->QuarantinePublication();
        // A latched device fault consumes the pending list through the graph's fault path.
        static_cast<void>(gpu->AdvancePublishCancellation());
        if (!gpu->Close())
        {
            probes.clear();
            closed = true;
        }
    }

    SceneSettlement SceneSession::Impl::Advance()
    {
        if (fault)
        {
            SettleFault();
        }
        if (closing && (closed || fault))
        {
            return Report();
        }

        std::optional<SceneSessionError> diagnostic;
        if (auto cancelled = gpu->AdvancePublishCancellation())
        {
            auto error = MakeError(std::move(*cancelled));
            if (error.kind == SceneSessionErrorKind::Terminal)
            {
                fault = std::move(error);
                SettleFault();
                return Report();
            }
            error.kind = SceneSessionErrorKind::CancellationPending;
            diagnostic = std::move(error);
        }

        std::visit(
            [&](auto result)
            {
                if constexpr (!std::is_same_v<decltype(result), std::monostate>)
                {
                    auto error = MakeError(std::move(result));
                    if (error.kind == SceneSessionErrorKind::Terminal)
                    {
                        fault = std::move(error);
                        SettleFault();
                    }
                    else if (!diagnostic)
                    {
                        error.kind = SceneSessionErrorKind::Retry;
                        diagnostic = std::move(error);
                    }
                }
            },
            gpu->CollectCompleted());
        return Report(std::move(diagnostic));
    }

    std::variant<SceneProbeValue, SceneSessionError>
    SceneSession::Impl::ReadProbe(const ProbeGroup& group, size_t index) const
    {
        const auto invalid = [&](std::string_view field)
        {
            return SceneSessionError{
                SceneSessionErrorKind::InvalidWork,
                SceneError{SceneErrorKind::InvalidScene, "read scene probe", field}, index};
        };
        const auto& reads = group.readbacks;
        if (reads.records.size() != group.count || reads.buffers.size() != group.count ||
            reads.records[index].buffer != reads.buffers[index].GetHandle())
        {
            return invalid("readbackRecord");
        }
        const auto& record = reads.records[index];
        auto mapped = device.MapReadback(record.buffer, record.record);
        if (auto* failure = std::get_if<rhi::RhiError>(&mapped))
        {
            auto error = MakeError(std::move(*failure));
            error.queryIndex = index;
            return error;
        }

        const auto bytes = std::get<rhi::ReadbackBufferMapping>(mapped).GetBytes();
        SceneAbi::ProbeResult data;
        if (bytes.size() != sizeof(data))
        {
            return invalid("readbackSize");
        }
        std::memcpy(&data, bytes.data(), sizeof(data));
        const auto& identity = group.identities[index];
        const auto instance = identity.request.instance;
        if (JoinWords(data.revisionLow, data.revisionHigh) != group.publication->revision ||
            JoinWords(data.serialLow, data.serialHigh) != group.publication->sequence ||
            data.valid != 1 || data.instanceSlot != instance.GetSlot() ||
            data.instanceGeneration != instance.GetGeneration() ||
            data.geometrySlot != identity.geometry.GetSlot() ||
            data.geometryGeneration != identity.geometry.GetGeneration() ||
            data.materialSlot != identity.material.GetSlot() ||
            data.materialGeneration != identity.material.GetGeneration())
        {
            return invalid("publicationIdentity");
        }
        return SceneProbeValue{identity.geometry, identity.material, data.flags,
                               ToVector(data.baseColor), ToVector(data.transformedPoint)};
    }

    bool SceneProbeValue::IsRasterEnabled() const
    {
        return (instanceFlags & SceneAbi::kRasterEnabled) != 0;
    }

    ScenePollResult SceneSession::Poll()
    {
        auto& impl = *m_Impl;
        ScenePollResult result{impl.Advance(), {}};
        const auto ready = [&impl]
        {
            return !impl.probes.empty() && impl.probes.front().publication->point.GetValue() <=
                                               impl.gpu->GetCompletedValue();
        };
        if (impl.fault || !ready())
        {
            return result;
        }
        result.probes.reserve(Impl::kProbeGroups * Impl::kProbeLimit);
        while (ready())
        {
            const auto& group = impl.probes.front();
            for (size_t index = 0; index < group.count; ++index)
            {
                auto value = impl.ReadProbe(group, index);
                auto* error = std::get_if<SceneSessionError>(&value);
                if (error && error->kind == SceneSessionErrorKind::Terminal)
                {
                    impl.fault = std::move(*error);
                    impl.SettleFault();
                    result.settlement = impl.Report();
                    return result;
                }
                result.probes.push_back(
                    {*group.publication, group.identities[index].request, std::move(value)});
            }
            impl.probes.pop_front();
        }
        result.settlement.probesPending = !impl.probes.empty();
        return result;
    }

    SceneCloseResult SceneSession::Close()
    {
        auto& impl = *m_Impl;
        impl.closing = true;
        auto progress = impl.Advance();
        if (impl.fault)
        {
            return {SceneCloseStatus::Faulted, std::move(progress), impl.closed};
        }
        if (!impl.closed && !progress.cancellationPending && !progress.pendingPoint &&
            !progress.probesPending)
        {
            if (auto error = impl.gpu->Close())
            {
                progress.diagnostic = MakeError(*error);
            }
            else
            {
                impl.closed = true;
            }
        }
        return {impl.closed ? SceneCloseStatus::Closed : SceneCloseStatus::Pending,
                std::move(progress), impl.closed};
    }
}
