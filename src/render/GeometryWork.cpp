#include "GeometryWork.h"

#include <origo/core/Bytes.h>

#include <algorithm>

namespace origo::render::detail
{
    namespace rg = rendergraph;

    namespace
    {
        constexpr auto kCompute = rhi::PipelineStage::ComputeShader;
        constexpr rg::AccessUse kUav{rg::Usage::StructuredUav, kCompute};
        constexpr auto kFull = rg::WriteCoverage::FullOverwrite;
        constexpr auto kStorage = rhi::BufferUsage::ShaderReadWrite | rhi::BufferUsage::CopySource;
        constexpr auto kOutput = rhi::DescriptorKind::StructuredBufferUav;

        constexpr uint32_t kStride = sizeof(SceneAbi::WorkItem);
        static_assert(sizeof(SceneAbi::WorkCounts) == kStride &&
                      sizeof(SceneAbi::WorkDiagnostics) == kStride &&
                      sizeof(SceneAbi::WorkReservation) == kStride);

        struct CompactOutputs
        {
            rg::BufferVersion list;
            rg::BufferVersion counts;
            rg::BufferVersion bucket;
            rg::BufferVersion diagnostics;
            std::optional<rg::BufferVersion> reservations;
        };

        CompactOutputs AddCompactPasses(rg::Graph& graph, ScenePasses& passes,
                                        const PreparedSceneView& view, const GeometryWork& work,
                                        std::vector<rg::ImportBinding>& imports)
        {
            const auto& plan = work.plan;
            const auto programs = *work.compact;
            const rhi::BufferRange reservationRange{0, plan.reservationBytes};
            const rhi::BufferRange listRange{0, plan.listBytes};
            const rhi::BufferRange countsRange{0, plan.countsBytes};
            const rhi::BufferRange diagnosticsRange{0, plan.diagnosticsBytes};
            const rhi::BufferRange bucketRange{0, plan.bucketBytes};
            const auto reset = graph.AddPass("Clear compact work", rg::PassKind::Compute);
            using Clear = SceneAbi::ClearCompactIndices;
            using Append = SceneAbi::AppendWorkIndices;
            std::vector<rg::ViewBinding> clearViews;
            const auto initialize =
                [&](rg::BufferVersion input, rhi::BufferRange range, uint32_t offset)
            {
                const auto write = graph.Write(reset, input, kUav, range, kFull);
                clearViews.push_back({write.token, kOutput, offset, range, kStride});
                return write.version;
            };
            const auto storageFor =
                [&](const char* name, rhi::BufferRange range, rhi::BufferUsage usage = kStorage)
            {
                return graph.CreateBuffer(name,
                                          {range.sizeBytes, rhi::MemoryUsage::GpuOnly, usage});
            };
            auto initialList = [&]
            {
                if (!work.retained)
                {
                    return storageFor("Compact work", listRange);
                }
                auto& owner = *work.retained;
                auto version = graph.ImportBuffer("Retained compact work", owner.buffer.GetHandle(),
                                                  owner.desc, owner.state.GetSnapshot());
                rg::AddImportBinding(imports, {version.GetResourceIndex(), owner.state});
                return version;
            }();
            const bool preserve = work.retained && work.retained->state.GetLastUse();
            if (!preserve)
            {
                initialList = initialize(initialList, listRange, offsetof(Clear, items));
            }
            const auto zero = initialize(
                storageFor("Work counts", countsRange, kStorage | rhi::BufferUsage::ShaderRead),
                countsRange, offsetof(Clear, counts));
            const auto cleared = initialize(storageFor("Work diagnostics", diagnosticsRange),
                                            diagnosticsRange, offsetof(Clear, diagnostics));
            std::optional<rg::BufferVersion> reservations;
            if (plan.reservationBytes)
            {
                reservations = initialize(storageFor("Work reservations", reservationRange),
                                          reservationRange, offsetof(Clear, reservations));
            }
            const auto clearEntries = preserve ? 0u : plan.listEntries;
            const auto slots = reservations ? plan.instances : 0u;
            const auto clearGroups = PlanSceneDispatch(std::max({1u, clearEntries, slots})).groupsX;
            passes.Add(clearViews.size(),
                       {reset, rg::ComputeCallback{
                                   [pipeline = programs.clear, clearGroups, clearEntries, slots,
                                    guard = plan.guard, clearViews](rg::ComputeContext& context)
                                   {
                                       const Clear clearPush{.capacity = clearEntries,
                                                             .instanceCapacity = slots,
                                                             .guard = guard ? 1u : 0u};
                                       static_cast<void>(context.Dispatch(
                                           pipeline, {clearGroups, 1, 1},
                                           {.push = core::Bytes(clearPush), .views = clearViews},
                                           "Clear compact work"));
                                   }}});

            const auto append = graph.AddPass("Append work", rg::PassKind::Compute);
            const auto command = view.Read(graph, append, kCompute, kCompute);
            std::vector<rg::ViewBinding> appendViews;
            const auto update =
                [&](rg::BufferVersion input, rhi::BufferRange range, uint32_t offset)
            {
                const auto write = graph.ReadWrite(append, input, kUav, range);
                appendViews.push_back({write.token, kOutput, offset, range, kStride});
                return write.version;
            };
            const auto list = update(initialList, listRange, offsetof(Append, items));
            const auto counts = update(zero, countsRange, offsetof(Append, counts));
            const auto diagnostics =
                update(cleared, diagnosticsRange, offsetof(Append, diagnostics));
            if (reservations)
            {
                reservations =
                    update(*reservations, reservationRange, offsetof(Append, reservations));
            }
            passes.Add(appendViews.size(),
                       {append, rg::ComputeCallback{
                                    [pipeline = programs.append, command,
                                     groups = PlanSceneDispatch(plan.instances).groupsX,
                                     frustum = work.frustumCulling, capacity = plan.capacity,
                                     invalid = work.invalidSlot.value_or(plan.instances),
                                     appendViews](rg::ComputeContext& context)
                                    {
                                        const Append appendPush{.frustumCulling = frustum ? 1u : 0u,
                                                                .capacity = capacity,
                                                                .invalidSlot = invalid};
                                        static_cast<void>(command.Dispatch(
                                            context, pipeline, {groups, 1, 1},
                                            core::Bytes(appendPush), appendViews, "Append work"));
                                    }}});

            // The reservation count alone is not a completion signal for list writes.
            const auto finish = graph.AddPass("Finalize work", rg::PassKind::Compute);
            const auto raw =
                graph.Read(finish, counts, {rg::Usage::ShaderResource, kCompute}, countsRange);
            const auto storage = graph.CreateBuffer(
                "Work bucket", {plan.bucketBytes, rhi::MemoryUsage::GpuOnly, kStorage});
            const auto bucket = graph.Write(finish, storage, kUav, bucketRange, kFull);
            using Finalize = SceneAbi::FinalizeWorkIndices;
            const std::array finalViews{
                rg::ViewBinding{raw, rhi::DescriptorKind::StructuredBufferSrv,
                                offsetof(Finalize, counts), countsRange,
                                sizeof(SceneAbi::WorkCounts)},
                rg::ViewBinding{bucket.token, kOutput, offsetof(Finalize, bucket), bucketRange,
                                sizeof(SceneAbi::WorkBucket)}};
            passes.Add(finalViews.size(),
                       {finish, rg::ComputeCallback{
                                    [pipeline = programs.finalize, capacity = plan.capacity,
                                     finalViews](rg::ComputeContext& context)
                                    {
                                        const Finalize push{.capacity = capacity};
                                        static_cast<void>(context.Dispatch(
                                            pipeline, {1, 1, 1},
                                            {.push = core::Bytes(push), .views = finalViews},
                                            "Finalize work"));
                                    }}});
            return {list, counts, bucket.version, diagnostics, reservations};
        }
    }

    std::optional<rhi::RhiError>
    GeometryWork::AddPasses(rg::Graph& graph, std::vector<rg::ImportBinding>& imports,
                            ScenePasses& passes, SceneReadbackCopies& copies, rhi::Device& device,
                            const PreparedSceneView& view) const
    {
        const auto reference =
            fixed.AddPasses(graph, passes, view, plan.fixedBytes, frustumCulling);
        std::optional<CompactOutputs> outputs;
        if (compact)
        {
            outputs = AddCompactPasses(graph, passes, view, *this, imports);
        }
        if (!readback)
        {
            return {};
        }

        auto& work = copies.destinations.work;
        const auto copy = [&](std::optional<SceneReadback>& destination, rg::BufferVersion version,
                              uint64_t bytes, const char* name,
                              const char* pass) -> std::optional<rhi::RhiError>
        {
            if (!bytes)
            {
                return {};
            }
            auto target = copies.Add(graph, imports, passes, device, version, bytes, name, pass);
            if (auto* error = std::get_if<rhi::RhiError>(&target))
            {
                return std::move(*error);
            }
            destination.emplace(std::get<SceneReadback>(std::move(target)));
            return {};
        };
        if (auto error = copy(work.fixed, reference, plan.fixedBytes, "Fixed work readback",
                              "Copy fixed work"))
        {
            return error;
        }
        if (!outputs)
        {
            return {};
        }
        if (auto error = copy(work.list, outputs->list, plan.listCopyBytes, "Compact work readback",
                              "Copy compact work"))
        {
            return error;
        }
        if (auto error = copy(work.counts, outputs->counts, plan.countsBytes,
                              "Work counts readback", "Copy work counts"))
        {
            return error;
        }
        if (auto error = copy(work.bucket, outputs->bucket, plan.bucketBytes,
                              "Work bucket readback", "Copy work bucket"))
        {
            return error;
        }
        if (auto error = copy(work.diagnostics, outputs->diagnostics, plan.diagnosticsBytes,
                              "Work diagnostics readback", "Copy work diagnostics"))
        {
            return error;
        }
        if (outputs->reservations)
        {
            return copy(work.reservations, *outputs->reservations, plan.reservationBytes,
                        "Work reservations readback", "Copy work reservations");
        }
        return {};
    }
}
