#include <origo/render/test/FixedWorkFixture.h>
#include <origo/render/test/FrustumReference.h>

#include "SceneSessionImpl.h"
#include "SceneShaderTarget.h"

#include <SceneTestShaders/AppendWork.h>
#include <SceneTestShaders/BuildFixedWork.h>
#include <SceneTestShaders/ClearCompactWork.h>
#include <SceneTestShaders/ClearFixedWork.h>
#include <SceneTestShaders/FinalizeWork.h>
#include <origo/core/BinaryFile.h>
#include <origo/core/Require.h>
#include <origo/rhi/Device.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <exception>
#include <format>
#include <iostream>
#include <limits>

namespace origo::render::detail
{
    struct SceneSessionTestAccess
    {
        static const auto& Read(const SceneSession& session) { return session.m_Impl->scene; }

        static auto Submit(SceneSession& session, const SceneViewRequest& request,
                           GeometryWork work)
        {
            return session.m_Impl->SubmitView(request, work);
        }
    };
}

namespace origo::render::test
{
    FrustumInputs CaptureFrustumInputs(const SceneSession& session)
    {
        // Freeze the same FP32 scalars that the next publication serializes, including
        // unchanged records. No references to editable slots survive this call.
        const auto& scene = detail::SceneSessionTestAccess::Read(session);
        FrustumInputs inputs{scene.id, scene.acceptedRevision,      scene.desc.materialMapCapacity,
                             {},       scene.desc.instanceCapacity, {}};
        for (uint32_t slot = 0; slot < scene.instances.size(); ++slot)
        {
            const auto& entry = scene.instances[slot];
            if (entry.value && !entry.value->rasterEnabled)
            {
                inputs.disabled.push_back(slot);
            }
            if (!entry.value || !entry.value->rasterEnabled)
            {
                continue;
            }
            const auto& instance = *entry.value;
            const auto& geometry = *scene.geometries[instance.geometry.GetSlot()].value;
            inputs.instances.push_back(
                {{slot, 0, entry.generation, instance.geometry.GetGeneration()},
                 instance.materialMap.base,
                 instance.materialMap.length,
                 instance.objectToWorld,
                 geometry.boundsMin,
                 geometry.boundsMax});
        }
        return inputs;
    }

    namespace
    {
        using namespace std::chrono_literals;
        constexpr auto kCompletionTimeout = 5s;
        constexpr auto kWaitSlice = 10ms;
        constexpr uint64_t Nanoseconds(std::chrono::nanoseconds time)
        {
            return static_cast<uint64_t>(time.count());
        }
    }

    FixedWorkFixture::FixedWorkFixture(rhi::Device& device, const std::filesystem::path& directory)
        : m_Device(device)
    {
        namespace clear = shader::ids::SceneTestShaders::ClearFixedWork;
        namespace build = shader::ids::SceneTestShaders::BuildFixedWork;
        const auto load = [&](const char* file, shader::ShaderIdentity identity, uint64_t variant,
                              uint32_t constantBytes, uint32_t pushBytes,
                              uint32_t threads = SceneAbi::kTableGroupSize)
        {
            const auto bytes =
                std::get<std::vector<std::byte>>(core::ReadBinaryFile(directory / file));
            const auto target = detail::GetSceneShaderTarget(device.GetBindlessInfo()->strategy);
            const auto container =
                std::get<shader::ShaderContainer>(shader::ShaderContainer::Open(bytes));
            const auto entry = std::get<shader::ShaderEntry>(container.FindEntry(
                identity, target.MakeKey(variant, shader::ShaderStage::Compute)));
            core::Require(entry.threadGroupSize == std::array{threads, 1u, 1u},
                          "Work dispatch must use the planned group size");
            return std::get<rhi::OwnedComputePipeline>(device.CreateComputePipeline(
                {target.DescribeStage(entry, constantBytes, pushBytes), entry.threadGroupSize}));
        };
        m_Clear = load("ClearFixedWork.orsc", {clear::kProgramId, clear::kLayoutSignature},
                       clear::kDefaultVariantId, 0, sizeof(SceneAbi::ClearIndices));
        const auto generate = [&](uint64_t variant)
        {
            return load("BuildFixedWork.orsc", {build::kProgramId, build::kLayoutSignature},
                        variant, sizeof(SceneAbi::SceneViewConstants),
                        sizeof(SceneAbi::FixedWorkIndices));
        };
        m_Build = generate(build::kDefaultVariantId);
        m_Fallbacks = generate(build::kFallbacksVariantId);
        m_TopFirst = generate(build::kTopFirstVariantId);
        namespace reset = shader::ids::SceneTestShaders::ClearCompactWork;
        namespace append = shader::ids::SceneTestShaders::AppendWork;
        namespace finish = shader::ids::SceneTestShaders::FinalizeWork;
        const auto clearCompact = [&](uint64_t variant)
        {
            return load("ClearCompactWork.orsc", {reset::kProgramId, reset::kLayoutSignature},
                        variant, 0, sizeof(SceneAbi::ClearCompactIndices));
        };
        m_ClearCompact = clearCompact(reset::kDefaultVariantId);
        m_ClearRecorded = clearCompact(reset::kRecordVariantId);
        m_Preserve = clearCompact(reset::kPreserveVariantId);
        const auto generateCompact = [&](uint64_t variant)
        {
            return load("AppendWork.orsc", {append::kProgramId, append::kLayoutSignature}, variant,
                        sizeof(SceneAbi::SceneViewConstants), sizeof(SceneAbi::AppendWorkIndices));
        };
        m_Append = generateCompact(append::kDefaultVariantId);
        m_Record = generateCompact(append::kRecordVariantId);
        m_Finalize = load("FinalizeWork.orsc", {finish::kProgramId, finish::kLayoutSignature},
                          finish::kDefaultVariantId, 0, sizeof(SceneAbi::FinalizeWorkIndices), 1);
    }

    void FixedWorkFixture::Run(RenderScene& scene, const SceneShaderArtifacts& shaders,
                               uint64_t geometryBytes, GeometryWorkBudget budget,
                               const std::function<void(SceneSession&)>& check) const
    {
        auto session = std::get<std::unique_ptr<SceneSession>>(
            SceneSession::Create(m_Device, scene, shaders, geometryBytes, budget));
        std::exception_ptr failure;
        try
        {
            check(*session);
        }
        catch (...)
        {
            failure = std::current_exception();
        }

        const auto deadline = std::chrono::steady_clock::now() + kCompletionTimeout;
        bool late = false;
        for (;;)
        {
            const auto closed = session->Close();
            if (closed.canDestroy)
            {
                if (failure)
                {
                    std::rethrow_exception(failure);
                }
                core::Require(closed.status == SceneCloseStatus::Closed && !late,
                              "Fault or undelivered observations at fixture shutdown");
                return;
            }
            if (std::chrono::steady_clock::now() >= deadline)
            {
                // Do not unwind owners while a submission may still be in flight.
                if (failure)
                {
                    try
                    {
                        std::rethrow_exception(failure);
                    }
                    catch (const std::exception& error)
                    {
                        std::cerr << error.what() << '\n';
                    }
                    catch (...)
                    {
                    }
                }
                std::cerr << "Timed out settling the fixed work fixture" << std::endl;
                std::_Exit(EXIT_FAILURE);
            }
            if (closed.settlement.pendingPoint)
            {
                static_cast<void>(m_Device.GetGraphicsQueue().Wait(*closed.settlement.pendingPoint,
                                                                   Nanoseconds(kWaitSlice)));
            }
            const auto result = session->Poll();
            late |= !result.geometryWork.empty() || !result.probes.empty();
        }
    }

    std::shared_ptr<detail::RetainedWorkList> FixedWorkFixture::CreateList(uint32_t entries) const
    {
        const rhi::BufferDesc desc{16ull * entries, rhi::MemoryUsage::GpuOnly,
                                   rhi::BufferUsage::ShaderReadWrite |
                                       rhi::BufferUsage::CopySource};
        return std::make_shared<detail::RetainedWorkList>(
            desc, std::get<rhi::OwnedBuffer>(m_Device.CreateBuffer(desc)));
    }

    std::variant<SceneViewReceipt, SceneSessionError>
    FixedWorkFixture::Submit(SceneSession& session, const SceneViewRequest& request,
                             FixedWorkMode mode, CompactOptions options) const
    {
        const auto& pipeline = mode == FixedWorkMode::Fallbacks  ? m_Fallbacks
                               : mode == FixedWorkMode::TopFirst ? m_TopFirst
                                                                 : m_Build;
        detail::GeometryWork work{.fixed = {m_Clear.GetHandle(), pipeline.GetHandle()},
                                  .frustumCulling = mode != FixedWorkMode::All &&
                                                    mode != FixedWorkMode::CompareAll};
        if (ComparesCompact(mode))
        {
            core::Require(!options.invalidSlot || options.record,
                          "Invalid input requires a decision record");
            bool preserve = false;
            if (options.retained)
            {
                const auto last = options.retained->state.GetLastUse();
                auto& queue = m_Device.GetGraphicsQueue();
                const auto maps =
                    detail::SceneSessionTestAccess::Read(session).desc.materialMapCapacity;
                core::Require(!options.record && !options.guard &&
                                  16ull * options.capacity.value_or(maps) ==
                                      options.retained->desc.sizeBytes &&
                                  (!last || (queue.Owns(*last) &&
                                             std::get<rhi::CompletionStatus>(queue.Query(*last)) ==
                                                 rhi::CompletionStatus::Completed)),
                              "A retained list requires the same completed storage");
                preserve = last.has_value();
            }
            const auto& clear = preserve         ? m_Preserve
                                : options.record ? m_ClearRecorded
                                                 : m_ClearCompact;
            work.compact = detail::CompactWorkPrograms{
                clear.GetHandle(), (options.record ? m_Record : m_Append).GetHandle(),
                m_Finalize.GetHandle()};
            work.capacity = options.capacity;
            work.recordReservations = options.record;
            work.invalidSlot = options.invalidSlot;
            work.guard = options.guard;
            work.retained = options.retained;
        }
        return detail::SceneSessionTestAccess::Submit(session, request, work);
    }

    namespace
    {
        namespace rg = rendergraph;
        void CheckCompactGraph(const SceneGraphDiagnostics& snapshot,
                               const rg::RecordedCommand& build, uint32_t capacity, uint32_t maps,
                               const CompactOptions& options, bool preserve)
        {
            using core::Require;
            const auto& graph = snapshot.graph;
            const auto& run = snapshot.run;
            const auto dispatch = [&](std::string_view name, uint32_t groups,
                                      size_t bindings) -> const rg::RecordedCommand&
            {
                const auto it = std::ranges::find(run.commands, name, &rg::RecordedCommand::name);
                Require(it != run.commands.end() &&
                            std::get<std::array<uint32_t, 3>>(it->arguments) ==
                                std::array{groups, 1u, 1u} &&
                            it->accesses.size() == bindings &&
                            graph.passes.at(it->pass).accesses.size() == bindings,
                        "Incorrect work dispatch or binding count");
                for (size_t i = 0; i < bindings; ++i)
                {
                    Require(std::ranges::count(it->accesses, i) == 1, "Unbound work access");
                }
                return *it;
            };
            const auto logical = options.capacity.value_or(maps);
            const auto copied = logical + (options.guard ? 1u : 0u);
            const auto entries = std::max(1u, copied);
            const auto groups =
                preserve ? 1u : 1 + (std::max(entries, options.record ? capacity : 0u) - 1) / 64;
            const auto& clear = dispatch("Clear compact work", groups,
                                         preserve         ? 2
                                         : options.record ? 4
                                                          : 3);
            const auto& append =
                dispatch("Append work", 1 + (capacity - 1) / 64, options.record ? 9 : 8);
            const auto& finish = dispatch("Finalize work", 1, 2);
            const auto& init = graph.passes.at(clear.pass).accesses;
            const auto& generate = graph.passes.at(append.pass).accesses;
            const auto& finalize = graph.passes.at(finish.pass).accesses;
            const auto& fixed = graph.passes.at(build.pass).accesses;
            for (size_t i = 0; i < 5; ++i)
            {
                Require(
                    generate[i].input == fixed[i].input && generate[i].ranges == fixed[i].ranges &&
                        generate[i].use == fixed[i].use && generate[i].mode == rg::AccessMode::Read,
                    "Append must read the same view and scattered tables as fixed work");
            }
            const auto follows = [](const rg::PlannedAccess& read, const rg::PlannedAccess& write,
                                    rg::PassIndex producer)
            {
                return read.input == write.output && read.ranges == write.ranges &&
                       read.sources.size() == 1 && read.sources[0].producer == producer;
            };
            const auto barrierBefore =
                [&](const rg::PlannedAccess& access, std::optional<rg::PassIndex> pass)
            {
                return std::ranges::any_of(run.barriers,
                                           [&](const auto& recorded)
                                           {
                                               const auto& barrier = recorded.barrier;
                                               return barrier.resource == access.input.resource &&
                                                      barrier.beforePass == pass &&
                                                      access.ranges.size() == 1 &&
                                                      barrier.physicalRange == access.ranges[0];
                                           });
            };
            const auto& list = generate[5];
            Require(
                list.mode == rg::AccessMode::ReadWrite && list.ranges.size() == 1 &&
                    std::get<rhi::BufferRange>(list.ranges[0]) ==
                        rhi::BufferRange{0, 16ull * entries} &&
                    std::get<rhi::BufferDesc>(graph.resources.at(list.input.resource).spec)
                            .sizeBytes == 16ull * entries &&
                    (!preserve || (list.sources.size() == 1 && list.sources[0].importedRevision)),
                "Append must cover the physical list and preserve imported contents");
            for (size_t i = 0; i < init.size(); ++i)
            {
                const auto& output = generate[5 + i + (preserve ? 1 : 0)];
                Require(init[i].coverage == rg::WriteCoverage::FullOverwrite &&
                            init[i].mode == rg::AccessMode::Write &&
                            init[i].use.usage == rg::Usage::StructuredUav &&
                            output.use == init[i].use && output.mode == rg::AccessMode::ReadWrite &&
                            follows(output, init[i], clear.pass) &&
                            barrierBefore(output, append.pass),
                        "Append lost an initialized UAV version");
            }
            Require(follows(finalize[0], generate[6], append.pass) &&
                        finalize[0].use.usage == rg::Usage::ShaderResource &&
                        finalize[0].use.stages == rhi::PipelineStage::ComputeShader &&
                        finalize[1].mode == rg::AccessMode::Write &&
                        finalize[1].use.usage == rg::Usage::StructuredUav &&
                        finalize[1].coverage == rg::WriteCoverage::FullOverwrite &&
                        std::ranges::any_of(run.barriers,
                                            [&](const auto& recorded)
                                            {
                                                const auto& barrier = recorded.barrier;
                                                return barrier.resource ==
                                                           finalize[0].input.resource &&
                                                       barrier.beforePass == finish.pass;
                                            }),
                    "Finalize must read synchronized raw counts and write the entire bucket");
            uint64_t bytes = 0;
            const auto checkCopy = [&](std::string_view name, const rg::PlannedAccess& source,
                                       rg::PassIndex producer, uint64_t size)
            {
                const auto it = std::ranges::find(graph.passes, name, &rg::PlannedPass::name);
                Require(it != graph.passes.end() && it->accesses.size() == 2 &&
                            std::ranges::find(run.passes,
                                              static_cast<size_t>(it - graph.passes.begin())) !=
                                run.passes.end(),
                        "Work copy was not recorded");
                const auto& read = it->accesses[0];
                const auto& write = it->accesses[1];
                const auto pass = static_cast<rg::PassIndex>(it - graph.passes.begin());
                // Raw was already made visible at Finalize, its next reader may share that barrier.
                Require((name == "Copy work counts" || barrierBefore(read, pass)) &&
                            barrierBefore(write, {}) && follows(read, source, producer) &&
                            read.use.usage == rg::Usage::CopySource && read.ranges.size() == 1 &&
                            std::get<rhi::BufferRange>(read.ranges[0]) ==
                                rhi::BufferRange{0, size} &&
                            write.ranges == read.ranges &&
                            write.use.usage == rg::Usage::CopyDestination &&
                            std::ranges::any_of(graph.exports,
                                                [&](const auto& host)
                                                {
                                                    return host.input == write.output &&
                                                           host.ranges == write.ranges &&
                                                           host.use.usage == rg::Usage::HostRead;
                                                }),
                        "Readback did not copy and export the final work range");
                bytes += size;
            };
            checkCopy("Copy fixed work", fixed.back(), build.pass, 16ull * maps);
            if (copied)
            {
                checkCopy("Copy compact work", list, append.pass, 16ull * copied);
            }
            else
            {
                Require(std::ranges::find(graph.passes, "Copy compact work",
                                          &rg::PlannedPass::name) == graph.passes.end(),
                        "A dummy item was copied");
            }
            if (options.record)
            {
                checkCopy("Copy work reservations", generate[8], append.pass, 16ull * capacity);
            }
            else
            {
                Require(std::ranges::find(graph.passes, "Copy work reservations",
                                          &rg::PlannedPass::name) == graph.passes.end(),
                        "Ordinary work copied reservation data");
            }
            checkCopy("Copy work counts", generate[6], append.pass, 16);
            checkCopy("Copy work diagnostics", generate[7], append.pass, 16);
            checkCopy("Copy work bucket", finalize[1], finish.pass, 16);
            std::cout << "Work graph: clear/append/finalize passes=" << clear.pass << '/'
                      << append.pass << '/' << finish.pass << " groups=" << groups << '/'
                      << 1 + (capacity - 1) / 64 << "/1 counts=" << finalize[0].input.resource
                      << ':' << finalize[0].input.version << " I/M/C=" << capacity << '/' << maps
                      << '/' << logical << " listBytes=" << 16ull * entries
                      << " preserve=" << preserve << " guard=" << options.guard
                      << " record=" << options.record
                      << " hostCopies=" << 4 + (copied != 0) + options.record << " bytes=" << bytes
                      << '\n';
        }

        void CheckFixedGraph(const ScenePublishReceipt& receipt, uint32_t capacity, uint32_t maps,
                             bool draws, bool compare, const CompactOptions& options, bool preserve)
        {
            using origo::core::Require;
            const auto& snapshot =
                *std::get<std::shared_ptr<const SceneGraphDiagnostics>>(receipt.graphDiagnostics);
            const auto& commands = snapshot.run.commands;
            const auto find = [&](std::string_view name) -> const rg::RecordedCommand&
            {
                const auto it = std::ranges::find(commands, name, &rg::RecordedCommand::name);
                Require(it != commands.end(), "Missing scene command");
                return *it;
            };
            const auto groups = [&](const rg::RecordedCommand& command)
            { return std::get<std::array<uint32_t, 3>>(command.arguments)[0]; };
            constexpr uint32_t kExpectedThreads = 64;
            constexpr size_t kTableCount = 4;
            constexpr size_t kViewInputs = 1 + kTableCount;
            constexpr size_t kBuildBindings = kViewInputs + 1;
            const auto expectedGroups = [](uint32_t count)
            { return 1 + (count - 1) / kExpectedThreads; };
            const auto& build = find("Build fixed work");
            Require(groups(build) == expectedGroups(capacity) &&
                        groups(find("Clear fixed work")) == expectedGroups(maps),
                    "Fixed work dispatch did not cover the corresponding capacity");
            const auto& inputs = snapshot.graph.passes.at(build.pass).accesses;
            Require(inputs.size() == kBuildBindings && build.accesses.size() == kBuildBindings &&
                        inputs.back().mode == rg::AccessMode::ReadWrite,
                    "Generation requires the view, four tables and one initialized UAV");
            for (size_t i = 0; i < kViewInputs; ++i)
            {
                Require(inputs[i].use.stages == rhi::PipelineStage::ComputeShader &&
                            std::ranges::find(build.accesses, i) != build.accesses.end(),
                        "Generation did not bind the frozen root and every scene table");
            }
            if (compare)
            {
                CheckCompactGraph(snapshot, build, capacity, maps, options, preserve);
            }
            else
            {
                Require(std::ranges::find(commands, "Append work", &rg::RecordedCommand::name) ==
                            commands.end(),
                        "Unexpected compact dispatch");
            }
            if (!draws)
            {
                return;
            }
            const auto& draw = find("Draw geometry section");
            const auto& raster = snapshot.graph.passes.at(draw.pass).accesses;
            for (size_t i = 0; i < kViewInputs; ++i)
            {
                const auto& input = inputs[i];
                const auto match =
                    std::ranges::find(raster, input.input, &rg::PlannedAccess::input);
                Require(match != raster.end() && input.ranges == match->ranges &&
                            std::ranges::find(draw.accesses,
                                              static_cast<size_t>(match - raster.begin())) !=
                                draw.accesses.end(),
                        "Draw and fixed work did not independently bind the same input version");
                if (i && receipt.uploadCounts[i - 1])
                {
                    Require(input.input.version > 0 && !input.sources.empty() &&
                                input.sources.front().producer &&
                                snapshot.graph.passes.at(*input.sources.front().producer)
                                    .name.starts_with("Scatter scene table"),
                            "Generation did not read the scattered table");
                }
            }
        }

        bool MatchesProjection(const SceneViewDesc& view, const glm::mat4& actual)
        {
            // Evaluate the reverse-Z clip equations independently for each view matrix column.
            const double scale = 1.0 / std::tan(0.5 * view.verticalFovRadians);
            for (int i = 0; i < 4; ++i)
            {
                const auto column = view.worldToView[i];
                const glm::dvec4 expected{column.x * scale * view.extent.height / view.extent.width,
                                          column.y * scale, double(view.nearPlaneMeters) * column.w,
                                          -column.z};
                for (int row = 0; row < 4; ++row)
                {
                    const double tolerance = 4 * std::numeric_limits<float>::epsilon() *
                                             std::max(1.0, std::abs(expected[row]));
                    if (!(std::abs(actual[i][row] - expected[row]) <= tolerance))
                    {
                        return false;
                    }
                }
            }
            return true;
        }

        bool MatchesLight(const SceneViewDesc& view, const SceneViewDesc& actual)
        {
            const auto& a = view.directionalLight;
            const auto& b = actual.directionalLight;
            return a.has_value() == b.has_value() &&
                   (!a || (a->towardLight == b->towardLight && a->ambient == b->ambient &&
                           a->intensity == b->intensity));
        }
    }

    FixedWorkSubmission FixedWorkFixture::SubmitFrame(SceneSession& session,
                                                      const SceneViewDesc& view, uint32_t capacity,
                                                      uint32_t maps, uint64_t draws,
                                                      FixedWorkMode mode,
                                                      std::span<const SceneProbeRequest> probes,
                                                      CompactOptions options) const
    {
        const bool preserve = options.retained && options.retained->state.GetLastUse();
        auto submitted =
            Submit(session, {.view = view, .probes = probes, .includeGraphDiagnostics = true}, mode,
                   options);
        const auto& frame = std::get<SceneViewReceipt>(submitted);
        const auto& receipt = frame.publication;
        core::Require(frame.geometryWorkStatus == GeometryWorkObservationStatus::Submitted &&
                          !receipt.observationDiagnostic && frame.raster.draws == draws,
                      "Unexpected observation status or direct draw count");
        CheckFixedGraph(receipt, capacity, maps, draws != 0, ComparesCompact(mode), options,
                        preserve);
        std::cout << "Direct draws=" << frame.raster.draws << " tableBytes=" << receipt.uploadBytes
                  << " geometryBytes=" << frame.raster.geometryUploadBytes
                  << " clear/sections/directory/padding=" << frame.raster.geometryClearBytes << '/'
                  << frame.raster.geometrySectionBytes << '/' << frame.raster.geometryDirectoryBytes
                  << '/' << frame.raster.geometryPaddingBytes << '\n';
        return {receipt, frame.raster, view, mode, maps, capacity, options};
    }

    std::vector<GeometryWorkResult>
    FixedWorkFixture::Collect(SceneSession& session,
                              std::span<const FixedWorkSubmission> submissions,
                              std::span<const SceneProbeRequest> probes) const
    {
        using core::Require;
        Require(!submissions.empty() && (probes.empty() || submissions.size() == 1),
                "Only a single-frame collection may include probes");
        auto& queue = m_Device.GetGraphicsQueue();
        Require(std::get<rhi::CompletionStatus>(queue.Wait(submissions.back().publication.point,
                                                           Nanoseconds(kCompletionTimeout))) ==
                    rhi::CompletionStatus::Completed,
                "Timed out waiting for fixed work");
        auto polled = session.Poll();
        Require(polled.geometryWork.size() == submissions.size() &&
                    polled.probes.size() == probes.size() && !polled.settlement.diagnostic &&
                    !polled.settlement.geometryWorkPending && !polled.settlement.probesPending,
                "Missing or extra work results");
        for (size_t i = 0; i < submissions.size(); ++i)
        {
            const auto& result = polled.geometryWork[i];
            const auto& receipt = submissions[i].publication;
            const auto& view = submissions[i].view;
            if (const auto* failure = std::get_if<SceneSessionError>(&result.fixed))
            {
                if (const auto* error = std::get_if<GeometryWorkError>(&failure->cause))
                {
                    throw std::runtime_error(
                        std::format("Sequence {}: {}.{} is {} (expected {})", receipt.sequence,
                                    error->resource, error->field, error->actual, error->expected));
                }
                throw std::runtime_error("Work observation failed");
            }
            const auto& request = submissions[i];
            Require(
                std::get<std::vector<GeometryWorkItem>>(result.fixed).size() == request.maps &&
                    (!result.compact || (result.compact->list.size() ==
                                             request.options.capacity.value_or(request.maps) &&
                                         result.compact->reservations.size() ==
                                             (request.options.record ? request.instances : 0u))),
                "Wrong frozen work or evidence length");
            Require(result.publication.sequence == receipt.sequence &&
                        result.publication.sceneId == receipt.sceneId &&
                        result.publication.revision == receipt.revision &&
                        result.view.extent == view.extent &&
                        result.publication.point.GetValue() == receipt.point.GetValue() &&
                        queue.Owns(receipt.point) && queue.Owns(result.publication.point) &&
                        result.compact.has_value() == ComparesCompact(submissions[i].mode) &&
                        std::get<rhi::CompletionStatus>(queue.Query(result.publication.point)) ==
                            rhi::CompletionStatus::Completed &&
                        result.view.worldToView == view.worldToView &&
                        result.view.verticalFovRadians == view.verticalFovRadians &&
                        result.view.nearPlaneMeters == view.nearPlaneMeters &&
                        result.view.clearColor == view.clearColor &&
                        MatchesLight(view, result.view) &&
                        MatchesProjection(view, result.worldToClip),
                    "Frozen submission identity or projection differs from the reference");
        }
        for (size_t i = 0; i < probes.size(); ++i)
        {
            const auto& probe = polled.probes[i];
            Require(probe.publication.sequence == submissions.front().publication.sequence &&
                        probe.request.instance == probes[i].instance &&
                        probe.request.sectionIndex == probes[i].sectionIndex &&
                        std::holds_alternative<SceneProbeValue>(probe.value),
                    "Probe and work were delivered for different requests");
        }
        return std::move(polled.geometryWork);
    }

    GeometryWorkResult FixedWorkFixture::Observe(SceneSession& session, const SceneViewDesc& view,
                                                 uint32_t instances, uint32_t maps, uint32_t draws,
                                                 FixedWorkMode mode, CompactOptions options) const
    {
        const std::array frame{
            SubmitFrame(session, view, instances, maps, draws, mode, {}, options)};
        auto results = Collect(session, frame);
        return std::move(results.front());
    }

    void FixedWorkFixture::CheckFrame(SceneSession& session, const FixedWorkFrame& expected,
                                      FixedWorkMode mode) const
    {
        using core::Require;
        const auto& [view, capacity, draws, items, probes] = expected;
        const auto inputs = CaptureFrustumInputs(session);
        const auto frame = SubmitFrame(session, view, capacity, static_cast<uint32_t>(items.size()),
                                       draws, mode, probes);
        const auto results = Collect(session, std::span{&frame, 1}, probes);
        const auto& receipt = frame.publication;
        const auto& actual = std::get<std::vector<GeometryWorkItem>>(results.front().fixed);
        Require(actual.size() == items.size(), "Incorrect fixed array size");
        for (size_t i = 0; i < items.size(); ++i)
        {
            if (actual[i] != items[i])
            {
                throw std::runtime_error(
                    std::format("Publication {} slot {}: expected ({},{},{},{}), got ({},{},{},{})",
                                receipt.sequence, i, items[i].instanceSlot, items[i].sectionIndex,
                                items[i].instanceGeneration, items[i].geometryGeneration,
                                actual[i].instanceSlot, actual[i].sectionIndex,
                                actual[i].instanceGeneration, actual[i].geometryGeneration));
            }
        }
        const auto count =
            std::ranges::count_if(actual, [](auto item) { return item.instanceGeneration != 0; });
        if (ComparesCompact(mode))
        {
            Require(inputs.sceneId == receipt.sceneId && inputs.revision == receipt.revision &&
                        inputs.maps == items.size(),
                    "Unexpected frozen work input");
            std::vector<GeometryWorkItem> members;
            for (const auto& item : items)
            {
                if (item != GeometryWorkItem{})
                {
                    members.push_back(item);
                }
            }
            CheckCompactWork(results.front(), members, inputs.instances.size(), 0, true);
        }
        std::cout << "Fixed work: slots=" << capacity << ", maps=" << items.size()
                  << ", valid=" << count << ", sequence=" << receipt.sequence << '\n';
    }
}
