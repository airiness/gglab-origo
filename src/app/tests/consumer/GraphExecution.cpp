#include "Device.h"

namespace consumer
{
    void Run(rhi::Device& device, bool pressure)
    {
        Require(!pressure, "Graph execution has no observers");
        Readback result(device);
        rg::Graph producer;
        const auto target = producer.ImportTexture("Color", result.color.GetHandle(), result.desc,
                                                   result.state.GetSnapshot());
        const auto clear = producer.AddPass("Blue", rg::PassKind::Graphics);
        const auto blue = producer.UseAttachment(clear, target, {}, {.clearColor = {0, 0, 1, 1}});
        const auto preserve = producer.AddPass("Preserve", rg::PassKind::Graphics);
        const auto stored = producer.UseAttachment(preserve, blue.version, {},
                                                   {.load = rhi::AttachmentLoadOp::Load});
        producer.Export(stored.version, {rg::Usage::CopySource}, rg::TextureRange{});
        const auto plan = Take(producer.Compile({.attachmentLoadStore = true}));
        const std::array imports{rg::ImportBinding{target.GetResourceIndex(), result.state}};
        rg::ExecutionIds ids{1};
        rg::ExecutionObservation observation{ids, 1};
        auto record = [&]
        { return Take(rg::RecordOffscreen(plan, device, imports, {}, nullptr, {}, &observation)); };
        auto cancelled = record();
        const bool ready = !cancelled.GetRecordingError() && cancelled.HasPendingList() &&
                           cancelled.GetExecution().status == rg::ExecutionStatus::Recorded;
        Cancel(cancelled);
        Require(ready, "Expected a recorded, unsubmitted batch");
        const auto& prior = cancelled.GetExecution();
        Require(!cancelled.HasPendingList() && prior.status == rg::ExecutionStatus::Cancelled &&
                    !prior.point && !prior.key.submission && !cancelled.GetRunRecord().point &&
                    result.state.GetSnapshot() == rg::ImportSnapshot{} &&
                    !result.state.GetLastUse(),
                "Cancellation published an unsubmitted version");
        std::cout << "cancelled graph=" << prior.key.graph << " state=0 point=none\n";

        auto retry = record();
        const auto published = Submit(retry, &observation);
        const auto snapshot = result.state.GetSnapshot();
        Require(observation.result.status == rg::ExecutionStatus::Submitted &&
                    observation.result.key.graph != prior.key.graph &&
                    retry.GetRunRecord().passes.size() == 2 &&
                    retry.GetRunRecord().passes[0] == 0 && retry.GetRunRecord().passes[1] == 1 &&
                    snapshot.stateRevision == 1 && snapshot.ranges.size() == 1 &&
                    snapshot.ranges.front().contentRevision == 1 && result.state.GetLastUse() &&
                    result.state.GetLastUse()->GetValue() == published.point.GetValue(),
                "Wrong retry pass order or exported version");
        std::cout << "retry graph=" << observation.result.key.graph
                  << " passes=2 state=1 content=1 point=" << published.point.GetValue() << '\n';

        const auto version = result.Import();
        result.Copy(version);
        const auto next = Take(result.graph.Compile());
        Require(next.GetResources()[version.GetResourceIndex()].initial == snapshot,
                "Downstream import lost the producer snapshot");
        auto batch = Take(rg::RecordOffscreen(next, device, result.imports, result.callbacks));
        const auto sent = Submit(batch);
        Complete(device.GetGraphicsQueue(), sent.point);
        Complete(device.GetGraphicsQueue(), published.point);
        const auto& consumed = result.state.GetSnapshot();
        Require(sent.point.GetValue() > published.point.GetValue() && consumed.stateRevision == 2 &&
                    consumed.ranges.size() == 1 && consumed.ranges.front().contentRevision == 1 &&
                    result.state.GetLastUse() &&
                    result.state.GetLastUse()->GetValue() == sent.point.GetValue(),
                "Read changed content or missed the second submission");
        std::cout << "consumed state=2 content=1 point=" << sent.point.GetValue() << '\n';
        result.Check(sent, false);
    }
}
