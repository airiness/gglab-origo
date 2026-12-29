#include <origo/core/Platform.h>
#include <origo/core/Require.h>
#if ORIGO_PLATFORM(WINDOWS)
#include <origo/rhi/test/AllocationCounter.h>
#endif
#include <origo/rendergraph/Execution.h>
#include <origo/rhi/test/TestDevice.h>
#include <origo/rhi/RhiError.h>

#include <algorithm>
#include <array>
#include <iostream>
#include <stdexcept>
#include <utility>

namespace
{
    using namespace origo::rendergraph;
    namespace rhi = origo::rhi;

    const rhi::TextureDesc kColor{7, 5};
    constexpr rhi::BufferRange kBytes{0, 16};
    const rhi::BufferDesc kUpload{16, rhi::MemoryUsage::Upload, rhi::BufferUsage::CopySource};
    const rhi::BufferDesc kWork{16, rhi::MemoryUsage::GpuOnly,
                                rhi::BufferUsage::CopySource | rhi::BufferUsage::CopyDestination};
    const rhi::BufferDesc kReadback{16, rhi::MemoryUsage::Readback,
                                    rhi::BufferUsage::CopyDestination};

    template <typename T, typename... Alternatives> T Take(std::variant<T, Alternatives...> result)
    {
        if (auto* value = std::get_if<T>(&result))
        {
            return std::move(*value);
        }
        if constexpr ((std::is_same_v<Alternatives, rhi::RhiError> || ...))
        {
            if (const auto* error = std::get_if<rhi::RhiError>(&result))
            {
                throw std::runtime_error(rhi::FormatError(*error));
            }
        }
        throw std::runtime_error("unexpected graph or RHI result");
    }

    ExecutionBatch RecordClear(rhi::Device& device, rhi::TextureHandle texture,
                               ImportedResource& owner, ExecutionObservation* observation = nullptr)
    {
        Graph graph;
        const auto color = graph.ImportTexture("Color", texture, kColor, owner.GetSnapshot());
        const auto pass = graph.AddPass("Clear", PassKind::Graphics);
        static_cast<void>(graph.UseAttachment(pass, color, {}, {}));
        const auto plan = Take(graph.Compile());
        const std::array imports{ImportBinding{color.GetResourceIndex(), owner}};
        return Take(RecordOffscreen(plan, device, imports, {}, nullptr, {}, observation));
    }

    void TestImportBindingCollection()
    {
        rhi::test::TestDevice fixture;
        auto& device = fixture.GetDevice();
        auto texture = Take(device.CreateTexture(kColor));
        auto buffer = Take(device.CreateBuffer(kWork));
        ImportedResource color(texture.GetHandle());
        ImportedResource work(buffer.GetHandle(),
                              {.ranges = {{rhi::BufferRange{8, 8}}, {rhi::BufferRange{0, 8}}}});
        Graph graph;
        auto declaredDesc = kColor;
        declaredDesc.debugName = "Imported color";
        const auto image = graph.ImportTexture("Color", texture.GetHandle(), declaredDesc, {});
        const auto alias = graph.ImportTexture("Same color", texture.GetHandle(), kColor, {});
        const auto bytes =
            graph.ImportBuffer("Work", buffer.GetHandle(), kWork, work.GetSnapshot());
        auto normalized = work.GetSnapshot();
        normalized.borrowedRange = kBytes;
        std::ranges::reverse(normalized.ranges);
        const auto aliasBytes =
            graph.ImportBuffer("Same work", buffer.GetHandle(), kWork, std::move(normalized));
        origo::core::Require(bytes == aliasBytes,
                             "equivalent borrow ranges and range order share an import slot");
        const auto clear = graph.AddPass("Clear", PassKind::Graphics);
        const auto output = graph.UseAttachment(clear, alias, {}, {});
        const auto plan = Take(graph.Compile());
        std::vector<ImportBinding> bindings;
        AddImportBinding(bindings, {bytes.GetResourceIndex(), work});
        AddImportBinding(bindings, {image.GetResourceIndex(), color});
        AddImportBinding(bindings, {output.version.GetResourceIndex(), color});
        origo::core::Require(bindings.size() == plan.GetResources().size(),
                             "aliases and successor versions must bind the same import slot");
        auto ambiguous = bindings;
        ImportedResource conflicting(texture.GetHandle());
        AddImportBinding(ambiguous, {alias.GetResourceIndex(), conflicting});
        origo::core::Require(
            std::holds_alternative<rhi::RhiError>(RecordOffscreen(plan, device, ambiguous, {})),
            "conflicting state owners for one slot must still fail preflight");

        auto batch = Take(RecordOffscreen(plan, device, bindings, {}));
        const auto sent = Take(batch.Submit());
        fixture.Complete(sent.point);
        origo::core::Require(color.GetLastUse() && !work.GetLastUse(),
                             "reversing binding order must not change which resource was cleared");
    }

    void TestPlanOutlivesGraph()
    {
        rhi::test::TestDevice fixture;
        auto& device = fixture.GetDevice();
        auto texture = Take(device.CreateTexture(kColor));
        const auto declared = texture.GetHandle();
        ImportedResource owner(declared);
        auto otherTexture = Take(device.CreateTexture(kColor));
        ImportedResource other(otherTexture.GetHandle());

        const auto [plan, pass] = [&]
        {
            Graph graph;
            const auto color = graph.ImportTexture("Color", declared, kColor, owner.GetSnapshot());
            const auto clear = graph.AddPass("Clear", PassKind::Graphics);
            static_cast<void>(graph.UseAttachment(clear, color, {}, {}));
            return std::pair{Take(graph.Compile()), clear};
        }();

        size_t callbacksRun = 0;
        const auto clear = [&](GraphicsContext&) { ++callbacksRun; };
        const std::array callbacks{PassCallback{pass, GraphicsCallback{clear}}};
        const std::array imports{ImportBinding{0, owner}};
        const auto rejectWrongHandle = [&](ImportedResource& wrong)
        {
            const std::array bindings{ImportBinding{0, wrong}};
            const auto rejected = RecordOffscreen(plan, device, bindings, callbacks);
            const auto* error = std::get_if<rhi::RhiError>(&rejected);
            origo::core::Require(error && error->kind == rhi::RhiErrorKind::InvalidUsage &&
                                     error->message ==
                                         "import handle differs from the declared resource",
                                 "same-spec imports must match the plan's declared handle");
        };
        rejectWrongHandle(other);
        const auto foreignPass = []
        {
            Graph graph;
            return graph.AddPass("Clear", PassKind::Graphics);
        }();
        const std::array foreignCallbacks{PassCallback{foreignPass, GraphicsCallback{clear}}};
        origo::core::Require(
            std::holds_alternative<rhi::RhiError>(
                RecordOffscreen(plan, device, imports, foreignCallbacks)) &&
                callbacksRun == 0 && fixture.GetSubmitAttempts() == 0,
            "preflight must reject a pass from another graph before invoking callbacks");

        auto recorded = Take(RecordOffscreen(plan, device, imports, callbacks));
        origo::core::Require(
            !recorded.GetRecordingError() && callbacksRun == 1 &&
                owner.GetSnapshot().stateRevision == 0,
            "the detached plan must record its callback without publishing import state");
        const auto sent = Take(recorded.Submit());
        const auto lastUse = owner.GetLastUse();
        origo::core::Require(owner.GetSnapshot().stateRevision == 1 && lastUse &&
                                 device.GetGraphicsQueue().Owns(*lastUse) &&
                                 lastUse->GetValue() == sent.point.GetValue(),
                             "submitting a detached plan must publish the declared import");
        fixture.Complete(sent.point);

        texture.Reset();
        auto replacement = Take(device.CreateTexture(kColor));
        ImportedResource recycled(replacement.GetHandle());
        rejectWrongHandle(recycled);
        ImportedResource retired(declared);
        const std::array expired{ImportBinding{0, retired}};
        const auto rejected = RecordOffscreen(plan, device, expired, callbacks);
        const auto* error = std::get_if<rhi::RhiError>(&rejected);
        origo::core::Require(
            error && error->kind == rhi::RhiErrorKind::InvalidUsage &&
                error->operation == "query texture description" && callbacksRun == 1 &&
                fixture.GetSubmitAttempts() == 1 && !fixture.HasBackendViolations(),
            "the original handle still has to be live when recording a detached plan");
    }

    void TestRetryAndCancellation()
    {
        rhi::test::TestDevice fixture;
        auto& device = fixture.GetDevice();
        auto texture = Take(device.CreateTexture(kColor));
        auto abandoned = Take(device.CreateTexture(kColor));
        ImportedResource color(texture.GetHandle());
        ImportedResource cancelled(abandoned.GetHandle());

        ExecutionIds ids(37);
        ExecutionObservation observation{ids, ids.Next()};
        auto a = RecordClear(device, texture.GetHandle(), color, &observation);
        const auto original = observation.result.key;
        origo::core::Require(original.run == 37 && original.operation && original.graph &&
                                 !original.submission,
                             "recording only establishes graph identity");
        origo::core::Require(!a.GetRecordingError(), "clear must be recorded without a callback");
        fixture.RejectNextSubmit();
        const auto rejected = a.Submit(&observation);
        const auto refusal = observation.result;
        origo::core::Require(refusal.key.graph == original.graph && refusal.key.submission &&
                                 refusal.status == ExecutionStatus::NotEnqueued && !refusal.point,
                             "rejected attempt cannot have a point");
        origo::core::Require(std::holds_alternative<SubmitNotEnqueued>(rejected) &&
                                 color.GetSnapshot().stateRevision == 0 && !color.GetLastUse() &&
                                 fixture.GetLastSubmittedValue() == 0,
                             "not-enqueued must retain the list and keep state private");
        origo::core::Require(a.GetExecution().key == refusal.key && !a.GetExecution().point,
                             "the batch must retain the rejected attempt");
        const auto sent = Take(a.Submit(&observation));
        origo::core::Require(observation.result.key.graph == original.graph &&
                                 observation.result.key.submission > refusal.key.submission &&
                                 observation.result.status == ExecutionStatus::Submitted &&
                                 observation.result.point == sent.point.GetValue(),
                             "retry retains graph identity but starts a fresh attempt");
        const auto reader = observation.result;
        origo::core::Require(sent.point.GetValue() == 1 && color.GetSnapshot().stateRevision == 1 &&
                                 color.GetLastUse()->GetValue() == 1 &&
                                 fixture.GetSubmitAttempts() == 2 &&
                                 std::holds_alternative<rhi::RhiError>(a.Submit(&observation)) &&
                                 !observation.result.point && !observation.result.key.graph,
                             "retry must settle the original batch once");
        auto& queue = device.GetGraphicsQueue();
        origo::core::Require(queue.Owns(sent.point) &&
                                 Take(queue.Query(sent.point)) == rhi::CompletionStatus::Pending,
                             "publication does not require GPU completion");

        auto b = RecordClear(device, abandoned.GetHandle(), cancelled, &observation);
        fixture.RejectNextSubmit();
        origo::core::Require(
            std::holds_alternative<SubmitNotEnqueued>(b.Submit(&observation)) && !b.Cancel() &&
                b.GetExecution().status == ExecutionStatus::Cancelled &&
                b.GetExecution().key.graph != original.graph && !b.GetExecution().point,
            "a definitely unused recording can be cancelled");
        origo::core::Require(reader.point == sent.point.GetValue() &&
                                 reader.key.graph == original.graph,
                             "a detached reader keeps its in-flight association");
        auto c = RecordClear(device, texture.GetHandle(), color);
        const auto& barrier = c.GetSynchronization().barriers.front();
        origo::core::Require(barrier.texture &&
                                 barrier.texture->before == rhi::ImageLayout::ColorAttachment,
                             "the next recording uses the actual submitted layout");
        const auto replacement = Take(c.Submit(&observation));
        origo::core::Require(!observation.result.key.graph && !observation.result.point,
                             "late observation cannot invent a graph identity");
        origo::core::Require(
            replacement.point.GetValue() == 2 && color.GetSnapshot().stateRevision == 2 &&
                cancelled.GetSnapshot().stateRevision == 0 && !cancelled.GetLastUse() &&
                std::holds_alternative<rhi::RhiError>(b.Submit()),
            "reused reservation cannot publish the cancelled graph");
        fixture.Complete(replacement.point);
        origo::core::Require(Take(queue.Query(replacement.point)) ==
                                     rhi::CompletionStatus::Completed &&
                                 !fixture.HasBackendViolations(),
                             "the completion gate must release the submitted work");
    }

    void TestEndFailure()
    {
        rhi::test::TestDevice fixture;
        auto& device = fixture.GetDevice();
        auto texture = Take(device.CreateTexture(kColor));
        ImportedResource state(texture.GetHandle());
        auto batch = RecordClear(device, texture.GetHandle(), state);
        fixture.FailNextEnd();
        const auto failed = batch.Submit();
        const auto* error = std::get_if<rhi::RhiError>(&failed);
        origo::core::Require(error && error->operation == "fake end" &&
                                 fixture.GetSubmitAttempts() == 0,
                             "command finalization failure must not reach native submit");
        origo::core::Require(std::holds_alternative<rhi::RhiError>(batch.Submit()) &&
                                 !batch.Cancel() && !batch.GetRunRecord().point &&
                                 !state.GetLastUse() && state.GetSnapshot().stateRevision == 0 &&
                                 fixture.GetSubmitAttempts() == 0,
                             "failed finalization leaves the original list only cancellable");
        auto replacement = RecordClear(device, texture.GetHandle(), state);
        const auto submitted = Take(replacement.Submit());
        origo::core::Require(
            submitted.point.GetValue() == 1 && fixture.GetSubmitAttempts() == 1 &&
                state.GetSnapshot().stateRevision == 1 && !fixture.HasBackendViolations(),
            "cancelling the failed list must release the reservation for a fresh recording");
        fixture.Complete(submitted.point);
    }

    void TestTerminalFault(rhi::RhiErrorKind fault, bool duringCancel = false)
    {
        rhi::test::TestDevice fixture;
        auto& device = fixture.GetDevice();
        auto texture = Take(device.CreateTexture(kColor));
        ImportedResource state(texture.GetHandle());
        TransientPool pool(device);
        Graph graph;
        const auto color =
            graph.ImportTexture("Output", texture.GetHandle(), kColor, state.GetSnapshot());
        const auto scratch = graph.CreateTexture("Scratch", kColor);
        const auto clear = graph.AddPass("Clear output", PassKind::Graphics);
        const auto prepare = graph.AddPass("Clear scratch", PassKind::Graphics);
        static_cast<void>(graph.UseAttachment(clear, color, {}, {}));
        static_cast<void>(graph.UseAttachment(prepare, scratch, {}, {}));
        const std::array imports{ImportBinding{color.GetResourceIndex(), state}};
        const auto plan = Take(graph.Compile());
        auto batch = Take(RecordOffscreen(plan, device, imports, {}, &pool));
        if (duringCancel)
        {
            fixture.RejectNextSubmit();
            origo::core::Require(std::holds_alternative<SubmitNotEnqueued>(batch.Submit()) &&
                                     batch.HasPendingList() && !batch.GetRunRecord().point &&
                                     !state.GetLastUse() && Take(pool.Trim()) == 0,
                                 "a rejected batch must keep its lease until cancellation");
            fixture.FailNextReset(fault);
            const auto error = batch.Cancel();
            origo::core::Require(error && error->kind == fault && error->operation == "fake reset",
                                 "a reset failure must report the terminal fault");
        }
        else
        {
            fixture.FailNextSubmit(fault);
            const auto result = batch.Submit();
            const auto* error = std::get_if<rhi::RhiError>(&result);
            origo::core::Require(error && error->kind == fault, "lost terminal submit fault");
        }
        // The fake enqueues before reporting a terminal submit fault. Only the rejected
        // submission followed by reset failure leaves the native timeline untouched.
        origo::core::Require(!batch.HasPendingList() && !batch.GetRunRecord().point &&
                                 !state.GetLastUse() && state.GetSnapshot().stateRevision == 0 &&
                                 fixture.GetLastSubmittedValue() == (duringCancel ? 0u : 1u),
                             "a terminal batch must not publish a point or update imports");
        origo::core::Require(std::holds_alternative<rhi::RhiError>(batch.Submit()) &&
                                 batch.Cancel() && fixture.GetSubmitAttempts() == 1,
                             "terminal failure permitted retry");
        origo::core::Require(std::holds_alternative<rhi::RhiError>(pool.Trim()) &&
                                 std::holds_alternative<rhi::RhiError>(
                                     RecordOffscreen(plan, device, imports, {}, &pool)) &&
                                 !fixture.HasBackendViolations(),
                             "a terminal batch must quarantine transient storage");
    }

    void TestCaptureSettlement()
    {
        rhi::test::TestDevice fixture;
        auto& device = fixture.GetDevice();
        auto texture = Take(device.CreateTexture(kColor));
        ImportedResource state(texture.GetHandle());
        const auto footprint = Take(device.GetCopyFootprint(kColor));
        CapturePool pool(device, {1, footprint.sizeBytes});
        CapturePool tiny(device, {1, footprint.sizeBytes - 1});
        constexpr TextureRange color{};

        const auto compile = [&]
        {
            Graph graph;
            const auto imported =
                graph.ImportTexture("Color", texture.GetHandle(), kColor, state.GetSnapshot());
            const auto first = graph.AddPass("Clear red", PassKind::Graphics);
            const auto red =
                graph.UseAttachment(first, imported, color, {.clearColor = {1, 0, 0, 1}});
            const auto second = graph.AddPass("Clear cyan", PassKind::Graphics);
            const auto cyan =
                graph.UseAttachment(second, red.version, color, {.clearColor = {0, 1, 1, 1}});
            const std::array requests{CaptureRequest{red.token, PassBoundary::After, color},
                                      CaptureRequest{cyan.token, PassBoundary::After, color}};
            return std::pair{Take(graph.Compile()), requests};
        };
        const auto record = [&](CapturePool& captures, size_t count)
        {
            const auto [plan, requests] = compile();
            const std::array imports{ImportBinding{0, state}};
            return RecordOffscreen(plan, device, imports, {}, nullptr, captures,
                                   std::span(requests).first(count));
        };

        const auto missingBytes = std::get<CaptureDiagnostic>(record(tiny, 1));
        const auto missingSlot = std::get<CaptureDiagnostic>(record(pool, 2));
        origo::core::Require(
            missingBytes.code == CaptureErrorCode::BudgetExceeded && missingBytes.request == 0 &&
                missingSlot.code == CaptureErrorCode::BudgetExceeded && missingSlot.request == 1 &&
                !missingBytes.busy && !missingSlot.busy && fixture.GetBeginAttempts() == 0,
            "slot and byte budget errors should identify the missing request before recording");

        fixture.FailNextBufferCreation();
        const auto failed = std::get<CaptureDiagnostic>(record(pool, 1));
        origo::core::Require(failed.code == CaptureErrorCode::AllocationFailed && !failed.busy &&
                                 failed.request == 0 && failed.pass == 0 && failed.version &&
                                 fixture.GetBeginAttempts() == 0 &&
                                 fixture.GetSubmitAttempts() == 0,
                             "capture storage allocation must fail before command acquisition");

        auto cancelled = Take<ExecutionBatch>(record(pool, 1));
        origo::core::Require(!cancelled.GetRecordingError() && !cancelled.Cancel() &&
                                 !cancelled.GetRunRecord().point &&
                                 state.GetSnapshot().stateRevision == 0,
                             "cancel must not publish observations or external state");

        auto retry = Take<ExecutionBatch>(record(pool, 1));
        const auto& recorded = retry.GetRunRecord().captures;
        constexpr rhi::AccessScope copyWrite{rhi::PipelineStage::Copy, rhi::Access::CopyWrite};
        constexpr rhi::AccessScope hostRead{rhi::PipelineStage::Host, rhi::Access::HostRead};
        origo::core::Require(
            recorded.size() == 1 && recorded.front().captureIndex == 0 &&
                recorded.front().capture.pass == 0 &&
                recorded.front().capture.position == PassBoundary::After &&
                recorded.front().readbackSource == copyWrite &&
                recorded.front().readbackDestination == hostRead,
            "the capture record retains its observation index and recorded readback scopes");
        fixture.RejectNextSubmit();
        origo::core::Require(
            std::holds_alternative<SubmitNotEnqueued>(retry.Submit()) &&
                !retry.GetRunRecord().point,
            "a not-enqueued capture retains its exact batch and still has no submission point");
        auto sent = Take(retry.Submit());
        origo::core::Require(
            sent.point.GetValue() == 1 && sent.captures.size() == 1 &&
                sent.captures.front().GetPoint()->GetValue() == 1 &&
                state.GetSnapshot().ranges.front().layout == rhi::ImageLayout::ColorAttachment &&
                std::holds_alternative<rhi::RhiError>(sent.captures.front().Read()),
            "capture must settle with the actual batch and preserve the declared final layout");

        sent.captures.front().Discard();
        origo::core::Require(std::get<CaptureDiagnostic>(record(pool, 1)).code ==
                                 CaptureErrorCode::BudgetExceeded,
                             "discarding the CPU request cannot reuse GPU work still in flight");
        fixture.Complete(sent.point);
        auto completed = Take<ExecutionBatch>(record(pool, 1));
        auto again = Take(completed.Submit());
        fixture.Complete(again.point);
        const auto occupied = std::get<CaptureDiagnostic>(record(pool, 1));
        origo::core::Require(occupied.code == CaptureErrorCode::BudgetExceeded && occupied.busy,
                             "GPU completion alone cannot recycle a live observation");
        const auto capture = Take(again.captures.front().Read());
        origo::core::Require(
            capture.extent == rhi::Extent2D{kColor.width, kColor.height} &&
                capture.bytes.size() == rhi::GetRgba8RowBytes(kColor.width) * kColor.height &&
                capture.capture.version.version > 0 &&
                capture.point.GetValue() == again.point.GetValue(),
            "capture must map its readback record with the selected version and actual point");
        auto reusable = Take<ExecutionBatch>(record(pool, 1));
        origo::core::Require(!reusable.GetRecordingError() && !reusable.Cancel() &&
                                 !fixture.HasBackendViolations(),
                             "capture slots are reusable after GPU completion and CPU consumption");
    }

    void TestCapturePreservesPassSynchronizationError()
    {
        rhi::test::TestDevice fixture(rhi::BindlessDesc{12, 4});
        auto& device = fixture.GetDevice();
        auto desc = kColor;
        desc.usage = desc.usage | rhi::TextureUsage::Sampled;
        auto texture = Take(device.CreateTexture(desc));
        constexpr TextureRange color{};
        constexpr rhi::AccessScope fragmentRead{rhi::PipelineStage::FragmentShader,
                                                rhi::Access::ShaderRead};
        ImportedResource state(
            texture.GetHandle(),
            {.ranges = {{color, 1, rhi::ImageLayout::ShaderReadOnly, fragmentRead}}});
        Graph graph;
        const auto source =
            graph.ImportTexture("Source", texture.GetHandle(), desc, state.GetSnapshot());
        const auto target = graph.CreateTexture("Target", kColor);
        const auto draw = graph.AddPass("Read in vertex", PassKind::Graphics);
        const auto read =
            graph.Read(draw, source, {Usage::Sampled, rhi::PipelineStage::VertexShader}, color);
        static_cast<void>(graph.UseAttachment(draw, target, color, {}));
        const auto plan = Take(graph.Compile());
        const std::array imports{ImportBinding{source.GetResourceIndex(), state}};
        const std::array requests{CaptureRequest{read, PassBoundary::Before, color}};
        const auto footprint = Take(device.GetCopyFootprint(desc));
        CapturePool pool(device, {1, footprint.sizeBytes});
        const auto result = RecordOffscreen(plan, device, imports, {}, nullptr, pool, requests);
        const auto* error = std::get_if<rhi::RhiError>(&result);
        origo::core::Require(
            error && error->message.ends_with("lacks visibility for Vertex"),
            "a capture of the same range must preserve the pass's missing visibility");
    }

    void TestCaptureReplacesOversizedSlot()
    {
        rhi::test::TestDevice fixture;
        auto& device = fixture.GetDevice();
        auto largeDesc = kColor;
        largeDesc.height *= 2;
        auto large = Take(device.CreateTexture(largeDesc));
        auto small = Take(device.CreateTexture(kColor));
        ImportedResource largeState(large.GetHandle());
        ImportedResource smallState(small.GetHandle());
        const auto largeBytes = Take(device.GetCopyFootprint(largeDesc)).sizeBytes;
        const auto smallBytes = Take(device.GetCopyFootprint(kColor)).sizeBytes;
        origo::core::Require(smallBytes < largeBytes && smallBytes <= largeBytes - smallBytes,
                             "two small captures must fit in the large slot's byte budget");
        CapturePool pool(device, {2, largeBytes});

        const auto record = [&](const rhi::TextureDesc& desc, rhi::TextureHandle handle,
                                ImportedResource& state, size_t count)
        {
            Graph graph;
            auto image = graph.ImportTexture("Color", handle, desc, state.GetSnapshot());
            std::vector<CaptureRequest> requests;
            for (size_t index = 0; index < count; ++index)
            {
                const auto pass = graph.AddPass("Clear", PassKind::Graphics);
                const auto clear = graph.UseAttachment(pass, image, {}, {});
                image = clear.version;
                requests.push_back({clear.token, PassBoundary::After, TextureRange{}});
            }
            std::ranges::reverse(requests);
            const auto plan = Take(graph.Compile());
            const std::array imports{ImportBinding{image.GetResourceIndex(), state}};
            return RecordOffscreen(plan, device, imports, {}, nullptr, pool, requests);
        };

        auto seed = Take<ExecutionBatch>(record(largeDesc, large.GetHandle(), largeState, 1));
        auto seeded = Take(seed.Submit());
        fixture.Complete(seeded.point);
        static_cast<void>(Take(seeded.captures.front().Read()));

        auto result = record(kColor, small.GetHandle(), smallState, 2);
        origo::core::Require(!std::holds_alternative<CaptureDiagnostic>(result),
                             "the idle oversized slot must leave room for both small captures");
        auto batch = Take(std::move(result));
        auto sent = Take(batch.Submit());
        fixture.Complete(sent.point);
        origo::core::Require(sent.captures.size() == 2, "both distinct captures must be submitted");
        for (size_t index = 0; index < sent.captures.size(); ++index)
        {
            const auto captured = Take(sent.captures[index].Read());
            origo::core::Require(
                captured.capture.pass == index &&
                    captured.capture.requests == std::vector{sent.captures.size() - 1 - index} &&
                    captured.extent == rhi::Extent2D{kColor.width, kColor.height} &&
                    captured.bytes.size() == rhi::GetRgba8RowBytes(kColor.width) * kColor.height,
                "each capture keeps its own readback and pass position");
        }
        origo::core::Require(!fixture.HasBackendViolations(),
                             "capture resizing must preserve backend lifetimes");
    }

    void TestCaptureTransientUsage()
    {
        rhi::test::TestDevice fixture;
        auto& device = fixture.GetDevice();
        TransientPool transients(device);
        const rhi::TextureDesc desc{7, 5, rhi::TextureFormat::Rgba8Unorm,
                                    rhi::TextureUsage::ColorAttachment};
        const auto footprint = Take(device.GetCopyFootprint(desc));
        CapturePool captures(device, {1, footprint.sizeBytes});
        Graph graph;
        const auto target = graph.CreateTexture("Color", desc);
        const auto pass = graph.AddPass("Clear", PassKind::Graphics);
        const auto clear = graph.UseAttachment(pass, target, {}, {});
        const auto plan = Take(graph.Compile());
        auto plain = Take(RecordOffscreen(plan, device, {}, {}, &transients));
        fixture.Complete(Take(plain.Submit()).point);
        const std::array requests{CaptureRequest{clear.token, PassBoundary::After, TextureRange{}}};
        ExecutionIds ids(1);
        constexpr uint64_t kUntouched = UINT64_MAX;
        CommandCounts counts{.passes = kUntouched,
                             .barriers = kUntouched,
                             .baseBarriers = kUntouched,
                             .resolvedBarriers = kUntouched};
        ExecutionObservation observation{ids, ids.Next()};
        observation.commands = &counts;
        const auto before = fixture.GetRecordedBarrierCount();
        auto observed = Take(
            RecordOffscreen(plan, device, {}, {}, &transients, captures, requests, &observation));
        const auto barriers = fixture.GetRecordedBarrierCount() - before;
        origo::core::Require(barriers > 1 && observation.result.key.graph &&
                                 observation.result.status == ExecutionStatus::Recorded,
                             "the capture must record barriers and an independent execution key");
        if constexpr (ORIGO_EXPECT_COMMAND_COUNTS)
        {
            origo::core::Require(counts.passes == 1 && counts.barriers == barriers &&
                                     counts.resolvedBarriers ==
                                         observed.GetSynchronization().barriers.size() &&
                                     counts.baseBarriers == counts.resolvedBarriers &&
                                     counts.resolvedBarriers < barriers,
                                 "count every backend barrier, including capture host visibility");
        }
        else
        {
            origo::core::Require(counts.passes == kUntouched && counts.barriers == kUntouched &&
                                     counts.baseBarriers == kUntouched &&
                                     counts.resolvedBarriers == kUntouched,
                                 "compiled-out instrumentation must not touch caller storage");
        }
        const auto& allocation = observed.GetTransientAllocations().front();
        const bool distinct =
            allocation.allocation != plain.GetTransientAllocations().front().allocation;
        const auto capturedUsage = std::get<rhi::TextureDesc>(allocation.spec).usage;
        const auto cancelled = observed.Cancel();
        origo::core::Require(
            observed.GetRunRecord().schemaVersion == 5 && distinct && !cancelled &&
                allocation.resource == target.GetResourceIndex() && allocation.name == "Color" &&
                capturedUsage == (desc.usage | rhi::TextureUsage::CopySource) &&
                std::get<rhi::TextureDesc>(plan.GetResources().front().spec).usage == desc.usage,
            "captured transient must acquire storage with its augmented usage and matching key");
    }

#if ORIGO_PLATFORM(WINDOWS)
    // Target diagnostic storage, not the checked STL's small iterator proxies.
    constexpr size_t kDiagnosticBytes = sizeof("unable to format this callback diagnostic");
    struct CallbackFailure : std::exception
    {
        const char* what() const noexcept override
        {
            rhi::test::AllocationCounter::FailNextAllocation(kDiagnosticBytes);
            return "unable to format this callback diagnostic";
        }
    };

    void TestWindowRecordingFailure(bool timed)
    {
        rhi::test::TestDevice fixture({}, true);
        auto& device = fixture.GetDevice();
        auto swapchain = fixture.MakeSwapchain({32, 16});
        auto texture = Take(device.CreateTexture(kColor));
        ImportedResource intermediate(texture.GetHandle());
        const auto footprint = Take(device.GetCopyFootprint(kColor));
        CapturePool captures(device, {1, footprint.sizeBytes});
        const auto info = swapchain.GetInfo();
        Graph graph;
        const auto imported = graph.ImportTexture("Intermediate", texture.GetHandle(), kColor, {});
        const auto change = graph.AddPass("Update", PassKind::Graphics);
        const auto updated = graph.UseAttachment(change, imported, {}, {});
        const auto output =
            graph.ImportAcquiredTexture("Window",
                                        {info.extent.width, info.extent.height, info.format,
                                         rhi::TextureUsage::ColorAttachment},
                                        {});
        const auto draw = graph.AddPass("Window color", PassKind::Graphics);
        const auto color = graph.UseAttachment(draw, output, {}, {});
        graph.Export(color.version, {Usage::Present}, TextureRange{});
        const auto plan = Take(graph.Compile());
        const std::array requests{
            CaptureRequest{updated.token, PassBoundary::After, TextureRange{}}};
        const std::array imports{ImportBinding{imported.GetResourceIndex(), intermediate}};
        constexpr uint32_t markers = 2 * (1 + 2);
        GpuTimings timings(device, {1, markers, markers * sizeof(uint64_t), 1});
        TimingRequest request{timings, timed ? TimingMode::All : TimingMode::Off};
        for (bool copyError : {false, true})
        {
            auto image = Take(swapchain.Acquire(0));
            const auto attempts = fixture.GetSubmitAttempts();
            const std::array callbacks{PassCallback{
                draw, GraphicsCallback{[&](GraphicsContext& context)
                                       {
                                           if (!copyError)
                                           {
                                               throw CallbackFailure{};
                                           }
                                           // The first call stores a long diagnostic. Copying it back on the second fails.
                                           static_cast<void>(context.Draw(updated.token, {}, {}));
                                           rhi::test::AllocationCounter::FailNextAllocation(
                                               kDiagnosticBytes);
                                           static_cast<void>(context.Draw(updated.token, {}, {}));
                                       }}}};
            auto batch = Take(RecordWindowed(
                plan, device, swapchain, std::move(image), imports, callbacks,
                RecordingOptions{
                    .capturePool = &captures, .captures = requests, .timing = &request}));
            std::vector<RecordedReadback> readbacks;
            std::vector<CaptureReadback> delivered;
            origo::core::Require(
                !rhi::test::AllocationCounter::ClearPendingFailure() && batch.GetRecordingError() &&
                    batch.GetRecordingFailure() &&
                    batch.GetRecordingFailure()->stage == RecordingStage::Pass &&
                    batch.GetRecordingFailure()->pass == 1 &&
                    batch.GetRecordingError()->kind == rhi::RhiErrorKind::InvalidUsage &&
                    (!copyError ||
                     batch.GetRecordingError()->message.starts_with("draw requires")) &&
                    std::holds_alternative<rhi::RhiError>(
                        batch.SubmitWindow(readbacks, delivered)) &&
                    fixture.GetSubmitAttempts() == attempts,
                "secondary diagnostic failure must preserve the original cancel-only batch");
            fixture.RejectNextSubmit();
            origo::core::Require(std::holds_alternative<ReturnNotEnqueued>(batch.CancelWindow()) &&
                                     batch.HasPendingList() && !batch.GetRunRecord().point &&
                                     timings.Pending() == (timed ? 1u : 0u) && !timings.Poll(),
                                 "return rejection must preserve the acquired image");
            Graph probe;
            const auto source = probe.ImportTexture("Source", texture.GetHandle(), kColor, {});
            const auto pass = probe.AddPass("Clear", PassKind::Graphics);
            const auto target = probe.UseAttachment(pass, source, {}, {});
            const std::array probeRequests{
                CaptureRequest{target.token, PassBoundary::After, TextureRange{}}};
            const auto blocked = RecordOffscreen(Take(probe.Compile()), device, imports, {},
                                                 nullptr, captures, probeRequests);
            origo::core::Require(std::holds_alternative<CaptureDiagnostic>(blocked) &&
                                     std::get<CaptureDiagnostic>(blocked).code ==
                                         CaptureErrorCode::BudgetExceeded,
                                 "a rejected return must not free the capture reservation");
            auto returned = batch.CancelWindow();
            if (auto* sent = std::get_if<rhi::ReturnedImage>(&returned))
            {
                origo::core::Require(Take(swapchain.Present(std::move(sent->image))) ==
                                             rhi::PresentStatus::Presented &&
                                         fixture.GetSubmitAttempts() == attempts + 2,
                                     "only the two return attempts may reach the queue");
                fixture.Complete(sent->point);
            }
            else
            {
                origo::core::Require(std::holds_alternative<rhi::ReleasedImage>(returned),
                                     "the retry must release or return the image");
            }
            origo::core::Require(
                !batch.HasPendingList() && !batch.GetRunRecord().point &&
                    !intermediate.GetLastUse() && intermediate.GetSnapshot() == ImportSnapshot{} &&
                    delivered.empty() && readbacks.empty() && !timings.Pending() && !timings.Poll(),
                "cancelled work must never publish");
        }
        origo::core::Require(Take(swapchain.Rebuild({40, 24})) == rhi::RebuildStatus::Rebuilt &&
                                 !fixture.HasBackendViolations(),
                             "acquisition must be settled before rebuild");
    }
#endif

    void TestWindowSettlement(bool timed)
    {
        rhi::test::TestDevice fixture({}, true);
        auto& device = fixture.GetDevice();
        auto swapchain = fixture.MakeSwapchain({32, 16});
        auto texture = Take(device.CreateTexture(kColor));
        ImportedResource intermediate(texture.GetHandle());
        auto first = RecordClear(device, texture.GetHandle(), intermediate);
        const auto sceneSubmission = Take(first.Submit());
        const auto footprint = Take(device.GetCopyFootprint(kColor));
        CapturePool captures(device, {1, footprint.sizeBytes});
        CapturePool tiny(device, {1, footprint.sizeBytes - 1});
        constexpr uint32_t markers = 2 * (1 + 2);
        GpuTimings timings(device, {1, markers, markers * sizeof(uint64_t), 1});
        TimingRequest timing{timings, timed ? TimingMode::All : TimingMode::Off};
        const auto compile = [&](bool exportPresent)
        {
            const auto info = swapchain.GetInfo();
            Graph graph;
            const auto imported = graph.ImportTexture("Intermediate", texture.GetHandle(), kColor,
                                                      intermediate.GetSnapshot());
            const auto change = graph.AddPass("Update imported content", PassKind::Graphics);
            const auto updated = graph.UseAttachment(change, imported, {}, {});
            const auto output =
                graph.ImportAcquiredTexture("Window",
                                            {info.extent.width, info.extent.height, info.format,
                                             rhi::TextureUsage::ColorAttachment},
                                            {});
            const auto draw = graph.AddPass("Window color", PassKind::Graphics);
            const auto color = graph.UseAttachment(draw, output, {}, {.clearColor = {0, 1, 1, 1}});
            if (exportPresent)
            {
                graph.Export(color.version, {Usage::Present}, TextureRange{});
            }
            return std::pair{
                Take(graph.Compile()),
                std::array{CaptureRequest{updated.token, PassBoundary::After, TextureRange{}},
                           CaptureRequest{color.token, PassBoundary::After, TextureRange{}}}};
        };
        const auto build = [&](rhi::AcquiredImage&& image, bool exportPresent, CapturePool& pool,
                               bool captureAcquired = false)
        {
            const auto [plan, requests] = compile(exportPresent);
            const std::array imports{ImportBinding{0, intermediate}};
            return RecordWindowed(plan, device, swapchain, std::move(image), imports, {},
                                  RecordingOptions{.capturePool = &pool,
                                                   .captures = std::span{requests}.subspan(
                                                       captureAcquired ? 1 : 0, 1),
                                                   .timing = &timing});
        };

        auto image = Take(swapchain.Acquire(0));
        rhi::test::TestDevice other;
        origo::core::Require(
            swapchain.ValidateAcquiredImage(other.GetDevice().GetGraphicsQueue(), image)
                .has_value(),
            "a different queue cannot adopt the outstanding image");
        origo::core::Require(
            std::holds_alternative<rhi::RhiError>(build(std::move(image), false, captures)) &&
                !swapchain.ValidateAcquiredImage(device.GetGraphicsQueue(), image) &&
                intermediate.GetSnapshot().stateRevision == 1,
            "window preflight must leave the original image with the caller");
        const auto rejectAcquired = build(std::move(image), true, captures, true);
        const auto rejectBudget = build(std::move(image), true, tiny);
        origo::core::Require(
            std::get<CaptureDiagnostic>(rejectAcquired).code ==
                    CaptureErrorCode::UnsupportedTarget &&
                std::get<CaptureDiagnostic>(rejectBudget).code ==
                    CaptureErrorCode::BudgetExceeded &&
                !swapchain.ValidateAcquiredImage(device.GetGraphicsQueue(), image),
            "capture preflight must diagnose unsupported targets and budgets without taking the "
            "image");
        auto second = Take(build(std::move(image), true, captures));
        std::vector<RecordedReadback> readbacks;
        std::vector<CaptureReadback> submittedCaptures;
        fixture.RejectNextSubmit();
        origo::core::Require(
            !second.GetRecordingError() &&
                std::holds_alternative<SubmitNotEnqueued>(
                    second.SubmitWindow(readbacks, submittedCaptures)) &&
                readbacks.empty() && submittedCaptures.empty() && !second.GetRunRecord().point &&
                second.GetRunRecord().captures.size() == 1 &&
                intermediate.GetSnapshot().stateRevision == 1,
            "image not enqueued must retain the acquired token and import candidates");
#if ORIGO_PLATFORM(WINDOWS)
        rhi::test::AllocationCounts counts;
#endif
        auto outputSubmission = [&]
        {
#if ORIGO_PLATFORM(WINDOWS)
            rhi::test::AllocationCounter counter(fixture, fixture.GetLastSubmittedValue() + 1,
                                                 counts);
#endif
            return Take(second.SubmitWindow(readbacks, submittedCaptures));
        }();
#if ORIGO_PLATFORM(WINDOWS)
        origo::core::Require(!counts.afterEnqueue,
                             "timing must not allocate after window submission");
#endif
        const auto committed = intermediate.GetSnapshot();
        origo::core::Require(
            Take(device.GetGraphicsQueue().Query(outputSubmission.point)) ==
                rhi::CompletionStatus::Pending,
            "the output submission state must publish without the GPU completion gate");
        origo::core::Require(
            outputSubmission.point.GetValue() == sceneSubmission.point.GetValue() + 1 &&
                intermediate.GetLastUse()->GetValue() == outputSubmission.point.GetValue() &&
                committed.stateRevision == 2 && fixture.GetPresentAttempts() == 0 &&
                submittedCaptures.size() == 1 &&
                submittedCaptures.front().GetPoint()->GetValue() ==
                    outputSubmission.point.GetValue() &&
                std::holds_alternative<rhi::RhiError>(submittedCaptures.front().Read()),
            "the window submit publishes once and leaves presentation to the caller");
        fixture.RejectNextPresent();
        auto refused =
            std::get<rhi::PresentNotEnqueued>(swapchain.Present(std::move(outputSubmission.image)));
        const auto presents = fixture.GetPresentAttempts();
        origo::core::Require(
            Take(swapchain.Present(std::move(refused.image))) == rhi::PresentStatus::Presented &&
                fixture.GetPresentAttempts() == presents + 1 &&
                fixture.GetLastSubmittedValue() == outputSubmission.point.GetValue() &&
                intermediate.GetSnapshot() == committed,
            "host retry must only re-present the same image");
        fixture.Complete(outputSubmission.point);
        const auto sample = timings.Poll();
        origo::core::Require(
            timed == static_cast<bool>(sample) && !timings.Pending() &&
                (!timed || (!sample->error &&
                            sample->point->GetValue() == outputSubmission.point.GetValue() &&
                            sample->plan.passes.size() == 2)),
            "only the actual output submission can deliver timing");
        origo::core::Require(Take(submittedCaptures.front().Read()).extent ==
                                 rhi::Extent2D{kColor.width, kColor.height},
                             "the output submission capture becomes readable at completion");

        auto another = Take(swapchain.Acquire(0));
        auto cancelled = Take(build(std::move(another), true, captures));
        const auto submitsBeforeFailure = fixture.GetSubmitAttempts();
        const auto presentsBeforeFailure = fixture.GetPresentAttempts();
        fixture.FailNextEnd();
        const auto failed = cancelled.SubmitWindow(readbacks, submittedCaptures);
        const auto* error = std::get_if<rhi::RhiError>(&failed);
        origo::core::Require(
            error && error->operation == "fake end" &&
                fixture.GetSubmitAttempts() == submitsBeforeFailure,
            "window command finalization failure must return before native submit");
        fixture.FailNextReset();
        const auto resetFailure = cancelled.CancelWindow();
        const auto* resetRetry = std::get_if<ReturnNotEnqueued>(&resetFailure);
        origo::core::Require(
            resetRetry && resetRetry->error.operation == "fake reset" &&
                fixture.GetSubmitAttempts() == submitsBeforeFailure &&
                std::holds_alternative<rhi::RhiError>(device.GetGraphicsQueue().Begin()) &&
                !cancelled.GetRunRecord().point && intermediate.GetSnapshot() == committed,
            "a failed return reset must keep the reserved batch without publishing or enqueuing");
        fixture.RejectNextSubmit();
        const auto rejected = cancelled.CancelWindow();
        const auto* retry = std::get_if<ReturnNotEnqueued>(&rejected);
        origo::core::Require(
            retry && retry->error.operation == "fake submit" &&
                std::holds_alternative<rhi::RhiError>(
                    cancelled.SubmitWindow(readbacks, submittedCaptures)) &&
                fixture.GetSubmitAttempts() == submitsBeforeFailure + 1 &&
                fixture.GetLastSubmittedValue() == outputSubmission.point.GetValue() &&
                fixture.GetPresentAttempts() == presentsBeforeFailure,
            "a failed return must keep both tokens in the original cancel-only batch");
        auto returned = std::get<rhi::ReturnedImage>(cancelled.CancelWindow());
        origo::core::Require(
            Take(swapchain.Present(std::move(returned.image))) == rhi::PresentStatus::Presented &&
                returned.point.GetValue() == outputSubmission.point.GetValue() + 1 &&
                fixture.GetSubmitAttempts() == submitsBeforeFailure + 2 &&
                fixture.GetPresentAttempts() == presentsBeforeFailure + 1 &&
                !cancelled.GetRunRecord().point && intermediate.GetSnapshot() == committed &&
                intermediate.GetLastUse()->GetValue() == outputSubmission.point.GetValue(),
            "return-only work must not settle a business capture or import");
        fixture.Complete(returned.point);
        const auto generation = swapchain.GetInfo().generation;
        origo::core::Require(Take(swapchain.Rebuild({})) == rhi::RebuildStatus::Deferred &&
                                 Take(swapchain.Rebuild({40, 24})) == rhi::RebuildStatus::Rebuilt &&
                                 swapchain.GetInfo().generation > generation &&
                                 !fixture.HasBackendViolations(),
                             "window recreation must be possible after settling the old acquire");
    }

    enum class CopyRecording
    {
        Empty,
        Partial,
        InvalidToken,
        Full,
        Adjacent
    };

    void TestCopyCoverage(CopyRecording recording)
    {
        rhi::test::TestDevice fixture;
        auto& device = fixture.GetDevice();
        auto upload = Take(device.CreateBuffer(kUpload));
        auto work = Take(device.CreateBuffer(kWork));
        auto readback = Take(device.CreateReadbackBuffer(kBytes.sizeBytes));
        std::array<std::byte, kBytes.sizeBytes> expected{};
        for (size_t index = 0; index < expected.size(); ++index)
        {
            expected[index] = static_cast<std::byte>(index + 3);
        }
        origo::core::Require(!device.WriteBuffer(upload.GetHandle(), 0, expected),
                             "CPU upload failed");

        ImportedResource source(upload.GetHandle(), {.ranges = {{kBytes, 1}}});
        ImportedResource middle(work.GetHandle());
        ImportedResource host(readback.GetHandle());
        Graph graph;
        const auto input =
            graph.ImportBuffer("Upload", upload.GetHandle(), kUpload, source.GetSnapshot());
        const auto temporary = graph.ImportBuffer("Work", work.GetHandle(), kWork, {});
        const auto output = graph.ImportBuffer("Readback", readback.GetHandle(), kReadback, {});
        const auto uploadPass = graph.AddPass("Upload", PassKind::Copy);
        const auto src = graph.Read(uploadPass, input, {Usage::CopySource}, kBytes);
        constexpr uint64_t half = kBytes.sizeBytes / 2;
        const std::array halves{rhi::BufferRange{0, half}, rhi::BufferRange{half, half}};
        const auto dst = recording == CopyRecording::Adjacent
                             ? graph.Write(uploadPass, temporary, {Usage::CopyDestination}, halves,
                                           WriteCoverage::FullOverwrite)
                             : graph.Write(uploadPass, temporary, {Usage::CopyDestination}, kBytes,
                                           WriteCoverage::FullOverwrite);
        const auto downloadPass = graph.AddPass("Read", PassKind::Copy);
        const auto workSrc = graph.Read(downloadPass, dst.version, {Usage::CopySource}, kBytes);
        const auto rbDst = graph.Write(downloadPass, output, {Usage::CopyDestination}, kBytes,
                                       WriteCoverage::FullOverwrite);
        graph.Export(rbDst.version, {Usage::HostRead}, kBytes);

        const auto plan = Take(graph.Compile());
        const std::array imports{ImportBinding{input.GetResourceIndex(), source},
                                 ImportBinding{temporary.GetResourceIndex(), middle},
                                 ImportBinding{output.GetResourceIndex(), host}};
        const std::array callbacks{
            PassCallback{
                uploadPass,
                CopyCallback{
                    [&](CopyContext& copy)
                    {
                        if (recording == CopyRecording::InvalidToken)
                        {
                            static_cast<void>(copy.CopyBuffer(workSrc, dst.token, {0, 0, half}));
                        }
                        else if (recording == CopyRecording::Adjacent)
                        {
                            static_cast<void>(
                                copy.CopyBuffer(src, dst.token, {0, 0, kBytes.sizeBytes}));
                        }
                        else if (recording != CopyRecording::Empty)
                        {
                            static_cast<void>(copy.CopyBuffer(src, dst.token, {0, 0, half}));
                        }
                        if (recording == CopyRecording::Full)
                        {
                            static_cast<void>(copy.CopyBuffer(src, dst.token, {half, half, half}));
                        }
                    }}},
            PassCallback{downloadPass, CopyCallback{[&](CopyContext& copy)
                                                    {
                                                        static_cast<void>(copy.CopyBuffer(
                                                            workSrc, rbDst.token,
                                                            {0, 0, kBytes.sizeBytes}));
                                                    }}}};
        ExecutionIds ids(11);
        CommandCounts counts;
        ExecutionObservation observation{ids, ids.Next()};
        observation.commands = &counts;
        auto batch =
            Take(RecordOffscreen(plan, device, imports, callbacks, nullptr, {}, &observation));
        const auto bytes = std::get<uint64_t>(counts.bufferCopyBytes.Value());
        if (recording != CopyRecording::Full && recording != CopyRecording::Adjacent)
        {
            origo::core::Require(
                observation.result.status == ExecutionStatus::Failed && !observation.result.point &&
                    !counts.passes &&
                    bytes == (ORIGO_EXPECT_COMMAND_COUNTS && recording == CopyRecording::Partial
                                  ? half
                                  : 0),
                "failed passes count only their successful copies");
            const bool failed = batch.GetRecordingError().has_value();
            const bool cannotSubmit = std::holds_alternative<rhi::RhiError>(batch.Submit());
            const bool cancelled = !batch.Cancel();
            origo::core::Require(
                failed && cannotSubmit && cancelled && !fixture.GetSubmitAttempts() &&
                    !middle.GetLastUse() && !host.GetLastUse(),
                "failed coverage or an ignored context error poisons the entire batch");
            return;
        }
        const auto countedPasses = ORIGO_EXPECT_COMMAND_COUNTS ? 2u : 0u;
        origo::core::Require(counts.passes == countedPasses &&
                                 bytes == countedPasses * kBytes.sizeBytes,
                             "split and adjacent copies must report the same logical bytes");
        const auto result = Take(batch.Submit(&observation));
        fixture.Complete(result.point);
        auto mapping =
            Take(device.MapReadback(readback.GetHandle(), result.readbacks.at(0).record));
        origo::core::Require(std::ranges::equal(expected, mapping.GetBytes()) &&
                                 host.GetSnapshot().ranges.size() == 1,
                             "two disjoint copies establish the complete expected range");
        constexpr rhi::AccessScope copyRead{rhi::PipelineStage::Copy, rhi::Access::CopyRead};
        origo::core::Require(
            source.GetSnapshot().ranges[0].contentRevision == 1 &&
                source.GetSnapshot().ranges[0].lastAccess == copyRead &&
                source.GetSnapshot().stateRevision > 1,
            "a read publishes its scope and advances state while preserving the content revision");
        origo::core::Require(!fixture.HasBackendViolations(),
                             "the fake backend observed no lifetime violation");

        const auto stale =
            RecordOffscreen(plan, device, imports, callbacks, nullptr, {}, &observation);
        origo::core::Require(std::holds_alternative<rhi::RhiError>(stale) &&
                                 !observation.result.key.graph && !observation.result.point &&
                                 !counts.passes,
                             "an expired import snapshot must fail preflight");
    }

    void TestPool()
    {
        rhi::test::TestDevice fixture;
        auto& device = fixture.GetDevice();
        {
            TransientPool pool(device);
            const auto record = [&](bool two, const rhi::TextureDesc& desc)
            {
                Graph graph;
                const auto color = graph.CreateTexture("Color", desc);
                const auto pass = graph.AddPass("Clear", PassKind::Graphics);
                static_cast<void>(graph.UseAttachment(pass, color, {}, {}));
                if (two)
                {
                    const auto other = graph.CreateTexture("Other", kColor);
                    const auto next = graph.AddPass("Clear other", PassKind::Graphics);
                    static_cast<void>(graph.UseAttachment(next, other, {}, {}));
                }
                const auto plan = Take(graph.Compile());
                return Take(RecordOffscreen(plan, device, {}, {}, &pool));
            };

            auto first = record(true, kColor);
            const auto allocations = first.GetTransientAllocations();
            origo::core::Require(allocations.size() == 2 &&
                                     allocations[0].allocation != allocations[1].allocation,
                                 "different transient resources in one batch must not alias");
            const auto firstId = allocations[0].allocation;
            const auto releasedWhileRecording = Take(pool.Trim());
            const auto submitted = Take(first.Submit());
            origo::core::Require(releasedWhileRecording == 0 && Take(pool.Trim()) == 0,
                                 "trim cannot release pending or in-flight objects");

            auto second = record(false, kColor);
            const auto secondId = second.GetTransientAllocations().front().allocation;
            origo::core::Require(secondId != firstId && secondId != allocations[1].allocation &&
                                     !second.Cancel(),
                                 "an incomplete point cannot make an allocation available");
            fixture.Complete(submitted.point);

            auto renamed = kColor;
            renamed.debugName = "Reused color";
            auto retry = record(false, renamed);
            const auto barrier = retry.GetSynchronization().barriers.front();
            const auto reused = retry.GetTransientAllocations().front().allocation;
            origo::core::Require(!retry.Cancel(), "cancel did not release its lease");
            origo::core::Require(
                reused == firstId && barrier.texture &&
                    barrier.texture->before == rhi::ImageLayout::ColorAttachment,
                "completed storage retains its layout when reused under a different debug name");

            Graph fresh;
            const auto contents = fresh.CreateTexture("Reused storage", kColor);
            const auto read = fresh.AddPass("Copy old data", PassKind::Copy);
            static_cast<void>(fresh.Read(read, contents, {Usage::CopySource}, TextureRange{}));
            const auto invalid = std::get<GraphDiagnostic>(fresh.Compile());
            origo::core::Require(
                invalid.code == DiagnosticCode::UndefinedRead,
                "old storage contents cannot initialize a new transient graph version");
            origo::core::Require(Take(pool.Trim()) == 3,
                                 "completed and cancelled allocations were not reclaimed");
        }
        origo::core::Require(!std::move(device).Shutdown() && !fixture.HasBackendViolations(),
                             "destroy the pool before device shutdown");
    }

    void TestCpuWritePublication()
    {
        const rhi::BufferDesc uploadDesc{48, rhi::MemoryUsage::Upload,
                                         rhi::BufferUsage::CopySource};
        constexpr rhi::BufferRange consumed{8, 16};
        rhi::test::TestDevice fixture;
        auto& device = fixture.GetDevice();
        auto buffer = Take(device.CreateBuffer(uploadDesc));
        auto physical = Take(device.CreateBuffer(kWork));
        ImportedResource owner(buffer.GetHandle());
        ImportedResource destination(physical.GetHandle());
        std::array<std::byte, 32> data{};

        const auto compile = [&](Graph& graph, const ImportSnapshot& initial)
        {
            const auto source =
                graph.ImportBuffer("CPU input", buffer.GetHandle(), uploadDesc, initial);
            const auto target = graph.ImportBuffer("Copy target", physical.GetHandle(), kWork,
                                                   destination.GetSnapshot());
            const auto pass = graph.AddPass("Copy", PassKind::Copy);
            const auto read = graph.Read(pass, source, {Usage::CopySource}, consumed);
            const auto written = graph.Write(pass, target, {Usage::CopyDestination}, kBytes,
                                             WriteCoverage::FullOverwrite);
            return PassCallback{pass, CopyCallback{[=](CopyContext& copy)
                                                   {
                                                       static_cast<void>(copy.CopyBuffer(
                                                           read, written.token, {8, 0, 16}));
                                                   }}};
        };
        origo::core::Require(!owner.WriteBuffer(device, 0, std::span{data}.first(16)),
                             "publish partial CPU data");
        Graph incomplete;
        static_cast<void>(compile(incomplete, owner.GetSnapshot()));
        const auto gap = std::get<GraphDiagnostic>(incomplete.Compile());
        origo::core::Require(gap.code == DiagnosticCode::UndefinedRead &&
                                 gap.range == ResourceRange{rhi::BufferRange{16, 8}},
                             "CPU byte validity must be exact");
        origo::core::Require(!owner.WriteBuffer(device, 16, data), "publish remaining CPU data");

        const auto [plan, callbacks] = [&]
        {
            Graph graph;
            std::array callbacks{compile(graph, owner.GetSnapshot())};
            return std::pair{Take(graph.Compile()), std::move(callbacks)};
        }();
        const std::array imports{ImportBinding{0, owner}, ImportBinding{1, destination}};
        const auto published = owner.GetSnapshot();
        auto pending = Take(RecordOffscreen(plan, device, imports, callbacks));
        const auto busy = owner.WriteBuffer(device, 0, std::span{data}.first(4));
        origo::core::Require(
            busy && busy->kind == rhi::RhiErrorKind::InvalidUsage && !pending.Cancel() &&
                owner.GetSnapshot() == published,
            "pending rejection and cancellation must preserve the CPU publication");
        auto inFlight = Take(RecordOffscreen(plan, device, imports, callbacks));
        const auto submitted = Take(inFlight.Submit());
        const auto before = owner.GetSnapshot();
        const auto queued = owner.WriteBuffer(device, 0, std::span{data}.first(4));
        origo::core::Require(queued && queued->kind == rhi::RhiErrorKind::InvalidUsage &&
                                 owner.GetSnapshot() == before,
                             "in-flight rejection cannot change the snapshot");
        fixture.Complete(submitted.point);

        fixture.FailNextWrite(rhi::RhiErrorKind::Backend);
        const auto failure = owner.WriteBuffer(device, 16, std::span{data}.first(8));
        Graph damaged;
        static_cast<void>(compile(damaged, owner.GetSnapshot()));
        const auto invalid = std::get<GraphDiagnostic>(damaged.Compile());
        origo::core::Require(failure && failure->kind == rhi::RhiErrorKind::Backend &&
                                 invalid.code == DiagnosticCode::UndefinedRead &&
                                 invalid.range == gap.range &&
                                 owner.GetSnapshot().stateRevision > before.stateRevision,
                             "ambiguous host failure must invalidate only the attempted bytes");
        origo::core::Require(!owner.WriteBuffer(device, 16, std::span{data}.first(8)),
                             "rewrite the invalidated bytes");
        Graph repaired;
        static_cast<void>(compile(repaired, owner.GetSnapshot()));
        static_cast<void>(Take(repaired.Compile()));
        origo::core::Require(std::holds_alternative<rhi::RhiError>(
                                 RecordOffscreen(plan, device, imports, callbacks)),
                             "a graph compiled before the CPU publication cannot record with it");
    }

    void TestTerminalCpuWrite(rhi::RhiErrorKind kind)
    {
        rhi::test::TestDevice fixture;
        auto& device = fixture.GetDevice();
        auto buffer = Take(device.CreateBuffer(kUpload));
        ImportedResource owner(buffer.GetHandle());
        const std::array<std::byte, 4> data{};
        origo::core::Require(!owner.WriteBuffer(device, 0, data),
                             "publish successful CPU writes before the fault");
        const auto before = owner.GetSnapshot();
        fixture.FailNextWrite(kind);
        const auto error = owner.WriteBuffer(device, 0, data);
        const auto retry = owner.WriteBuffer(device, 0, data);
        origo::core::Require(error && error->kind == kind && retry && retry->kind == kind &&
                                 owner.GetSnapshot() == before,
                             "terminal CPU failure cannot publish or recover through a rewrite");
    }

    void TestReadViewReuse()
    {
        using Kind = rhi::DescriptorKind;
        using Stage = rhi::PipelineStage;
        constexpr uint32_t kUsableSlots = 4;
        constexpr uint32_t kNullSlotCount = 1;
        constexpr uint32_t kSamplerCapacity = 3;
        constexpr size_t kDrawCount = 5;
        constexpr size_t kDispatchCount = 7;
        ExecutionIds ids(13);
        CommandCounts counts;
        ExecutionObservation observation{ids, ids.Next()};
        observation.commands = &counts;
        const rhi::TextureDesc sampledDesc{kColor.width, kColor.height, kColor.format,
                                           rhi::TextureUsage::ColorAttachment |
                                               rhi::TextureUsage::Sampled};
        const rhi::BufferDesc inputDesc{kBytes.sizeBytes, rhi::MemoryUsage::Dynamic,
                                        rhi::BufferUsage::ShaderRead};
        const rhi::DrawArguments drawArgs{
            .vertexCount = 3,
            .viewport = {0, 0, static_cast<float>(kColor.width), static_cast<float>(kColor.height)},
            .scissor = {0, 0, kColor.width, kColor.height}};
        constexpr std::array<uint32_t, 2> push{};
        constexpr std::array<std::byte, 4> fakeShader{};
        const auto shader = [&](rhi::ShaderStage stage)
        {
            return rhi::PipelineShader{stage,
                                       rhi::ShaderProfile::VulkanSpirv16,
                                       rhi::BindlessStrategy::VulkanMutableV1,
                                       "main",
                                       fakeShader,
                                       0,
                                       sizeof(push)};
        };

        rhi::test::TestDevice fixture(
            rhi::BindlessDesc{kNullSlotCount + kUsableSlots, kSamplerCapacity});
        auto& device = fixture.GetDevice();
        TransientPool pool(device);
        auto input = Take(device.CreateBuffer(inputDesc));
        ImportedResource owner(input.GetHandle());
        origo::core::Require(
            !owner.WriteBuffer(device, 0, std::array<std::byte, kBytes.sizeBytes>{}),
            "publish the shader-readable buffer");
        const auto graphics = Take(device.CreateGraphicsPipeline(
            {shader(rhi::ShaderStage::Vertex), shader(rhi::ShaderStage::Fragment)}));
        const auto compute =
            Take(device.CreateComputePipeline({shader(rhi::ShaderStage::Compute), {1, 1, 1}}));
        const auto drawPipeline = graphics.GetHandle();
        const auto computePipeline = compute.GetHandle();
        const auto pushBytes = std::as_bytes(std::span{push});

        const auto record = [&]
        {
            Graph graph;
            const auto values =
                graph.ImportBuffer("Values", input.GetHandle(), inputDesc, owner.GetSnapshot());
            const auto sampled = graph.CreateTexture("Sampled", sampledDesc);
            const auto clear = graph.AddPass("Initialize sampled texture", PassKind::Graphics);
            const auto initialized = graph.UseAttachment(clear, sampled, {}, {});
            const auto draw = graph.AddPass("Read in draws", PassKind::Graphics);
            const auto target = graph.CreateTexture("Color", kColor);
            const auto color = graph.UseAttachment(draw, target, {}, {});
            const auto drawInput =
                graph.Read(draw, values, {Usage::ShaderResource, Stage::VertexShader}, kBytes);
            const auto sample = graph.Read(draw, initialized.version,
                                           {Usage::Sampled, Stage::FragmentShader}, TextureRange{});
            const auto dispatch = graph.AddPass("Read in dispatches", PassKind::Compute);
            const auto computeInput =
                graph.Read(dispatch, values, {Usage::ShaderResource, Stage::ComputeShader}, kBytes);
            const std::array imports{ImportBinding{values.GetResourceIndex(), owner}};
            const std::array callbacks{
                PassCallback{
                    draw,
                    GraphicsCallback{[=](GraphicsContext& context)
                                     {
                                         const std::array views{
                                             ViewBinding{drawInput, Kind::RawBufferSrv, 0, kBytes},
                                             ViewBinding{sample, Kind::SampledTexture,
                                                         sizeof(uint32_t)}};
                                         for (size_t i = 0; i < kDrawCount; ++i)
                                         {
                                             static_cast<void>(
                                                 context.Draw(color.token, drawPipeline, drawArgs,
                                                              {.push = pushBytes, .views = views}));
                                         }
                                     }}},
                PassCallback{dispatch,
                             ComputeCallback{
                                 [=](ComputeContext& context)
                                 {
                                     const std::array views{
                                         ViewBinding{computeInput, Kind::RawBufferSrv, 0, kBytes},
                                         ViewBinding{computeInput, Kind::StructuredBufferSrv,
                                                     sizeof(uint32_t), kBytes, sizeof(uint32_t)}};
                                     for (size_t i = 0; i < kDispatchCount; ++i)
                                     {
                                         static_cast<void>(
                                             context.Dispatch(computePipeline, {2, 3, 4},
                                                              {.push = pushBytes, .views = views}));
                                     }
                                 }}}};
            auto batch = Take(RecordOffscreen(Take(graph.Compile()), device, imports, callbacks,
                                              &pool, {}, &observation));
            const auto dispatches = ORIGO_EXPECT_COMMAND_COUNTS ? kDispatchCount : 0;
            origo::core::Require(
                counts.draws == (ORIGO_EXPECT_COMMAND_COUNTS ? kDrawCount : 0) &&
                    counts.dispatches == dispatches &&
                    std::get<uint64_t>(counts.dispatchGroups.Value()) == 2 * 3 * 4 * dispatches,
                "count each draw, dispatch and group once per instrumented recording");
            return batch;
        };

        const auto extra = [&]
        {
            return device.CreateRawBufferSrv(input.GetHandle(),
                                             {kBytes.offsetBytes, kBytes.sizeBytes});
        };
        const auto full = [&]
        {
            const auto allocation = extra();
            const auto* error = std::get_if<rhi::RhiError>(&allocation);
            return error && error->kind == rhi::RhiErrorKind::OutOfDescriptors;
        };
        const auto checkReclaimed = [&]
        {
            std::array<rhi::OwnedDescriptor<Kind::RawBufferSrv>, kUsableSlots> views;
            for (auto& view : views)
            {
                view = Take(extra());
            }
            origo::core::Require(full(),
                                 "all user descriptor slots must be reusable after settlement");
        };
        const auto checkCommands = [&](size_t first)
        {
            const auto bindings = fixture.GetRecordedDescriptorIndices();
            origo::core::Require(bindings.size() == first + kDrawCount + kDispatchCount,
                                 "every draw and dispatch must bind its descriptor references");
            const auto commands = std::span{bindings}.subspan(first);
            const auto& drawViews = commands.front();
            const auto& dispatchViews = commands[kDrawCount];
            origo::core::Require(
                drawViews.size() == 2 && dispatchViews.size() == 2 &&
                    std::ranges::all_of(commands.first(kDrawCount),
                                        [&](const auto& view) { return view == drawViews; }) &&
                    std::ranges::all_of(commands.subspan(kDrawCount),
                                        [&](const auto& view) { return view == dispatchViews; }),
                "each command must register both reused descriptor indices");
            std::array indices{drawViews[0], drawViews[1], dispatchViews[0], dispatchViews[1]};
            std::ranges::sort(indices);
            origo::core::Require(std::ranges::adjacent_find(indices) == indices.end(),
                                 "each pass and descriptor kind must get its own physical view");
        };

        auto cancelled = record();
        const auto cancelError = cancelled.GetRecordingError();
        fixture.RejectNextSubmit();
        const bool heldAfterRejection =
            std::holds_alternative<SubmitNotEnqueued>(cancelled.Submit(&observation)) &&
            cancelled.HasPendingList() && full() && !owner.GetLastUse() && Take(pool.Trim()) == 0 &&
            !cancelled.GetRunRecord().point;
        origo::core::Require(
            !cancelled.Cancel() && !cancelError && heldAfterRejection && !owner.GetLastUse() &&
                !cancelled.HasPendingList() && !fixture.GetLastSubmittedValue() &&
                fixture.GetSubmitAttempts() == 1,
            "a rejected batch must hold four slots until cancellation without publishing");
        checkCommands(0);
        checkReclaimed();

        auto submitted = record();
        origo::core::Require(!submitted.GetRecordingError(),
                             "record the same pass views after cancellation");
        const auto point = Take(submitted.Submit(&observation)).point;
        origo::core::Require(full(),
                             "submitted descriptors must stay reserved before GPU completion");
        checkCommands(kDrawCount + kDispatchCount);
        fixture.Complete(point);
        origo::core::Require(Take(device.GetGraphicsQueue().Query(point)) ==
                                 rhi::CompletionStatus::Completed,
                             "observe completion before reclaiming descriptor slots");
        checkReclaimed();
        origo::core::Require(!fixture.HasBackendViolations(),
                             "reused descriptors must stay live for GPU work");
    }

    void TestShaderInputs()
    {
        using origo::core::Require;
        using Word = uint32_t;
        struct Push
        {
            Word left, right, capacity;
        };
        constexpr uint32_t kLeft = offsetof(Push, left);
        constexpr uint32_t kRight = offsetof(Push, right);
        constexpr uint32_t kCapacity = offsetof(Push, capacity);
        constexpr uint64_t kProgram = 13, kVariant = 17;
        constexpr std::array<std::byte, 4> fakeShader{};
        rhi::test::TestDevice fixture(rhi::BindlessDesc{12, 4});
        auto& device = fixture.GetDevice();
        TransientPool pool(device);
        const auto pipeline = Take(device.CreateComputePipeline(
            {{rhi::ShaderStage::Compute, rhi::ShaderProfile::VulkanSpirv16,
              rhi::BindlessStrategy::VulkanMutableV1, "main", fakeShader, 0, sizeof(Push)},
             {1, 1, 1}}));
        Graph graph;
        constexpr uint64_t kHalfBytes = 256;
        constexpr rhi::BufferRange full{0, 2 * kHalfBytes};
        constexpr auto usage = rhi::BufferUsage::ShaderReadWrite;
        const auto a = graph.CreateBuffer("A", {full.sizeBytes, rhi::MemoryUsage::GpuOnly, usage});
        const auto b = graph.CreateBuffer("B", {full.sizeBytes, rhi::MemoryUsage::GpuOnly, usage});
        const auto pass = graph.AddPass("Outputs", PassKind::Compute);
        constexpr AccessUse write{Usage::StructuredUav, rhi::PipelineStage::ComputeShader};
        const auto first = graph.Write(pass, a, write, full, WriteCoverage::FullOverwrite);
        const auto second = graph.Write(pass, b, write, full, WriteCoverage::FullOverwrite);
        const auto plan = Take(graph.Compile({.sharedBufferUavBindings = true}));
        constexpr std::array capacities{7u, 11u};
        const auto record = [&](bool capture, bool invalid, bool exchange = true)
        {
            const auto dispatch = [&](ComputeContext& context)
            {
                for (size_t i = 0; i < capacities.size(); ++i)
                {
                    // Keep declaration and binding order fixed, swapping only the shader slots.
                    const rhi::BufferRange range{i * kHalfBytes, kHalfBytes};
                    constexpr auto kind = rhi::DescriptorKind::StructuredBufferUav;
                    const bool swap = i && exchange;
                    const std::array views{
                        ViewBinding{first.token, kind, swap ? kRight : kLeft, range, sizeof(Word)},
                        ViewBinding{second.token, kind, swap ? kLeft : kRight, range,
                                    sizeof(Word)}};
                    const std::array fields{PushField{"left", kLeft, PushFieldKind::View},
                                            PushField{"right", kRight, PushFieldKind::View},
                                            PushField{"capacity", invalid && i ? kLeft : kCapacity,
                                                      PushFieldKind::Uint32}};
                    const ShaderInputLayout layout{kProgram, kVariant, fields};
                    const Push push{0, 0, capacities[i]};
                    static_cast<void>(context.Dispatch(pipeline.GetHandle(), {1, 1, 1},
                                                       {.push = std::as_bytes(std::span{&push, 1}),
                                                        .views = views,
                                                        .inputLayout = &layout},
                                                       "Write"));
                }
            };
            const std::array callbacks{PassCallback{pass, ComputeCallback{dispatch}}};
            auto batch = Take(RecordOffscreen(
                plan, device, {}, callbacks,
                RecordingOptions{.transients = &pool, .captureShaderInputs = capture}));
            Require(!batch.GetRecordingError(), "Optional input recording changed dispatch");
            fixture.Complete(Take(batch.Submit()).point);
            GraphRunRecord run;
            std::move(batch).TransferRecording(run);
            Require(run.commands.size() == 2 &&
                        run.commands[0].accesses == run.commands[1].accesses,
                    "Expected two dispatches with identical access order");
            return run;
        };
        const auto off = record(false, false);
        Require(off.inputStatus == ShaderInputStatus::NotRequested && off.shaderInputs.empty(),
                "Disabled recording retained shader inputs");
        const auto bad = record(true, true);
        Require(bad.inputStatus == ShaderInputStatus::InvalidLayout && bad.shaderInputs.empty(),
                "A descriptor index was exported as a scalar or left partial evidence");
        const auto original = record(true, false, false);
        const auto run = record(true, false);
        Require(run.inputStatus == ShaderInputStatus::Available && run.shaderInputs.size() == 2,
                "Missing shader inputs after transfer");
        for (size_t i = 0; i < capacities.size(); ++i)
        {
            const auto& inputs = run.shaderInputs[i];
            const auto& prior = original.shaderInputs.at(i);
            const auto& recorded = run.commands.at(i);
            const auto& baseline = original.commands.at(i);
            Require(recorded.name == "Write" && recorded.name == baseline.name &&
                        recorded.pass == baseline.pass && recorded.accesses == baseline.accesses &&
                        std::get<std::array<Word, 3>>(recorded.arguments) ==
                            std::get<std::array<Word, 3>>(baseline.arguments) &&
                        prior.commandIndex == i && prior.programId == inputs.programId &&
                        prior.variantId == inputs.variantId &&
                        std::get<Word>(prior.fields.at(2).value) == capacities[i],
                    "Binding control changed dispatch or capacity");
            for (size_t slot : {0u, 1u})
            {
                const auto& oldView = std::get<RecordedView>(prior.fields.at(slot).value);
                const auto& newView = std::get<RecordedView>(inputs.fields.at(slot).value);
                Require(prior.fields[slot].name == inputs.fields[slot].name &&
                            oldView.access == slot && oldView.bytes == newView.bytes &&
                            oldView.strideBytes == newView.strideBytes &&
                            oldView.kind == newView.kind,
                        "Binding control changed a field, range or layout");
            }
            const auto& left = std::get<RecordedView>(inputs.fields.at(0).value);
            const auto& right = std::get<RecordedView>(inputs.fields.at(1).value);
            Require(inputs.commandIndex == i && inputs.programId == kProgram &&
                        inputs.variantId == kVariant && left.access == i && right.access == 1 - i &&
                        left.bytes == rhi::BufferRange{i * kHalfBytes, kHalfBytes} &&
                        right.bytes == left.bytes && inputs.fields.at(2).name == "capacity" &&
                        std::get<Word>(inputs.fields.at(2).value) == capacities[i],
                    "Repeated dispatch lost its own shader slots, range or capacity");
        }
    }

    enum class ComputeRecording
    {
        None,
        MissingOutput,
        Alias,
        PartialWrite,
        OverlappingWrites,
        DisjointWrites,
    };

    void TestComputeCoverage(ComputeRecording recording)
    {
        rhi::test::TestDevice fixture(rhi::BindlessDesc{12, 4});
        auto& device = fixture.GetDevice();
        TransientPool pool(device);
        constexpr std::array<std::byte, 4> fakeShader{};
        constexpr std::array<uint32_t, 2> push{};
        const auto pipeline = Take(device.CreateComputePipeline(
            {{rhi::ShaderStage::Compute, rhi::ShaderProfile::VulkanSpirv16,
              rhi::BindlessStrategy::VulkanMutableV1, "main", fakeShader, 0, sizeof(push)},
             {1, 1, 1}}));
        Graph graph;
        constexpr rhi::BufferRange full{0, 512};
        constexpr rhi::BufferRange first{0, 256};
        constexpr rhi::BufferRange second{256, 256};
        constexpr auto stage = rhi::PipelineStage::ComputeShader;
        const auto buffer = graph.CreateBuffer(
            "UAV", {full.sizeBytes, rhi::MemoryUsage::GpuOnly,
                    rhi::BufferUsage::ShaderRead | rhi::BufferUsage::ShaderReadWrite});
        const auto pass = graph.AddPass("Dispatch", PassKind::Compute);
        const auto write = graph.Write(pass, buffer, {Usage::StructuredUav, stage}, full,
                                       WriteCoverage::FullOverwrite);
        const auto handle = pipeline.GetHandle();
        std::vector<PassCallback> callbacks;
        const auto pushBytes = std::as_bytes(std::span{push});
        if (recording == ComputeRecording::MissingOutput)
        {
            callbacks.push_back(
                {pass, ComputeCallback{[=](ComputeContext& context)
                                       {
                                           static_cast<void>(context.Dispatch(handle, {1, 1, 1},
                                                                              {.push = pushBytes}));
                                       }}});
        }
        if (recording == ComputeRecording::Alias)
        {
            callbacks.push_back(
                {pass,
                 ComputeCallback{[=](ComputeContext& context)
                                 {
                                     const std::array views{ViewBinding{
                                         write.token, rhi::DescriptorKind::StructuredBufferUav, 0,
                                         full, sizeof(uint32_t)}};
                                     static_cast<void>(context.Dispatch(
                                         handle, {1, 1, 1}, {.push = pushBytes, .views = views}));
                                 }}});
            const auto alias = graph.AddPass("Alias the same buffer", PassKind::Compute);
            const auto read =
                graph.Read(alias, write.version, {Usage::ShaderResource, stage}, second);
            const auto rewrite = graph.Write(alias, write.version, {Usage::StructuredUav, stage},
                                             first, WriteCoverage::FullOverwrite);
            callbacks.push_back(
                {alias,
                 ComputeCallback{[=](ComputeContext& context)
                                 {
                                     const std::array views{
                                         ViewBinding{rewrite.token,
                                                     rhi::DescriptorKind::StructuredBufferUav, 0,
                                                     first, sizeof(uint32_t)},
                                         ViewBinding{read, rhi::DescriptorKind::StructuredBufferSrv,
                                                     sizeof(uint32_t), second, sizeof(uint32_t)}};
                                     static_cast<void>(context.Dispatch(
                                         handle, {1, 1, 1}, {.push = pushBytes, .views = views}));
                                 }}});
        }
        if (recording == ComputeRecording::PartialWrite ||
            recording == ComputeRecording::OverlappingWrites ||
            recording == ComputeRecording::DisjointWrites)
        {
            callbacks.push_back(
                {pass, ComputeCallback{
                           [=](ComputeContext& context)
                           {
                               const auto dispatch = [&](rhi::BufferRange range)
                               {
                                   const std::array views{ViewBinding{
                                       write.token, rhi::DescriptorKind::StructuredBufferUav, 0,
                                       range, sizeof(uint32_t)}};
                                   static_cast<void>(context.Dispatch(
                                       handle, {1, 1, 1}, {.push = pushBytes, .views = views}));
                               };
                               dispatch(first);
                               if (recording != ComputeRecording::PartialWrite)
                               {
                                   dispatch(recording == ComputeRecording::OverlappingWrites
                                                ? first
                                                : second);
                               }
                           }}});
        }

        // The logical plan can be queried independently of the single-command RHI alias rule.
        const auto plan = Take(graph.Compile({.sharedBufferUavBindings = true}));
        auto batch = Take(RecordOffscreen(plan, device, {}, callbacks, &pool));
        const auto recorded = batch.GetRecordingError();
        if (recording == ComputeRecording::DisjointWrites)
        {
            origo::core::Require(
                !recorded && batch.GetRunRecord().commands.size() == 2,
                "disjoint dispatch writes must collectively cover the declared range");
            fixture.Complete(Take(batch.Submit()).point);
            return;
        }
        const bool rejected = std::holds_alternative<rhi::RhiError>(batch.Submit());
        const auto cancelled = batch.Cancel();
        const auto expected = recording == ComputeRecording::Alias ? "dispatch" : "record graph";
        origo::core::Require(recorded && recorded->operation == expected && rejected &&
                                 !cancelled && fixture.GetSubmitAttempts() == 0,
                             "missing output or same-buffer UAV alias must poison the graph batch");
        if (recording == ComputeRecording::PartialWrite)
        {
            origo::core::Require(recorded->message ==
                                     "pass did not cover its full-overwrite declaration",
                                 "a partial UAV write must not publish a full overwrite");
        }
        if (recording == ComputeRecording::OverlappingWrites)
        {
            origo::core::Require(
                recorded->message == "unordered view overlaps an earlier write in this pass" &&
                    batch.GetRunRecord().commands.size() == 1,
                "an overlapping UAV write must be rejected before recording a second command");
        }
    }
    void TestMeshTokens()
    {
        using origo::core::Require;
        using Stage = rhi::PipelineStage;
        using Flag = rhi::BufferUsage;
        // No mesh capability on this device. Correct tokens reach the RHI guard. Invalid
        // tokens must stop in the graph before that guard. No list is ever submitted.
        rhi::test::TestDevice fixture(rhi::BindlessDesc{16, 4});
        auto& device = fixture.GetDevice();
        TransientPool pool(device);
        const rhi::BufferDesc words{16, rhi::MemoryUsage::GpuOnly, Flag::IndirectArgument};
        constexpr rhi::BufferRange record{4, sizeof(rhi::MeshIndirectRecord)};
        const auto command = Take(device.CreateBuffer(words));
        ImportedResource arguments(
            command.GetHandle(),
            {.ranges = {
                 {record, 1, {}, {Stage::DrawIndirect, rhi::Access::IndirectArgumentRead}}}});
        const rhi::BufferDesc data{16, rhi::MemoryUsage::Dynamic, Flag::ShaderRead};
        const auto buffer = Take(device.CreateBuffer(data));
        ImportedResource list(buffer.GetHandle());
        Require(!list.WriteBuffer(device, 0, std::array<std::byte, 16>{}), "publish test list");

        enum class Fault
        {
            None,
            Argument,
            View,
            Range,
            Vertex,
            Direct
        };
        const auto recordDraw = [&](Fault fault, std::string_view expected)
        {
            Graph graph;
            const auto draw = graph.AddPass("Draw", PassKind::Graphics);
            const auto target =
                graph.UseAttachment(draw, graph.CreateTexture("Color", kColor), {}, {});
            const auto args =
                graph.ImportBuffer("Args", command.GetHandle(), words, arguments.GetSnapshot());
            const auto work =
                graph.ImportBuffer("List", buffer.GetHandle(), data, list.GetSnapshot());
            const auto commandRead = graph.Read(draw, args, {Usage::IndirectArgument}, record);
            const auto listRead =
                graph.Read(draw, work,
                           {Usage::ShaderResource,
                            fault == Fault::Vertex ? Stage::VertexShader : Stage::MeshShader},
                           kBytes);
            const auto plan = Take(graph.Compile());
            const std::array imports{ImportBinding{args.GetResourceIndex(), arguments},
                                     ImportBinding{work.GetResourceIndex(), list}};
            const std::array callbacks{PassCallback{
                draw,
                GraphicsCallback{
                    [&](GraphicsContext& context)
                    {
                        const std::array<std::byte, sizeof(uint32_t)> push{};
                        const std::array views{
                            ViewBinding{fault == Fault::View ? commandRead : listRead,
                                        rhi::DescriptorKind::RawBufferSrv, 0,
                                        fault == Fault::Range ? rhi::BufferRange{0, 20} : kBytes}};
                        const ShaderBindings bindings{.push = push, .views = views};
                        if (fault == Fault::Direct)
                        {
                            static_cast<void>(context.Draw(target.token, {}, {}, bindings));
                        }
                        else
                        {
                            static_cast<void>(context.DrawMeshIndirect(
                                target.token, {}, fault == Fault::Argument ? listRead : commandRead,
                                {}, {}, bindings));
                        }
                    }}}};
            auto batch = Take(RecordOffscreen(plan, device, imports, callbacks, &pool));
            const auto& error = batch.GetRecordingError();
            Require(error && error->kind == rhi::RhiErrorKind::InvalidUsage &&
                        error->message == expected && batch.GetRunRecord().commands.empty() &&
                        !batch.Cancel() && !batch.GetRunRecord().point && !batch.HasPendingList() &&
                        fixture.GetSubmitAttempts() == 0,
                    "mesh rejection and cancellation");
        };
        recordDraw(Fault::Argument,
                   "mesh draw requires the current pass's indirect argument token");
        recordDraw(Fault::View, "buffer view exceeds its declared access");
        recordDraw(Fault::Range, "buffer view exceeds its declared access");
        recordDraw(Fault::Vertex, "shader read stage does not match the draw pipeline");
        recordDraw(Fault::Direct, "shader read stage does not match the draw pipeline");
        recordDraw(Fault::None, "mesh shaders are not enabled");
    }

}

int main()
{
    try
    {
        TestMeshTokens();
        TestImportBindingCollection();
        TestPlanOutlivesGraph();
        TestRetryAndCancellation();
        TestCaptureSettlement();
        TestCapturePreservesPassSynchronizationError();
        TestCaptureReplacesOversizedSlot();
        TestWindowSettlement(false);
        TestWindowSettlement(true);
#if ORIGO_PLATFORM(WINDOWS)
        TestWindowRecordingFailure(false);
        TestWindowRecordingFailure(true);
#endif
        TestCaptureTransientUsage();
        TestEndFailure();
        TestTerminalFault(rhi::RhiErrorKind::ExecutionUnknown);
        TestTerminalFault(rhi::RhiErrorKind::DeviceLost);
        TestTerminalFault(rhi::RhiErrorKind::DeviceLost, true);
        TestCopyCoverage(CopyRecording::Empty);
        TestCopyCoverage(CopyRecording::Partial);
        TestCopyCoverage(CopyRecording::InvalidToken);
        TestCopyCoverage(CopyRecording::Full);
        TestCopyCoverage(CopyRecording::Adjacent);
        TestPool();
        TestCpuWritePublication();
        TestTerminalCpuWrite(rhi::RhiErrorKind::DeviceLost);
        TestTerminalCpuWrite(rhi::RhiErrorKind::ExecutionUnknown);
        TestReadViewReuse();
        TestShaderInputs();
        TestComputeCoverage(ComputeRecording::None);
        TestComputeCoverage(ComputeRecording::MissingOutput);
        TestComputeCoverage(ComputeRecording::Alias);
        TestComputeCoverage(ComputeRecording::PartialWrite);
        TestComputeCoverage(ComputeRecording::OverlappingWrites);
        TestComputeCoverage(ComputeRecording::DisjointWrites);
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
