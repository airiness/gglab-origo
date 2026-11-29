#include <origo/rendergraph/Execution.h>
#include <origo/rhi/test/TestDevice.h>

#include <algorithm>
#include <array>
#include <iostream>
#include <stdexcept>
#include <string_view>

namespace
{
    using namespace origo::rendergraph;
    namespace rhi = origo::rhi;

    constexpr rhi::TextureDesc kColor{7, 5};
    constexpr BufferRange kBytes{0, 16};
    constexpr rhi::BufferDesc kUpload{16, rhi::MemoryUsage::Upload, rhi::BufferUsage::CopySource};
    constexpr rhi::BufferDesc kWork{16, rhi::MemoryUsage::GpuOnly,
                                    rhi::BufferUsage::CopySource |
                                        rhi::BufferUsage::CopyDestination};
    constexpr rhi::BufferDesc kReadback{16, rhi::MemoryUsage::Readback,
                                        rhi::BufferUsage::CopyDestination};

    void Check(bool condition, std::string_view label)
    {
        if (!condition)
        {
            throw std::runtime_error(std::string(label));
        }
    }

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
                throw std::runtime_error(error->operation + ": " + error->message);
            }
        }
        throw std::runtime_error("unexpected graph or RHI result");
    }

    ExecutionBatch RecordClear(rhi::Device& device, rhi::TextureHandle texture,
                               ImportedResource& owner)
    {
        Graph graph;
        const auto color = graph.ImportTexture("Color", texture, {kColor}, owner.GetSnapshot());
        const auto pass = graph.AddPass("Clear", PassKind::Graphics);
        static_cast<void>(graph.UseAttachment(pass, color, {}, {}));
        const auto plan = Take(graph.Compile());
        const std::array imports{ImportBinding{0, owner}};
        return Take(RecordOffscreen(graph, plan, device, imports, {}));
    }

    void TestRetryAndCancellation()
    {
        rhi::test::TestDevice fixture;
        auto& device = fixture.GetDevice();
        auto texture = Take(device.CreateTexture(kColor));
        auto abandoned = Take(device.CreateTexture(kColor));
        ImportedResource color(texture.GetHandle());
        ImportedResource cancelled(abandoned.GetHandle());

        auto a = RecordClear(device, texture.GetHandle(), color);
        Check(!a.GetRecordingError(), "clear must be recorded without a callback");
        fixture.RejectNextSubmit();
        const auto rejected = a.Submit();
        Check(std::holds_alternative<SubmitNotEnqueued>(rejected) &&
                  color.GetSnapshot().stateRevision == 0 && !color.GetLastUse() &&
                  fixture.GetLastSubmittedValue() == 0,
              "not-enqueued must retain the list and keep state private");
        const auto sent = Take(a.Submit());
        Check(sent.point.GetValue() == 1 && color.GetSnapshot().stateRevision == 1 &&
                  color.GetLastUse()->GetValue() == 1 && fixture.GetSubmitAttempts() == 2 &&
                  std::holds_alternative<rhi::RhiError>(a.Submit()),
              "retry must settle the original batch once");
        auto& queue = device.GetGraphicsQueue();
        Check(queue.Owns(sent.point) &&
                  Take(queue.Query(sent.point)) == rhi::CompletionStatus::Pending,
              "publication does not require GPU completion");

        auto b = RecordClear(device, abandoned.GetHandle(), cancelled);
        fixture.RejectNextSubmit();
        Check(std::holds_alternative<SubmitNotEnqueued>(b.Submit()) && !b.Cancel(),
              "a definitely unused recording can be cancelled");
        auto c = RecordClear(device, texture.GetHandle(), color);
        const auto& barrier = c.GetSynchronization().barriers.front();
        Check(barrier.texture && barrier.texture->before == rhi::ImageLayout::ColorAttachment,
              "the next recording uses the actual submitted layout");
        const auto replacement = Take(c.Submit());
        Check(replacement.point.GetValue() == 2 && color.GetSnapshot().stateRevision == 2 &&
                  cancelled.GetSnapshot().stateRevision == 0 && !cancelled.GetLastUse() &&
                  std::holds_alternative<rhi::RhiError>(b.Submit()),
              "reused reservation cannot publish the cancelled graph");
        fixture.Complete(replacement.point);
        Check(Take(queue.Query(replacement.point)) == rhi::CompletionStatus::Completed &&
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
        const auto error = batch.Submit();
        Check(std::holds_alternative<rhi::RhiError>(error) && !fixture.GetSubmitAttempts(),
              "command finalization failure must not reach native submit");
        Check(std::holds_alternative<rhi::RhiError>(batch.Submit()) && !batch.Cancel() &&
                  !state.GetLastUse(),
              "failed finalization leaves the original list only cancellable");
        auto replacement = RecordClear(device, texture.GetHandle(), state);
        fixture.Complete(Take(replacement.Submit()).point);
    }

    void TestTerminalFault(rhi::RhiErrorKind fault)
    {
        rhi::test::TestDevice fixture;
        auto& device = fixture.GetDevice();
        auto texture = Take(device.CreateTexture(kColor));
        ImportedResource state(texture.GetHandle());
        auto batch = RecordClear(device, texture.GetHandle(), state);
        fixture.FailNextSubmit(fault);
        const auto result = batch.Submit();
        const auto* error = std::get_if<rhi::RhiError>(&result);
        Check(error && error->kind == fault && !state.GetLastUse() &&
                  state.GetSnapshot().stateRevision == 0 &&
                  std::holds_alternative<rhi::RhiError>(batch.Submit()),
              "terminal failure neither publishes nor permits retry");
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
        Check(!device.WriteBuffer(upload.GetHandle(), 0, expected), "CPU upload failed");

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
        const std::array halves{BufferRange{0, half}, BufferRange{half, half}};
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
        const std::array imports{ImportBinding{0, source}, ImportBinding{1, middle},
                                 ImportBinding{2, host}};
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
        auto batch = Take(RecordOffscreen(graph, plan, device, imports, callbacks));
        if (recording != CopyRecording::Full && recording != CopyRecording::Adjacent)
        {
            const bool failed = batch.GetRecordingError().has_value();
            const bool cannotSubmit = std::holds_alternative<rhi::RhiError>(batch.Submit());
            const bool cancelled = !batch.Cancel();
            Check(failed && cannotSubmit && cancelled && !fixture.GetSubmitAttempts() &&
                      !middle.GetLastUse() && !host.GetLastUse(),
                  "failed coverage or an ignored context error poisons the entire batch");
            return;
        }
        const auto result = Take(batch.Submit());
        fixture.Complete(result.point);
        auto mapping =
            Take(device.MapReadback(readback.GetHandle(), result.readbacks.at(0).record));
        Check(std::ranges::equal(expected, mapping.GetBytes()) &&
                  host.GetSnapshot().ranges.size() == 1,
              "two disjoint copies establish the complete expected range");
        Check(source.GetSnapshot().ranges[0].contentRevision == 1 &&
                  source.GetSnapshot().stateRevision > 1,
              "a read advances state but preserves the content revision");
        Check(!fixture.HasBackendViolations(), "the fake backend observed no lifetime violation");

        const auto stale = RecordOffscreen(graph, plan, device, imports, callbacks);
        Check(std::holds_alternative<rhi::RhiError>(stale),
              "an expired import snapshot must fail preflight");
    }
}

int main()
{
    try
    {
        TestRetryAndCancellation();
        TestEndFailure();
        TestTerminalFault(rhi::RhiErrorKind::ExecutionUnknown);
        TestTerminalFault(rhi::RhiErrorKind::DeviceLost);
        TestCopyCoverage(CopyRecording::Empty);
        TestCopyCoverage(CopyRecording::Partial);
        TestCopyCoverage(CopyRecording::InvalidToken);
        TestCopyCoverage(CopyRecording::Full);
        TestCopyCoverage(CopyRecording::Adjacent);
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
