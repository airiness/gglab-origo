#include "SceneSessionImpl.h"

#include "SceneDeviceError.h"

#include <origo/core/DevAssert.h>
#include <origo/rhi/Device.h>

#include <cstring>
#include <stdexcept>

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
            if (detail::RequiresQuarantine(error))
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

        SceneSessionError MakeError(const GeometryWorkBudgetError& error)
        {
            return {SceneSessionErrorKind::InvalidWork, error};
        }

        SceneSessionError MakeError(const GeometryWorkError& error)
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
                             std::unique_ptr<detail::SceneGpu> gpu, GeometryWorkBudget budget)
        : device(device), scene(scene), gpu(std::move(gpu)), geometryWork(budget)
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
                         const SceneShaderArtifacts& shaders, uint64_t geometryStorageBytes,
                         GeometryWorkBudget workBudget)
    {
        return std::visit(
            [&](auto result) -> std::variant<std::unique_ptr<SceneSession>, SceneSessionError>
            {
                if constexpr (std::is_same_v<decltype(result), std::unique_ptr<detail::SceneGpu>>)
                {
                    return std::unique_ptr<SceneSession>(new SceneSession(std::make_unique<Impl>(
                        device, *scene.m_Impl, std::move(result), workBudget)));
                }
                else
                {
                    return MakeError(std::move(result));
                }
            },
            detail::SceneGpu::Create(scene, device, shaders, geometryStorageBytes));
    }

    GeometryWorkAvailability SceneSession::InspectGeometryWork(const SceneViewDesc& view,
                                                               GeometryWorkRequest request) const
    {
        const auto& ledger = m_Impl->geometryWork;
        const bool detailed = request.inspection == GeometryWorkInspection::Detailed;
        if (m_Impl->closed || m_Impl->closing || m_Impl->fault ||
            (!detailed && request.inspection != GeometryWorkInspection::Statistics))
        {
            return ledger.Inspect(nullptr);
        }
        auto programs = m_Impl->gpu->GetWorkPrograms(request.inspection);
        if (!programs.compact || (detailed && (!programs.fixed || !programs.consumer)))
        {
            return ledger.Inspect(nullptr, WorkAdmission::NotLoaded);
        }
        const SceneViewRequest input{.view = view, .geometryWork = request};
        const auto plan = m_Impl->PlanView({input, std::move(programs)});
        const auto* planned = std::get_if<detail::SceneGpuView>(&plan);
        return ledger.Inspect(planned ? &planned->work->plan : nullptr);
    }

    SceneSessionState SceneSession::GetState() const
    {
        const auto& impl = *m_Impl;
        return {impl.scene.id, impl.scene.acceptedRevision,
                impl.published ? std::optional{impl.published->revision} : std::nullopt,
                impl.published ? impl.published->sequence : 0};
    }

    std::variant<ScenePublishReceipt, SceneSessionError>
    SceneSession::Publish(std::span<const SceneProbeRequest> probes, bool includeGraphDiagnostics,
                          SceneExecution* execution)
    {
        if (execution)
        {
            execution->graph.Reset();
            if (execution->timing)
            {
                execution->timing->decision = {execution->timing->mode};
            }
        }
        auto result = m_Impl->Publish(probes, includeGraphDiagnostics, {}, execution);
        if (auto* error = std::get_if<SceneSessionError>(&result))
        {
            return std::move(*error);
        }
        return std::get<ScenePublishReceipt>(std::move(result));
    }

    std::variant<SceneViewReceipt, SceneSessionError>
    SceneSession::SubmitView(const SceneViewRequest& request, SceneExecution* execution)
    {
        if (execution)
        {
            execution->graph.Reset();
            if (execution->timing)
            {
                execution->timing->decision = {execution->timing->mode};
            }
        }
        if (!request.geometryWork && !request.mesh)
        {
            return m_Impl->SubmitView(request, {}, execution);
        }
        const auto inspection = request.geometryWork ? request.geometryWork->inspection
                                                     : GeometryWorkInspection::Statistics;
        if (inspection != GeometryWorkInspection::Statistics &&
            inspection != GeometryWorkInspection::Detailed)
        {
            return SceneSessionError{
                SceneSessionErrorKind::InvalidWork,
                GeometryWorkError{"geometryWork", "inspection", static_cast<uint32_t>(inspection),
                                  static_cast<uint32_t>(GeometryWorkInspection::Detailed)}};
        }
        return m_Impl->SubmitView(request, m_Impl->gpu->GetWorkPrograms(inspection), execution);
    }

    std::variant<SceneViewReceipt, SceneSessionError>
    SceneSession::Impl::SubmitView(const SceneViewRequest& request,
                                   detail::GeometryWorkPrograms programs, SceneExecution* execution)
    {
        auto result = Publish(request.probes, request.includeGraphDiagnostics,
                              RequestedView{request, std::move(programs)}, execution);
        if (auto* error = std::get_if<SceneSessionError>(&result))
        {
            return std::move(*error);
        }
        return std::get<SceneViewReceipt>(std::move(result));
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

    std::variant<detail::SceneGpuView, SceneSessionError>
    SceneSession::Impl::PlanView(RequestedView input) const
    {
        detail::SceneGpuView view{input.request.view};
        view.bindingInputs = input.request.bindingInputs;
        if (input.request.allowStatisticsFallback &&
            (!input.request.geometryWork ||
             input.request.geometryWork->inspection != GeometryWorkInspection::Detailed))
        {
            return MakeError(
                {SceneErrorKind::InvalidScene, "publish scene", "allowStatisticsFallback"});
        }
        if (const auto& capture = input.request.workCapture)
        {
            if (!input.request.geometryWork ||
                (capture->target != WorkCaptureTarget::CountsBeforeFinalize &&
                 capture->target != WorkCaptureTarget::BucketAfterFinalize &&
                 capture->target != WorkCaptureTarget::CountsAroundAppend) ||
                (capture->requireForDetailed &&
                 input.request.geometryWork->inspection != GeometryWorkInspection::Detailed))
            {
                return MakeError({SceneErrorKind::InvalidScene, "publish scene", "workCapture"});
            }
        }
        const auto& mesh = input.request.mesh;
        if (!input.request.geometryWork && !mesh)
        {
            return view;
        }
        constexpr auto operation = "publish scene";
        auto& programs = input.programs;
        if (!programs.fixed && !programs.compact)
        {
            return MakeError({SceneErrorKind::InvalidScene, operation, "geometryWorkShaders"});
        }
        auto request = input.request.geometryWork.value_or(GeometryWorkRequest{});
        if (mesh)
        {
            if (!gpu->HasMeshPrograms() || !programs.compact)
            {
                return MakeError({SceneErrorKind::InvalidScene, operation, "meshShaders"});
            }
            if (view.desc.directionalLight)
            {
                return MakeError({SceneErrorKind::InvalidScene, operation, "meshDirectionalLight"});
            }
            const auto maps = scene.desc.materialMapCapacity;
            if (input.request.geometryWork &&
                (request.frustumCulling != mesh->frustumCulling ||
                 request.capacity.value_or(maps) != mesh->experimentalCapacity.value_or(maps)))
            {
                return MakeError({SceneErrorKind::InvalidScene, operation, "meshGeometryWork"});
            }
            if (!input.request.geometryWork)
            {
                request.frustumCulling = mesh->frustumCulling;
                request.capacity = mesh->experimentalCapacity;
            }
        }
        // The omitted z >= 0 half-space is constant only for an affine view.
        const auto& matrix = view.desc.worldToView;
        if (request.frustumCulling &&
            (matrix[0].w != 0 || matrix[1].w != 0 || matrix[2].w != 0 || matrix[3].w != 1))
        {
            return MakeError({SceneErrorKind::InvalidScene, operation, "worldToView"});
        }
        const auto info = *device.GetBindlessInfo();
        const detail::SceneStorageLimits limits{
            .maxStorageRangeBytes = info.maxStorageRangeBytes,
            .storageOffsetAlignmentBytes = info.storageOffsetAlignmentBytes,
            .maxDispatchGroupsX = device.GetMaxDispatchGroups()[0]};
        const auto plan = programs.Plan(request, scene.desc, limits, device.GetMaxBufferSize());
        if (const auto* error = std::get_if<GeometryWorkError>(&plan))
        {
            return SceneSessionError{SceneSessionErrorKind::InvalidWork, *error};
        }
        view.work.emplace(std::move(programs), std::get<detail::GeometryWorkPlan>(plan));
        view.work->plan.mesh = mesh.has_value();
        return view;
    }

    SceneSession::Impl::Publication
    SceneSession::Impl::Publish(std::span<const SceneProbeRequest> requests,
                                bool includeGraphDiagnostics,
                                std::optional<RequestedView> requested, SceneExecution* execution)
    {
        if (fault)
        {
            return *fault;
        }
        constexpr auto operation = "publish scene";
        if (closing)
        {
            return MakeError({SceneErrorKind::InvalidScene, operation, "closing"});
        }
        if (requests.size() > kProbeLimit)
        {
            return MakeError({SceneErrorKind::OutOfCapacity, operation, "probes"});
        }

        std::array<detail::SceneProbeQuery, kProbeLimit> queries{};
        std::array<ProbeIdentity, kProbeLimit> identities{};
        for (size_t index = 0; index < requests.size(); ++index)
        {
            const auto request = requests[index];
            if (auto error = RenderScene::Impl::ValidateId(&scene, request.instance,
                                                           &RenderScene::Impl::instances, operation,
                                                           "probeInstance"))
            {
                return SceneSessionError{SceneSessionErrorKind::InvalidWork, *error, index};
            }
            const auto slot = request.instance.GetSlot();
            const auto& instance = *scene.instances[slot].value;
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

        const bool budgetFull = probes.size() >= kProbeGroups;
        const auto probeCount = budgetFull ? 0 : requests.size();
        const auto probeStatus = requests.empty() ? SceneProbeStatus::None
                                 : budgetFull     ? SceneProbeStatus::BudgetFull
                                                  : SceneProbeStatus::Submitted;
        // Prepare both owners before recording. No list nodes are needed for plain views.
        using Status = GeometryWorkObservationStatus;
        std::optional<detail::SceneGpuView> view;
        std::optional<detail::WorkObservation> observation;
        std::optional<std::list<ProbeGroup>> prepared;
        try
        {
            if (requested)
            {
                auto planned = PlanView(std::move(*requested));
                if (auto* error = std::get_if<SceneSessionError>(&planned))
                {
                    return std::move(*error);
                }
                view.emplace(std::get<detail::SceneGpuView>(std::move(planned)));
                if (requested->request.geometryWork)
                {
                    observation.emplace(geometryWork);
                    observation->capture = requested->request.workCapture;
                    if (requested->request.allowStatisticsFallback ||
                        (observation->capture && observation->capture->requireForDetailed))
                    {
                        // Preserve the view, capacity and culling when withdrawing the upgrade.
                        auto base = requested->request;
                        base.allowStatisticsFallback = false;
                        base.workCapture.reset();
                        base.geometryWork->inspection = GeometryWorkInspection::Statistics;
                        auto fallback =
                            PlanView({base, gpu->GetWorkPrograms(base.geometryWork->inspection)});
                        if (auto* error = std::get_if<SceneSessionError>(&fallback))
                        {
                            return std::move(*error);
                        }
                        observation->statistics =
                            std::get<detail::SceneGpuView>(std::move(fallback)).work;
                    }
                }
            }
            if (probeCount)
            {
                prepared.emplace().emplace_back(ProbeGroup{{}, identities, probeCount, {}});
            }
        }
        catch (const std::bad_alloc&)
        {
            return MakeError({SceneErrorKind::OutOfMemory, operation, "observationGroups"});
        }

        return std::visit(
            [&](auto result) -> Publication
            {
                if constexpr (std::is_same_v<decltype(result), detail::SceneSubmission>)
                {
                    const ScenePublishReceipt receipt{scene.id,
                                                      result.revision,
                                                      result.sequence,
                                                      result.point,
                                                      result.uploads,
                                                      result.uploadBytes,
                                                      probeStatus,
                                                      std::move(result.graphDiagnostics),
                                                      result.data->observationDiagnostic,
                                                      std::move(result.data->bindingInputs)};
                    published = receipt;
                    if (prepared)
                    {
                        prepared->front().publication = receipt;
                        prepared->front().readbacks.swap(result.data->readbacks.probes);
                        probes.splice(probes.end(), *prepared);
                    }
                    const auto workStatus = !observation ? Status::None
                                            : observation->reservation.IsGranted()
                                                ? Status::Submitted
                                                : Status::BudgetFull;
                    if (workStatus == Status::Submitted)
                    {
                        geometryWork.Commit(observation->reservation, receipt,
                                            result.data->worldToClip,
                                            std::move(result.data->readbacks.work));
                    }
                    if (result.color)
                    {
                        SceneViewReceipt frame{receipt, SceneColor(std::move(result.color)),
                                               result.raster, workStatus};
                        frame.mesh = result.mesh;
                        if (observation && observation->rejectedUpgrade)
                        {
                            frame.rejectedUpgrade = observation->rejectedUpgrade;
                        }
                        else if (observation && observation->rejected)
                        {
                            frame.workCapture = *observation->rejected;
                        }
                        else if (result.data->captures.size() == 2)
                        {
                            auto& tickets = result.data->captures;
                            frame.workCapture.emplace<WorkCapturePair>(std::move(tickets[0]),
                                                                       std::move(tickets[1]));
                        }
                        else if (!result.data->captures.empty())
                        {
                            ORIGO_DEV_ASSERT(result.data->captures.size() == 1);
                            frame.workCapture = std::move(result.data->captures.front());
                        }
                        return frame;
                    }
                    return receipt;
                }
                else
                {
                    auto error = MakeError(std::move(result));
                    if (error.kind == SceneSessionErrorKind::Terminal)
                    {
                        fault = std::move(error);
                        SettleFault();
                        return *fault;
                    }
                    if (gpu->HasPendingPublishCancellation())
                    {
                        error.kind = SceneSessionErrorKind::CancellationPending;
                    }
                    return error;
                }
            },
            gpu->Publish(std::span(queries).first(probeCount), includeGraphDiagnostics,
                         std::move(view), observation ? &*observation : nullptr, execution));
    }

    SceneSettlement SceneSession::Impl::Report(std::optional<SceneSessionError> diagnostic) const
    {
        if (fault)
        {
            try
            {
                diagnostic = *fault;
            }
            catch (const std::bad_alloc&)
            {
                // A failed copy of the backend text must not unwind a delivered prefix.
                const auto* cause = std::get_if<rhi::RhiError>(&fault->cause);
                const auto field = cause && cause->kind == rhi::RhiErrorKind::DeviceLost
                                       ? "deviceLost"
                                       : "executionUnknown";
                diagnostic = SceneSessionError{
                    SceneSessionErrorKind::Terminal,
                    SceneError{SceneErrorKind::ExecutionUnknown, "settle scene", field}};
            }
        }
        return {gpu->HasPendingPublishCancellation(), !probes.empty(), geometryWork.HasPending(),
                fault ? std::nullopt : gpu->GetPendingCompletion(), std::move(diagnostic)};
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
        // No observation can be read after quarantine. A live color lease can
        // defer GPU teardown, but must not keep logical deliveries pending.
        probes.clear();
        geometryWork.Abandon();
        if (!gpu->Close())
        {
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
        if (reads.size() != group.count)
        {
            return invalid("readbackRecord");
        }
        SceneAbi::ProbeResult data;
        auto mapped = detail::MapSceneObservation(device, reads[index], sizeof(data));
        if (auto* error = std::get_if<SceneSessionError>(&mapped))
        {
            error->queryIndex = index;
            return std::move(*error);
        }
        const auto bytes = std::get<rhi::ReadbackBufferMapping>(mapped).GetBytes();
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

    ScenePollResult SceneSession::CreatePollBuffer() const
    {
        ScenePollResult buffer;
        buffer.probes.reserve(Impl::kProbeLimit * Impl::kProbeGroups);
        buffer.geometryWork.reserve(m_Impl->geometryWork.Capacity());
        return buffer;
    }

    void SceneSession::PollInto(ScenePollResult& buffer)
    {
        if (buffer.probes.capacity() < Impl::kProbeLimit * Impl::kProbeGroups ||
            buffer.geometryWork.capacity() < m_Impl->geometryWork.Capacity())
        {
            throw std::invalid_argument("PollInto requires a prepared scene poll buffer");
        }
        buffer.probes.clear();
        buffer.geometryWork.clear();
        Collect(buffer, true);
    }

    ScenePollResult SceneSession::Poll()
    {
        ScenePollResult result;
        Collect(result, false);
        return result;
    }

    void SceneSession::Collect(ScenePollResult& result, bool reliable)
    {
        auto& impl = *m_Impl;
        result.settlement = impl.Advance();
        if (impl.fault)
        {
            return;
        }
        const auto ready = [&impl](const auto& group)
        { return group.publication->point.GetValue() <= impl.gpu->GetCompletedValue(); };
        size_t probeCount = 0;
        for (const auto& group : impl.probes)
        {
            if (!ready(group))
            {
                break;
            }
            probeCount += group.count;
        }

        // Prepare both output collections, including all nested arrays, before mapping or
        // releasing any group. A failed allocation leaves every publication available to retry.
        try
        {
            result.probes.reserve(probeCount);
            impl.geometryWork.PrepareResults(impl.gpu->GetCompletedValue(), result.geometryWork,
                                             reliable);
        }
        catch (const std::bad_alloc&)
        {
            result.geometryWork.clear();
            result.settlement.diagnostic = SceneSessionError{
                SceneSessionErrorKind::Retry,
                SceneError{SceneErrorKind::OutOfMemory, "poll scene", "observationResults"}};
            return;
        }
        const auto terminal = [&](SceneSessionError error)
        {
            impl.fault = std::move(error);
            impl.SettleFault();
            result.settlement = impl.Report();
        };
        size_t probeGroups = 0;
        for (const auto& group : impl.probes)
        {
            if (!ready(group))
            {
                break;
            }
            for (size_t index = 0; index < group.count; ++index)
            {
                auto value = impl.ReadProbe(group, index);
                auto* error = std::get_if<SceneSessionError>(&value);
                if (error && error->kind == SceneSessionErrorKind::Terminal)
                {
                    result.geometryWork.clear();
                    terminal(std::move(*error));
                    return;
                }
                result.probes.push_back(
                    {*group.publication, group.identities[index].request, std::move(value)});
            }
            ++probeGroups;
        }
        if (auto error = impl.geometryWork.Deliver(impl.device, result.geometryWork))
        {
            terminal(std::move(*error));
            return;
        }
        for (size_t i = 0; i < probeGroups; ++i)
        {
            impl.probes.pop_front();
        }
        result.settlement.probesPending = !impl.probes.empty();
        result.settlement.geometryWorkPending = impl.geometryWork.HasPending();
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
            !progress.probesPending && !progress.geometryWorkPending)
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
