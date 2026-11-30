#include "ContractTestSupport.h"

#include <origo/core/Platform.h>

#include <iostream>

// Contracts of the shared RHI code, checked on the fake backend without a GPU.
namespace
{
    using namespace origo::rhi::tests;
    namespace fake = origo::rhi::fake;

    constexpr rhi::TextureDesc kTarget{4, 4};
    constexpr rhi::TextureTransition kToColorTarget{
        rhi::ImageLayout::Undefined,
        rhi::ImageLayout::ColorAttachment,
        {rhi::PipelineStage::None, rhi::Access::None},
        {rhi::PipelineStage::ColorAttachmentOutput, rhi::Access::ColorAttachmentWrite}};

    void RequireRetained(const fake::Gpu& gpu, size_t storages)
    {
        Require(gpu.live.instances == 1, "the native instance was destroyed during quarantine");
        Require(gpu.live.devices == 1, "the native device was destroyed during quarantine");
        Require(gpu.live.storages == storages, "in-flight command storage was not retained");
        Require(gpu.live.textures == 1 && !gpu.live.buffers, "in-flight texture was not retained");
        RequireNoViolations(gpu);
    }

    rhi::SyncPoint SubmitEmpty(rhi::Queue& queue)
    {
        return Take<rhi::SyncPoint>(queue.Submit(Take(queue.Begin())));
    }

    void CheckQueueIdentity()
    {
        fake::Gpu firstGpu;
        fake::Gpu secondGpu;
        auto firstInstance = fake::CreateInstance(firstGpu);
        auto secondInstance = fake::CreateInstance(secondGpu);
        auto first = CreateDevice(firstInstance);
        auto second = CreateDevice(secondInstance);
        auto& firstQueue = first.GetGraphicsQueue();
        auto& secondQueue = second.GetGraphicsQueue();
        const auto firstPoint = SubmitEmpty(firstQueue);
        const auto secondPoint = SubmitEmpty(secondQueue);
        Require(firstPoint.GetValue() == secondPoint.GetValue() && firstQueue.Owns(firstPoint) &&
                    secondQueue.Owns(secondPoint) && !firstQueue.Owns(secondPoint) &&
                    !secondQueue.Owns(firstPoint),
                "equal values from distinct queues do not establish ownership");
        firstGpu.Complete(firstPoint.GetValue());
        secondGpu.Complete(secondPoint.GetValue());
    }

    // The public texture handle goes away when this function returns.
    std::variant<rhi::SyncPoint, rhi::NotEnqueued, rhi::RhiError> SubmitTexture(rhi::Device& device)
    {
        auto texture = Take(device.CreateTexture(kTarget));
        auto& queue = device.GetGraphicsQueue();
        auto list = Take(queue.Begin());
        Check(list.Barrier(texture.GetHandle(), kToColorTarget));
        return queue.Submit(std::move(list));
    }

    rhi::NotEnqueued RejectTextureSubmit(fake::Gpu& gpu, rhi::Device& device)
    {
        const rhi::RhiError error{"fake submit", "work was not enqueued"};
        gpu.Plan(Operation::Submit, 2, rhi::detail::NativeNotEnqueued{error});
        auto rejected = Take<rhi::NotEnqueued>(SubmitTexture(device));
        RequireError(rejected.error, error);
        Require(gpu.live.textures == 1, "the returned batch lost its texture");
        return rejected;
    }

    // A submitted batch keeps its texture until the GPU completes the batch, then releases it.
    void CheckSmoke()
    {
        fake::Gpu gpu;
        {
            auto instance = fake::CreateInstance(gpu);
            Require(gpu.live.instances == 1, "the fake native instance was not created");
            auto device = CreateDevice(instance);
            auto& queue = device.GetGraphicsQueue();
            auto texture = Take(device.CreateTexture(kTarget));
            auto list = Take(queue.Begin());
            const auto unfinished = list.EndRendering();
            Require(unfinished && unfinished->kind == RhiErrorKind::InvalidUsage,
                    "ending rendering before it began was accepted");
            Check(list.Barrier(texture.GetHandle(), kToColorTarget));
            Check(list.BeginRendering(texture.GetHandle(), {1.0f, 0.0f, 0.0f, 1.0f}));
            const auto barrier = list.Barrier(texture.GetHandle(), kToColorTarget);
            Require(barrier && barrier->kind == RhiErrorKind::InvalidUsage,
                    "a barrier inside rendering was accepted");
            const auto submittedEarly = Take<rhi::RhiError>(queue.Submit(std::move(list)));
            Require(submittedEarly.kind == RhiErrorKind::InvalidUsage,
                    "submission did not reject an open rendering scope");
            Check(list.EndRendering());
            const auto point = Take(queue.Submit(std::move(list)));
            Require(gpu.submitted == point.GetValue(), "the batch did not reach the fake queue");
            {
                // Dropping the public handle leaves the texture with the submitted batch.
                auto dropped = std::move(texture);
            }
            Require(gpu.live.textures == 1, "the texture was released before its batch completed");
            Require(Take(queue.Query(point)) == CompletionStatus::Pending,
                    "an unfinished batch was reported complete");
            Require(gpu.live.textures == 1, "a poll released the texture of an unfinished batch");

            gpu.Complete(point.GetValue());
            Require(Take(queue.Query(point)) == CompletionStatus::Completed,
                    "a finished batch was not reported complete");
            Require(gpu.live.textures == 0, "the texture outlived its completed batch");
            Check(std::move(device).Shutdown());
        }
        Require(gpu.CountCalls(fake::Operation::Submit) == 1, "expected one native submission");
        Require(gpu.CountCalls(fake::Operation::ShutdownWait) == 1,
                "shutdown did not confirm the last submission");
        RequireClean(gpu);
    }

    void CheckSubmitRetry()
    {
        fake::Gpu gpu;
        {
            auto instance = fake::CreateInstance(gpu);
            auto device = CreateDevice(instance);
            auto& queue = device.GetGraphicsQueue();
            const auto first = SubmitEmpty(queue).GetValue();
            gpu.Complete(first);

            auto rejected = RejectTextureSubmit(gpu, device);
            Require(gpu.submitted == first, "a rejected submit advanced the native timeline");
            const auto point = Take<rhi::SyncPoint>(queue.Submit(std::move(rejected.list)));
            Require(point.GetValue() == first + 1, "retry changed the reserved completion point");
            Require(gpu.CountCalls(Operation::End) == 2,
                    "retry ended a command list that was already executable");
            Require(gpu.live.textures == 1, "retry dropped the in-flight texture");
            Check(std::move(device).Shutdown());
            Require(gpu.live.textures == 0, "shutdown did not retire the retried batch");
            RequireCalls(gpu, Operation::Submit, {first, first + 1, first + 1},
                         "retry did not use the original native timeline value");
            RequireCalls(gpu, Operation::ShutdownWait, {first + 1},
                         "shutdown did not wait once for the retried batch");
        }
        RequireClean(gpu);
    }

    void CheckCancelRejectedSubmit()
    {
        fake::Gpu gpu;
        {
            auto instance = fake::CreateInstance(gpu);
            auto device = CreateDevice(instance);
            auto& queue = device.GetGraphicsQueue();
            const auto first = SubmitEmpty(queue).GetValue();
            gpu.Complete(first);

            auto rejected = RejectTextureSubmit(gpu, device);
            const auto retired =
                Take<std::optional<rhi::SyncPoint>>(queue.Cancel(std::move(rejected.list)));
            Require(!retired, "cancelling a rejected batch published a point");
            Require(gpu.live.textures == 0, "cancelling a rejected batch kept its texture");
            Require(gpu.submitted == first && gpu.CountCalls(Operation::Submit) == 2,
                    "cancelling a rejected batch submitted native work");
            Require(SubmitEmpty(queue).GetValue() == first + 1,
                    "the next batch did not reuse the cancelled reservation");
            Check(std::move(device).Shutdown());
        }
        RequireClean(gpu);
    }

    void CheckWaitTimeout()
    {
        fake::Gpu gpu;
        gpu.Plan(Operation::Wait, 1, CompletionStatus::Timeout);
        {
            auto instance = fake::CreateInstance(gpu);
            auto device = CreateDevice(instance);
            auto& queue = device.GetGraphicsQueue();
            const auto point = Take<rhi::SyncPoint>(SubmitTexture(device));

            Require(Take(queue.Wait(point, kWaitTimeoutNs)) == CompletionStatus::Timeout,
                    "the queue did not return the timeout");
            Require(gpu.live.textures == 1, "a timed-out wait released the in-flight texture");
            Require(Take(queue.Query(point)) == CompletionStatus::Pending,
                    "the timed-out point was reported complete");
            Require(Take(queue.Wait(point, kWaitTimeoutNs)) == CompletionStatus::Completed,
                    "waiting again did not confirm the same point");
            Require(gpu.live.textures == 0, "the completed texture was not retired");
            Require(SubmitEmpty(queue).GetValue() == point.GetValue() + 1,
                    "the queue could not submit work after a timeout");
            RequireCalls(gpu, Operation::Wait, {point.GetValue(), point.GetValue()},
                         "retry did not wait for the same native point");
        }
        RequireCalls(gpu, Operation::ShutdownWait, {gpu.submitted},
                     "device teardown did not wait once for the last submission");
        RequireClean(gpu);
    }

    void CheckSubmitFault(RhiErrorKind kind)
    {
        fake::Gpu gpu;
        const rhi::RhiError fault{"fake submit", "terminal submission failure", {}, kind};
        gpu.Plan(Operation::Submit, 2, fault);
        {
            auto instance = fake::CreateInstance(gpu);
            auto device = CreateDevice(instance);
            auto& queue = device.GetGraphicsQueue();
            const auto first = SubmitEmpty(queue);
            Require(Take(queue.Wait(first, kWaitTimeoutNs)) == CompletionStatus::Completed,
                    "the first batch did not finish before the fault");

            RequireError(Take<rhi::RhiError>(SubmitTexture(device)), fault);
            Require(gpu.live.textures == (kind == RhiErrorKind::ExecutionUnknown ? size_t{1} : 0),
                    "the faulted batch did not settle the texture according to the fault type");
            const auto callCount = gpu.calls.size();
            RequireError(Take<rhi::RhiError>(queue.Begin()), fault);
            RequireError(Take<rhi::RhiError>(queue.Query(first)), fault);
            RequireError(Take<rhi::RhiError>(queue.Wait(first, kWaitTimeoutNs)), fault);
            RequireError(Take<rhi::RhiError>(device.CreateTexture(kTarget)), fault);
            Require(gpu.calls.size() == callCount,
                    "work reached the backend after a latched fault");
            RequireShutdownError(device, fault, first.GetValue(), first.GetValue());
        }
        RequireCalls(gpu, Operation::ShutdownWait, {}, "shutdown waited after a terminal fault");
        if (kind == RhiErrorKind::ExecutionUnknown)
        {
            RequireRetained(gpu, 1);
        }
        else
        {
            RequireClean(gpu);
        }
    }

    void CheckShutdownTimeout()
    {
        fake::Gpu gpu;
        gpu.Plan(Operation::Wait, 2, CompletionStatus::Timeout, true);
        gpu.Plan(Operation::ShutdownWait, 1, CompletionStatus::Timeout);
        {
            auto instance = fake::CreateInstance(gpu);
            auto device = CreateDevice(instance);
            auto& queue = device.GetGraphicsQueue();
            const auto first = SubmitEmpty(queue);
            Require(Take(queue.Wait(first, kWaitTimeoutNs)) == CompletionStatus::Completed,
                    "the first batch did not finish before the timeout");

            const auto pending = Take<rhi::SyncPoint>(SubmitTexture(device));
            const auto last = SubmitEmpty(queue);
            Require(Take(queue.Wait(last, kWaitTimeoutNs)) == CompletionStatus::Timeout &&
                        Take(queue.Wait(last, kWaitTimeoutNs)) == CompletionStatus::Timeout,
                    "expected successive waits to time out");
            Require(Take(queue.Query(pending)) == CompletionStatus::Pending &&
                        gpu.live.textures == 1,
                    "a timed-out wait retired work before completion");
            RequireCalls(gpu, Operation::Wait, {first.GetValue(), last.GetValue(), last.GetValue()},
                         "work waits did not target the submitted points");
            RequireShutdownError(device,
                                 {"fake timeline wait", "device shutdown: graphics timeline"},
                                 last.GetValue(), first.GetValue());
            RequireCalls(gpu, Operation::ShutdownWait, {last.GetValue()},
                         "explicit shutdown did not wait once for the last submission");
        }
        RequireRetained(gpu, 2);
    }

    struct ContractCase
    {
        std::string_view name;
        void (*check)();
    };

    constexpr ContractCase kCases[] = {
        {"smoke", CheckSmoke},
        {"queue-identity", CheckQueueIdentity},
        {"submit-not-enqueued", CheckSubmitRetry},
        {"cancel-rejected-submit", CheckCancelRejectedSubmit},
        {"wait-timeout", CheckWaitTimeout},
        {"device-lost", [] { CheckSubmitFault(RhiErrorKind::DeviceLost); }},
        {"execution-unknown", [] { CheckSubmitFault(RhiErrorKind::ExecutionUnknown); }},
        {"shutdown-timeout", CheckShutdownTimeout},
    };
}

int main(int argc, char** argv)
{
    try
    {
        Require(argc == 2, "expected a contract test name");
        const std::string_view name = argv[1];
        for (const auto& test : kCases)
        {
            if (test.name == name)
            {
                test.check();
                return 0;
            }
        }
        if (origo::rhi::tests::RunResourceContract(name) ||
            origo::rhi::tests::RunBindlessContract(name) ||
            origo::rhi::tests::RunPipelineContract(name) ||
            origo::rhi::tests::RunCommandRecordingContract(name))
        {
            return 0;
        }
#if ORIGO_PLATFORM(WINDOWS)
        if (origo::rhi::tests::RunWindowContract(name))
        {
            return 0;
        }
#endif
        throw std::runtime_error("unknown contract test: " + std::string(name));
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
