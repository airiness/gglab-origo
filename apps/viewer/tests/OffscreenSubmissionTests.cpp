#include "../OffscreenSubmission.h"

#include <origo/core/Require.h>
#include <origo/rhi/test/ResultTestSupport.h>
#include <origo/rhi/test/TestDevice.h>

namespace
{
    using namespace origo;
    using core::Require;
    using rhi::tests::Take;
    namespace rg = rendergraph;

    // The current offscreen queue can always discard immediately. Defer only that operation;
    // keep a real graph, native reservation, external import and transient lease throughout.
    struct DeferredOutput
    {
        rg::ExecutionBatch& batch;
        rg::ImportedResource& color;
        rg::TransientPool& pool;
        rhi::test::TestDevice& device;
        bool timeout;
        size_t attempts = 0;

        ~DeferredOutput()
        {
            if (timeout)
            {
                std::cerr << "unwound pending output" << std::endl;
            }
        }

        const auto& GetRecordingError() const { return batch.GetRecordingError(); }
        bool HasPendingList() const { return batch.HasPendingList(); }
        auto Submit(std::vector<rg::RecordedReadback>& reads,
                    std::vector<rg::CaptureReadback>& captures,
                    rg::ExecutionObservation* observation)
        {
            return batch.Submit(reads, captures, observation);
        }

        std::optional<rhi::RhiError> Cancel()
        {
            Require(batch.HasPendingList() && !batch.GetRunRecord().point && !color.GetLastUse() &&
                        !color.GetSnapshot().stateRevision && device.GetSubmitAttempts() == 1 &&
                        !device.GetLastSubmittedValue() &&
                        device.GetObservationCounts().liveTextures == 2 && Take(pool.Trim()) == 0 &&
                        std::holds_alternative<rhi::RhiError>(
                            device.GetDevice().GetGraphicsQueue().Begin()),
                    "pending output lost its reservation, import or transient lease");
            ++attempts;
            if (attempts == 2)
            {
                std::cerr << "retry with protected output" << std::endl;
            }
            if (timeout || attempts == 1)
            {
                return rhi::RhiError{"deferred cancellation", "output still pending"};
            }
            return batch.Cancel();
        }
    };

    void CheckCancellation(bool timeout, bool loseDevice)
    {
        rhi::test::TestDevice fixture;
        auto& device = fixture.GetDevice();
        const rhi::TextureDesc desc{4, 4};
        auto texture = Take(device.CreateTexture(desc));
        rg::ImportedResource color(texture.GetHandle());
        rg::TransientPool pool(device);
        rg::Graph graph;
        const auto target =
            graph.ImportTexture("Output", texture.GetHandle(), desc, color.GetSnapshot());
        const auto scratch = graph.CreateTexture("Scratch", desc);
        const auto first = graph.AddPass("Clear scratch", rg::PassKind::Graphics);
        const auto second = graph.AddPass("Clear output", rg::PassKind::Graphics);
        static_cast<void>(graph.UseAttachment(first, scratch, {}, {}));
        static_cast<void>(graph.UseAttachment(second, target, {}, {}));
        const std::array imports{rg::ImportBinding{target.GetResourceIndex(), color}};
        auto plan = std::get<rg::ExecutionPlan>(graph.Compile());
        auto batch = Take(rg::RecordOffscreen(plan, device, imports, {}, &pool));
        DeferredOutput output{batch, color, pool, fixture, timeout};
        fixture.RejectNextSubmit();
        if (loseDevice)
        {
            fixture.FailNextReset(rhi::RhiErrorKind::DeviceLost);
        }
        std::vector<rg::RecordedReadback> reads;
        std::vector<rg::CaptureReadback> captures;
        std::string diagnostic;
        try
        {
            static_cast<void>(viewer::SubmitOutput(output, reads, captures));
        }
        catch (const std::runtime_error& error)
        {
            diagnostic = error.what();
        }
        Require(!timeout && !batch.HasPendingList() && output.attempts == 2 &&
                    !batch.GetRunRecord().point && !color.GetLastUse() &&
                    !color.GetSnapshot().stateRevision && reads.empty() && captures.empty() &&
                    fixture.GetSubmitAttempts() == 1 && !fixture.GetLastSubmittedValue() &&
                    !fixture.HasBackendViolations(),
                "cancelled output published work or released a live resource");
        if (loseDevice)
        {
            Require(diagnostic.starts_with("cancel output submission: device lost: fake reset:") &&
                        std::holds_alternative<rhi::RhiError>(pool.Trim()),
                    "the terminal reset fault must take precedence and quarantine the pool");
        }
        else
        {
            Require(diagnostic == "submit output submission: fake submit: not enqueued" &&
                        Take(pool.Trim()) == 1,
                    "ordinary cancellation lost the original rejection or its storage");
        }
        std::cout << diagnostic << '\n';
    }
}

int main(int argc, char** argv)
try
{
    if (argc == 2 && std::string_view(argv[1]) == "--timeout")
    {
        CheckCancellation(true, false);
        return 2;
    }
    origo::core::Require(argc == 1, "expected no arguments or --timeout");
    CheckCancellation(false, false);
    CheckCancellation(false, true);
    return 0;
}
catch (const std::exception& error)
{
    std::cerr << error.what() << std::endl;
    return 2;
}
