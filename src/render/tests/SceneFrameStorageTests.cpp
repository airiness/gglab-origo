#include "SceneFrameStorage.h"
#include "consumer/SceneTestSupport.h"

#include <origo/core/Bytes.h>
#include <origo/core/Require.h>
#include <origo/rhi/test/TestDevice.h>
#include <origo/rhi/RhiError.h>

#include <cstring>
#include <iostream>

namespace origo::render::detail
{
    struct SceneRootCommandTestAccess
    {
        static auto Bindings(const SceneRootCommand& command, std::span<const std::byte> push,
                             std::span<const rendergraph::ViewBinding> views)
        {
            return command.GetBindings(push, views);
        }
    };
}

namespace
{
    using namespace origo::render;
    using namespace origo::render::detail;
    namespace rg = origo::rendergraph;
    namespace rhi = origo::rhi;

    template <typename T, typename... Errors> T Take(std::variant<T, Errors...> result)
    {
        if (const auto* error = std::get_if<rhi::RhiError>(&result))
        {
            throw std::runtime_error(rhi::FormatError(*error));
        }
        return std::get<T>(std::move(result));
    }

    struct Table
    {
        Table(rhi::Device& device, uint64_t bytes, uint32_t stride)
            : desc{bytes, rhi::MemoryUsage::Dynamic, rhi::BufferUsage::ShaderRead},
              buffer(Take(device.CreateBuffer(desc))), owner(buffer.GetHandle()),
              view(Take(rg::ImportedStructuredView::Create(device, buffer.GetHandle(), {0, bytes},
                                                           stride)))
        {
            origo::core::Require(!owner.WriteBuffer(device, 0, std::vector<std::byte>(bytes)),
                                 "Initialize the test input buffer");
        }

        rg::AccessToken Read(rg::Graph& graph, rg::PassHandle pass,
                             std::vector<rg::ImportBinding>& imports, rhi::BufferRange bytes)
        {
            const auto version = graph.ImportBuffer("Test scene table", buffer.GetHandle(), desc,
                                                    owner.GetSnapshot());
            rg::AddImportBinding(imports, {version.GetResourceIndex(), owner});
            return graph.Read(pass, version,
                              {rg::Usage::ShaderResource, rhi::PipelineStage::ComputeShader},
                              bytes);
        }

        rhi::BufferDesc desc;
        rhi::OwnedBuffer buffer;
        rg::ImportedResource owner;
        rg::ImportedStructuredView view;
    };

    struct Tables
    {
        Tables(rhi::Device& device, const SceneTableAllocations& allocations)
        {
            for (size_t i = 0; i < entries.size(); ++i)
            {
                entries[i] =
                    std::make_unique<Table>(device, allocations[i].sizeBytes,
                                            DescribeSceneTable(kSceneTables[i]).recordStride);
            }
        }

        SceneTableViews Views() const
        {
            return {entries[0]->view, entries[1]->view, entries[2]->view, entries[3]->view};
        }

        std::array<std::unique_ptr<Table>, kSceneTables.size()> entries;
    };

    void CheckSplitMapSample()
    {
        rhi::test::TestDevice fixture(rhi::BindlessDesc{128, 32});
        auto& device = fixture.GetDevice();
        constexpr uint64_t kMapBytes = 32;
        auto storage = Take(
            SceneFrameStorage::Create(device, {1, 1, 2, 4}, 1, {.maxRangeBytes = 2 * kMapBytes}));
        const Tables tables(device, storage->GetTables());
        FrozenSceneUpdate update{.revision = 10};
        for (uint32_t index = 0; index < 4; ++index)
        {
            update.materialMaps.push_back({index, 0, 1, index, 5 + index, index % 2, 1});
        }
        SceneBindingInputs sample{.mapSlot = 3};
        const auto frame = Take(storage->Prepare(update, tables.Views(), 1, &sample));
        const auto& upload = sample.upload;
        origo::core::Require(frame.scatter.batches.size() == 2 && upload && upload->slot == 3 &&
                                 upload->revision == 8 && upload->sizeBytes == kMapBytes &&
                                 upload->materialSlot == 1 && upload->materialGeneration == 1 &&
                                 storage->Settle(frame.token, SceneSubmitStatus::Cancelled),
                             "A sample in the second scatter batch lost its row or dirty revision");
    }

    void CheckFrameSlots()
    {
        rhi::test::TestDevice fixture(rhi::BindlessDesc{128, 32});
        auto& device = fixture.GetDevice();
        auto storage = std::get<std::unique_ptr<SceneFrameStorage>>(
            SceneFrameStorage::Create(device, {5, 2, 2, 2}, 2));

        FrozenSceneUpdate update{.revision = 1};
        update.instances.push_back({0, 1, {.generation = 1}});
        update.materials.push_back({0, 1, {.generation = 1}});
        const Tables tables(device, storage->GetTables());
        const auto descriptors = tables.Views();
        const auto first = std::get<PreparedSceneFrame>(storage->Prepare(update, descriptors, 1));
        origo::core::Require(first.updates && first.root.GetBuffer() != first.updates->handle,
                             "The root and scatter input must be physically separate");
        const auto rootDesc =
            std::get<rhi::BufferDesc>(device.GetBufferDesc(first.root.GetBuffer()));
        const auto inputDesc =
            std::get<rhi::BufferDesc>(device.GetBufferDesc(first.updates->handle));
        origo::core::Require(rootDesc.memoryUsage == rhi::MemoryUsage::Dynamic &&
                                 rootDesc.usage == rhi::BufferUsage::ConstantBuffer &&
                                 inputDesc.memoryUsage == rhi::MemoryUsage::Dynamic &&
                                 inputDesc.usage == rhi::BufferUsage::ShaderRead,
                             "Each frame buffer must use its corresponding dynamic RHI type");
        const auto before = first.root.GetSnapshot();
        rg::Graph rootGraph;
        std::vector<rg::ImportBinding> rootImports;
        static_cast<void>(first.root.Import(rootGraph, rootImports));
        const auto& input = first.updates->imported.get().GetSnapshot();
        origo::core::Require(
            before.stateRevision == 1 && before.ranges.size() == 1 &&
                std::get<rhi::BufferRange>(before.ranges[0].range) == first.root.GetSlice() &&
                input.stateRevision == 2 && input.ranges.size() == 2,
            "Every range must appear in the final snapshot for its own physical buffer");
        for (std::size_t i = 0; i < input.ranges.size(); ++i)
        {
            const auto& batch = first.scatter.batches[i];
            origo::core::Require(
                std::get<rhi::BufferRange>(input.ranges[i].range) ==
                    rhi::BufferRange{batch.offsetBytes, batch.sizeBytes},
                "Inter-batch padding must stay outside the imported upload ranges");
        }

        const FrozenSceneUpdate readOnly{.revision = 1};
        const auto second =
            std::get<PreparedSceneFrame>(storage->Prepare(readOnly, descriptors, 2));
        origo::core::Require(
            second.root.GetBuffer() != first.root.GetBuffer() && !second.updates,
            "An outstanding root must occupy its own slot and read-only work has no scatter");
        const auto checkInUse = [&]
        {
            const auto result = storage->Prepare(update, descriptors, 3);
            const auto* error = std::get_if<SceneError>(&result);
            origo::core::Require(error && error->kind == SceneErrorKind::InUse,
                                 "Occupied slots must return InUse");
            origo::core::Require(rootImports.front().state.get().GetSnapshot() == before,
                                 "Backpressure must preserve the original prepared contents");
        };
        checkInUse();
        origo::core::Require(storage->Settle(first.token, SceneSubmitStatus::NotEnqueued),
                             "A retryable submission must keep the frame lease");
        checkInUse();
        origo::core::Require(storage->Settle(second.token, SceneSubmitStatus::CancelOnly) &&
                                 storage->Settle(second.token, SceneSubmitStatus::CancelPending),
                             "Cancel-only and pending cancellation must keep the frame lease");
        const std::array<std::byte, 4> overwrite{};
        origo::core::Require(
            rootImports.front().state.get().WriteBuffer(device, 0, overwrite).has_value(),
            "A frozen root cannot be overwritten through its import owner");
        checkInUse();

        auto& queue = device.GetGraphicsQueue();
        auto list = std::get<rhi::CommandList>(queue.Begin());
        const auto point = std::get<rhi::SyncPoint>(queue.Submit(std::move(list)));
        origo::core::Require(
            !storage->CanSubmit(second.token) &&
                !storage->Settle(second.token, SceneSubmitStatus::Submitted, point) &&
                !storage->Settle(second.token, SceneSubmitStatus::NotEnqueued),
            "A cancel-only frame cannot accept a point or return to submit retry");
        origo::core::Require(storage->Settle(first.token, SceneSubmitStatus::Submitted, point),
                             "A successful submission must record its completion point");
        checkInUse();
        fixture.Complete(point);
        const auto recycled =
            std::get<PreparedSceneFrame>(storage->Prepare(update, descriptors, 3));
        origo::core::Require(
            recycled.root.GetBuffer() == first.root.GetBuffer() && recycled.token != first.token &&
                !storage->Settle(first.token, SceneSubmitStatus::Cancelled),
            "Completion enables reuse with a fresh token and rejects stale settlement");

        origo::core::Require(storage->Settle(second.token, SceneSubmitStatus::Cancelled),
                             "Confirmed cancellation must release the other slot");
        const auto cancelled =
            std::get<PreparedSceneFrame>(storage->Prepare(readOnly, descriptors, 4));
        origo::core::Require(cancelled.root.GetBuffer() == second.root.GetBuffer() &&
                                 cancelled.token != second.token,
                             "A cancelled slot can be immediately reused");
        origo::core::Require(
            storage->Settle(cancelled.token, SceneSubmitStatus::ExecutionUnknown) &&
                storage->Settle(recycled.token, SceneSubmitStatus::Cancelled),
            "Unknown execution quarantines its frame slot");
        const auto last = std::get<PreparedSceneFrame>(storage->Prepare(readOnly, descriptors, 5));
        origo::core::Require(
            last.root.GetBuffer() == recycled.root.GetBuffer() &&
                std::holds_alternative<SceneError>(storage->Prepare(update, descriptors, 6)) &&
                storage->Settle(last.token, SceneSubmitStatus::Cancelled),
            "A quarantined slot must never be reused");

        auto other = std::get<std::unique_ptr<SceneFrameStorage>>(
            SceneFrameStorage::Create(device, {5, 2, 2, 2}, 1));
        const auto foreign = std::get<PreparedSceneFrame>(other->Prepare(readOnly, descriptors, 6));
        origo::core::Require(!other->Settle(first.token, SceneSubmitStatus::Cancelled) &&
                                 other->Settle(foreign.token, SceneSubmitStatus::Cancelled),
                             "An otherwise matching token belongs to its original frame storage");
        origo::core::Require(!fixture.HasBackendViolations(),
                             "Frame storage must honor dynamic buffer lifetimes");
    }

    enum class Recording
    {
        Complete,
        MissingView,
        MissingManifest,
        ReleasedRoot,
        OtherRoot,
        StaleRoot,
        WrongOffset,
        WrongSize,
        OtherView,
        OtherBuffer,
        RecreatedView,
        PartialRead
    };

    void CheckSceneCommands(Recording recording, std::string_view diagnostic = {},
                            bool useSecondRoot = false)
    {
        using enum Recording;
        constexpr SceneDesc desc{2, 2, 2, 2};
        constexpr auto compute = rhi::PipelineStage::ComputeShader;
        constexpr rg::AccessUse writeOutput{rg::Usage::StructuredUav, compute};
        constexpr rhi::BufferRange outputBytes{0, sizeof(uint32_t)};
        constexpr std::array<std::byte, 4> shader{};
        constexpr uint32_t push = 0;

        rhi::test::TestDevice fixture(rhi::BindlessDesc{64, 8});
        auto& device = fixture.GetDevice();
        const auto pipeline = Take(device.CreateComputePipeline(
            {{rhi::ShaderStage::Compute, rhi::ShaderProfile::VulkanSpirv16,
              rhi::BindlessStrategy::VulkanMutableV1, "main", shader, sizeof(SceneAbi::SceneRoot),
              sizeof(push)},
             {1, 1, 1}}));
        auto storage = Take(SceneFrameStorage::Create(device, desc, 2));
        Tables tables(device, storage->GetTables());
        Tables otherTables(device, storage->GetTables());
        const auto views = tables.Views();
        const auto otherViews = otherTables.Views();

        auto scene = test::Take(RenderScene::Create(desc), "Create the scene under test");
        const auto material =
            test::Take(scene.CreateMaterial({{1, 0, 0, 1}}), "Create a dirty material");
        auto& state = RenderSceneTestAccess::Edit(scene);
        const auto candidate = test::Take(state.Freeze(), "Freeze the candidate before recording");
        const auto& update = candidate.Get();
        const auto revision = update.revision;
        const auto a = Take(storage->Prepare(update, views, 1));
        const auto b = Take(storage->Prepare(update, otherViews, 1));
        if (recording == ReleasedRoot)
        {
            origo::core::Require(
                storage->Settle(a.token, SceneSubmitStatus::Cancelled),
                "Confirm cancellation before attempting to reuse the root binding");
        }
        std::optional<PreparedSceneFrame> rewritten;
        if (recording == StaleRoot)
        {
            origo::core::Require(storage->Settle(a.token, SceneSubmitStatus::Cancelled),
                                 "Release the first root before rewriting its slot");
            rewritten.emplace(Take(storage->Prepare(update, views, 2)));
            origo::core::Require(
                rewritten->root.GetBuffer() == a.root.GetBuffer() &&
                    rewritten->root.GetSlice() == a.root.GetSlice() &&
                    rewritten->root.GetSnapshot() != a.root.GetSnapshot(),
                "Only the captured snapshot should differ after rewriting the same slice");
        }
        const auto& frame = useSecondRoot ? b : a;
        auto& tableSet = useSecondRoot ? otherTables : tables;
        const auto& expectedViews = useSecondRoot ? otherViews : views;
        auto& map = *tableSet.entries.back();

        rg::Graph graph;
        std::vector<rg::ImportBinding> imports;
        const auto pass = graph.AddPass("Consume the scene root twice", rg::PassKind::Compute);
        const auto& imported = rewritten ? *rewritten : (recording == OtherRoot ? b : frame);
        const auto root = imported.root.Import(graph, imports);
        const auto constant =
            graph.Read(pass, root, {rg::Usage::ConstantBuffer, compute}, frame.root.GetSlice());
        const SceneTableReads reads{
            tableSet.entries[0]->Read(graph, pass, imports, expectedViews[0].GetRange()),
            tableSet.entries[1]->Read(graph, pass, imports, expectedViews[1].GetRange()),
            tableSet.entries[2]->Read(graph, pass, imports, expectedViews[2].GetRange()),
            map.Read(graph, pass, imports,
                     recording == PartialRead ? rhi::BufferRange{0, map.view.GetStrideBytes()}
                                              : map.view.GetRange())};
        const auto otherRead =
            recording == OtherBuffer
                ? otherTables.entries.back()->Read(graph, pass, imports, map.view.GetRange())
                : reads.back();

        const auto outputDesc = rhi::BufferDesc{outputBytes.sizeBytes, rhi::MemoryUsage::GpuOnly,
                                                rhi::BufferUsage::ShaderReadWrite};
        const auto addOutput = [&](const char* name)
        {
            return graph
                .Write(pass, graph.CreateBuffer(name, outputDesc), writeOutput, outputBytes,
                       rg::WriteCoverage::FullOverwrite)
                .token;
        };
        const auto firstOutput = addOutput("First output");
        const auto secondOutput = addOutput("Second output");
        const auto command = frame.root.Bind(constant, reads);
        const auto recreated = Take(rg::ImportedStructuredView::Create(
            device, map.buffer.GetHandle(), map.view.GetRange(), map.view.GetStrideBytes()));
        const std::array callbacks{rg::PassCallback{
            pass, rg::ComputeCallback{
                      [&](rg::ComputeContext& context)
                      {
                          const auto dispatch =
                              [&](rg::AccessToken output, std::string_view name, Recording fault)
                          {
                              const std::array pushViews{
                                  rg::ViewBinding{output, rhi::DescriptorKind::StructuredBufferUav,
                                                  0, outputBytes, sizeof(uint32_t)}};
                              auto bindings = SceneRootCommandTestAccess::Bindings(
                                  command, origo::core::Bytes(push), pushViews);
                              auto registered = std::array{bindings.frozenConstants->views[0],
                                                           bindings.frozenConstants->views[1],
                                                           bindings.frozenConstants->views[2],
                                                           bindings.frozenConstants->views[3]};
                              switch (fault)
                              {
                              case MissingView:
                                  bindings.frozenConstants->views = std::span{registered}.first(3);
                                  break;
                              case WrongOffset:
                                  ++bindings.constants->bytes.offsetBytes;
                                  --bindings.constants->bytes.sizeBytes;
                                  break;
                              case WrongSize:
                                  --bindings.constants->bytes.sizeBytes;
                                  break;
                              case OtherView:
                                  registered.back().view = otherViews.back();
                                  break;
                              case OtherBuffer:
                                  registered.back().access = otherRead;
                                  break;
                              case RecreatedView:
                                  registered.back().view = recreated;
                                  break;
                              default:
                                  break;
                              }
                              if (fault != MissingView)
                              {
                                  bindings.frozenConstants->views = registered;
                              }
                              if (fault == MissingManifest)
                              {
                                  bindings.frozenConstants.reset();
                              }
                              static_cast<void>(context.Dispatch(pipeline.GetHandle(), {1, 1, 1},
                                                                 bindings, name));
                          };
                          if (recording == Complete || recording == MissingView ||
                              recording == MissingManifest)
                          {
                              dispatch(firstOutput, "first", Complete);
                          }
                          dispatch(secondOutput, "second", recording);
                      }}}};
        rg::TransientPool pool(device);
        const auto plan = std::get<rg::ExecutionPlan>(graph.Compile());
        auto batch = Take(rg::RecordOffscreen(plan, device, imports, callbacks, &pool));
        const auto error = batch.GetRecordingError();
        const auto commands = batch.GetRunRecord().commands;
        const auto nativeBindings = fixture.GetRecordedDescriptorIndices();
        const auto nativeDispatches = fixture.GetDispatchAttempts();
        const auto submitted = batch.Submit();

        if (recording == Complete)
        {
            const auto* result = std::get_if<rg::SubmittedGraph>(&submitted);
            if (!result)
            {
                const auto cancelled = batch.Cancel();
                origo::core::Require(!cancelled && result,
                                     error ? error->message
                                           : "Both fully bound dispatches must submit");
            }
            origo::core::Require(
                storage->Settle(frame.token, SceneSubmitStatus::Submitted, result->point),
                "Settle the frame on the recorded point");
            fixture.Complete(result->point);
            origo::core::Require(
                nativeDispatches == 2 && commands.size() == 2 && nativeBindings.size() == 2 &&
                    commands[0].accesses == std::vector<size_t>{0, 1, 2, 3, 4, 5} &&
                    commands[1].accesses == std::vector<size_t>{0, 1, 2, 3, 4, 6} &&
                    nativeBindings[0].size() == 5 && nativeBindings[1].size() == 5 &&
                    nativeBindings[0].back() != nativeBindings[1].back(),
                "Both dispatches must read the four tables and write distinct outputs");
            for (size_t dispatch = 0; dispatch < nativeBindings.size(); ++dispatch)
            {
                const auto bytes = fixture.GetRecordedConstantBytes(dispatch);
                origo::core::Require(bytes.size() == frame.root.GetSlice().sizeBytes &&
                                         bytes.size() >= sizeof(SceneAbi::SceneRoot),
                                     "The recorded constants must match the whole frozen slice");
                SceneAbi::SceneRoot rootBytes;
                std::memcpy(&rootBytes, bytes.data(), sizeof(rootBytes));
                const std::array encoded{rootBytes.instances, rootBytes.geometries,
                                         rootBytes.materials, rootBytes.materialMaps};
                for (size_t i = 0; i < expectedViews.size(); ++i)
                {
                    origo::core::Require(
                        encoded[i] == expectedViews[i].GetIndex().GetValue() &&
                            nativeBindings[dispatch][i] == encoded[i],
                        "The exact SRV encoded into the frozen root must reach each dispatch");
                }
            }
        }
        else
        {
            origo::core::Require(!batch.Cancel(),
                                 "Recording failure must leave a cancellable batch");
            origo::core::Require(error && error->operation == "record graph" &&
                                     error->message.find(diagnostic) != std::string::npos,
                                 error ? error->message
                                       : "The recording error must identify the mismatch");
            const size_t expected =
                recording == MissingView || recording == MissingManifest ? 1 : 0;
            origo::core::Require(
                std::holds_alternative<rhi::RhiError>(submitted) &&
                    fixture.GetSubmitAttempts() == 0 && nativeDispatches == expected &&
                    commands.size() == expected && nativeBindings.size() == expected &&
                    (commands.empty() || commands.front().name == "first"),
                "Only successfully bound commands may reach the backend or graph run record");
            const auto token = rewritten ? rewritten->token : frame.token;
            origo::core::Require(recording == ReleasedRoot ||
                                     storage->Settle(token, SceneSubmitStatus::Cancelled),
                                 "Confirmed cancellation releases the frame");
            origo::core::Require(
                !state.Settle(candidate, {SceneSubmitStatus::Cancelled}) && !state.published &&
                    state.sceneSubmissionSequence == 0 &&
                    state.materials[material.GetSlot()].dirtyRevision == revision,
                "Cancellation must preserve the dirty material and leave publication unchanged");
        }
        origo::core::Require(
            storage->Settle(useSecondRoot ? a.token : b.token, SceneSubmitStatus::Cancelled),
            "Release the unused root");
        origo::core::Require(!fixture.HasBackendViolations(),
                             "The fake backend must accept the recorded lifetimes");
    }
}

int main(int argc, char** argv)
{
    try
    {
        const std::string_view test = argc > 1 ? argv[1] : "slots";
        if (test == "slots")
        {
            CheckSplitMapSample();
            CheckFrameSlots();
        }
        else if (test == "dispatches")
        {
            CheckSceneCommands(Recording::Complete);
            CheckSceneCommands(Recording::MissingView, "frozen view item 3 is missing");
            CheckSceneCommands(Recording::MissingManifest,
                               "frozen constant slice requires its view manifest");
        }
        else if (test == "slice")
        {
            CheckSceneCommands(Recording::Complete, {}, true);
            CheckSceneCommands(Recording::OtherRoot, "frozen constant slice does not match");
            CheckSceneCommands(Recording::StaleRoot, "frozen constant slice does not match");
            CheckSceneCommands(Recording::ReleasedRoot, "frozen constant slice does not match");
            CheckSceneCommands(Recording::WrongOffset, "frozen constant slice does not match");
            CheckSceneCommands(Recording::WrongSize, "frozen constant slice does not match");
        }
        else if (test == "views")
        {
            CheckSceneCommands(Recording::OtherView,
                               "frozen view item 3 has a different descriptor");
            CheckSceneCommands(Recording::OtherBuffer, "frozen view item 3 does not match");
            CheckSceneCommands(Recording::RecreatedView,
                               "frozen view item 3 has a different descriptor");
            CheckSceneCommands(Recording::PartialRead, "frozen view item 3 does not match");
        }
        else
        {
            origo::core::Require(false, "Unknown scene frame test");
        }
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
