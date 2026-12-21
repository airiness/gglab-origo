#include "BindlessContractSupport.h"
#include "RhiTestAccess.h"

#include <origo/core/Require.h>

#include <limits>

namespace origo::rhi::tests
{
    namespace
    {
        constexpr rhi::SamplerDesc kRepeat{.addressU = rhi::SamplerAddress::Repeat};

        using RawIndex = rhi::BindlessIndex<rhi::DescriptorKind::RawBufferSrv>;
        using RawView = rhi::OwnedDescriptor<rhi::DescriptorKind::RawBufferSrv>;
        static_assert(sizeof(RawIndex) == sizeof(uint32_t) &&
                      std::is_trivially_copyable_v<RawIndex>);
        static_assert(std::is_nothrow_move_constructible_v<RawView> &&
                      !std::is_copy_constructible_v<RawView>);
        static_assert(std::is_nothrow_move_assignable_v<rhi::SamplerLease> &&
                      !std::is_copy_constructible_v<rhi::SamplerLease>);

        void CheckRequests()
        {
            fake::Gpu gpu;
            {
                auto instance = fake::CreateInstance(gpu);
                auto device = CreateDevice(instance);
                core::Require(!device.GetBindlessInfo(), "bindless was enabled by default");
                core::Require(gpu.CountCalls(Operation::CheckBindless) == 0 &&
                                  gpu.CountCalls(Operation::CreateBindless) == 0 &&
                                  gpu.bindings.empty(),
                              "an ordinary device performed bindless work");
                auto buffer = Take(device.CreateBuffer(
                    {256, rhi::MemoryUsage::Dynamic, rhi::BufferUsage::CopySource}));
                Check(device.WriteBuffer(buffer.GetHandle(), 0, kBytes));
                RequireKind(device.CreateRawBufferSrv(buffer.GetHandle(), kView),
                            RhiErrorKind::InvalidUsage);
                RequireKind(device.CreateSampledTextureView({}), RhiErrorKind::InvalidUsage);
                RequireKind(device.CreateBuffer({256, rhi::MemoryUsage::Dynamic, kShaderData}),
                            RhiErrorKind::InvalidUsage);
                RequireKind(device.AcquireSampler({}), RhiErrorKind::InvalidUsage);
                RequireKind(device.GetBuiltinSampler(rhi::BuiltinSampler::PointClamp),
                            RhiErrorKind::InvalidUsage);
                RequireKind(device.GetBindlessIndex(RawHandle{}), RhiErrorKind::InvalidUsage);
                auto& queue = device.GetGraphicsQueue();
                auto list = Take(queue.Begin());
                RequireKind(list.Dispatch({}, {}, {1, 1, 1}), RhiErrorKind::InvalidUsage);
                RequireKind(list.Barrier(buffer.GetHandle(),
                                         {rhi::PipelineStage::ComputeShader, rhi::Access::None},
                                         {rhi::PipelineStage::Copy, rhi::Access::CopyRead}),
                            RhiErrorKind::InvalidUsage);
                const auto point = Take(queue.Submit(std::move(list)));
                core::Require(point.GetValue() == 1 && gpu.bindings.empty() &&
                                  gpu.dispatches.empty(),
                              "bindless rejection disturbed ordinary submission");
                buffer.Reset();
                Check(std::move(device).Shutdown());

                constexpr rhi::BindlessDesc invalid{1, 2};
                RequireKind(instance.EnumerateAdapters({.bindless = invalid}),
                            RhiErrorKind::InvalidUsage);
                const auto candidates = Take(instance.EnumerateAdapters({.bindless = kSmall}));
                core::Require(candidates.front().rejectionReasons.empty() && gpu.live.bindless == 0,
                              "query allocated bindless storage");
                RequireKind(instance.CreateDevice(candidates.front().id, {.bindless = invalid}),
                            RhiErrorKind::InvalidUsage);
                const rhi::BindlessDesc excessive{gpu.bindlessLimits.resourceCapacity + 1,
                                                  gpu.bindlessLimits.samplerCapacity + 1};
                const auto rejected = Take<rhi::AdapterRejection>(
                    instance.CreateDevice(candidates.front().id, {.bindless = excessive}));
                core::Require(rejected.reasons.size() == 2 &&
                                  gpu.CountCalls(Operation::CreateBindless) == 0,
                              "creation did not recheck both capacity limits");
                const auto basic = SelectAdapters(Take(instance.EnumerateAdapters()));
                const auto draw =
                    SelectAdapters(Take(instance.EnumerateAdapters({.bindless = excessive})));
                core::Require(basic.attempts == std::vector<size_t>{0} && draw.attempts.empty() &&
                                  draw.candidates.size() == 1 &&
                                  draw.candidates.front().rejectionReasons == rejected.reasons,
                              "basic and bindless selection disagreed with device creation");
                gpu.supportsBindless = false;
                const auto unsupported = Take(instance.EnumerateAdapters({.bindless = kSmall}));
                core::Require(unsupported.front().rejectionReasons.size() == 1,
                              "missing feature was not reported");
                Take<rhi::AdapterRejection>(
                    instance.CreateDevice(unsupported.front().id, {.bindless = kSmall}));
                gpu.supportsBindless = true;

                const rhi::RhiError noStorage{"fake bindless allocation", "out of memory",
                                              rhi::BackendCode{"fake", -2, "allocation failure"}};
                gpu.Plan(Operation::CreateBindless, 1, noStorage);
                RequireError(Take<rhi::RhiError>(instance.CreateDevice(unsupported.front().id,
                                                                       {.bindless = kSmall})),
                             noStorage);
                const rhi::RhiError noSampler{"fake descriptor write", "sampler failed"};
                gpu.Plan(Operation::WriteDescriptor, 2, noSampler);
                RequireError(Take<rhi::RhiError>(instance.CreateDevice(unsupported.front().id,
                                                                       {.bindless = kSmall})),
                             noSampler);
                core::Require(gpu.live.devices == 0 && gpu.live.descriptors == 0 &&
                                  gpu.live.bindless == 0 && gpu.descriptorUses.empty(),
                              "device creation published partial storage or samplers");
                auto ready = CreateBindlessDevice(instance, {});
                const auto info = ready.GetBindlessInfo();
                core::Require(
                    info && info->strategy == rhi::BindlessStrategy::VulkanMutableV1 &&
                        info->resourceCapacity == 65'536 && info->samplerCapacity == 2'048 &&
                        info->storageOffsetAlignmentBytes == 64 &&
                        info->maxStorageRangeBytes == 64 * 1024 &&
                        info->constantOffsetAlignmentBytes == 512 &&
                        info->maxConstantRangeBytes == 65'536,
                    "device did not report the enabled strategy, capacity and effective view "
                    "limits");
                Check(std::move(ready).Shutdown());
            }
            RequireClean(gpu);
        }

        void CheckViews()
        {
            core::Require(RawIndex{}.GetValue() == 0, "the invalid shader index is not zero");
            fake::Gpu gpu;
            {
                auto instance = fake::CreateInstance(gpu);
                auto original = CreateBindlessDevice(instance, {3, 3});
                std::optional<rhi::Device> movedDevice;
                auto buffer = MakeDynamic(original, "table");
                const auto handle = buffer.GetHandle();
                auto a = Take(original.CreateRawBufferSrv(handle, kView));
                auto b = Take(original.CreateStructuredBufferSrv(handle, {128, 64}, 16, "records"));
                const auto borrowed = a.GetHandle();
                movedDevice.emplace(std::move(original));
                auto& device = *movedDevice;
                const auto aIndex = Take(device.GetBindlessIndex(borrowed)).GetValue();
                const auto bIndex = Take(device.GetBindlessIndex(b.GetHandle())).GetValue();
                core::Require(aIndex == 1 && bIndex == 2,
                              "fixed pool did not allocate independent nonzero slots");
                Check(device.WriteBuffer(handle, 0, kBytes));
                const auto written = gpu.CountCalls(Operation::WriteDescriptor);
                RequireKind(device.CreateRawBufferSrv(handle, {16, 4}), RhiErrorKind::InvalidUsage);
                RequireKind(device.CreateRawBufferSrv(handle, {64, 0}), RhiErrorKind::InvalidUsage);
                RequireKind(
                    device.CreateRawBufferSrv(handle, {1024, std::numeric_limits<uint64_t>::max()}),
                    RhiErrorKind::InvalidUsage);
                RequireKind(device.CreateStructuredBufferSrv(handle, kView, 12),
                            RhiErrorKind::InvalidUsage);
                RequireKind(device.CreateStructuredBufferSrv(handle, kView, 2),
                            RhiErrorKind::InvalidUsage);
                RequireKind(device.CreateStructuredBufferUav(handle, kView, 4),
                            RhiErrorKind::InvalidUsage);
                RequireKind(device.CreateRawBufferSrv(handle, kView),
                            RhiErrorKind::OutOfDescriptors);
                core::Require(gpu.CountCalls(Operation::WriteDescriptor) == written,
                              "invalid/exhausted allocation wrote a native slot");
                {
                    fake::Gpu otherGpu;
                    auto otherInstance = fake::CreateInstance(otherGpu);
                    auto other = CreateBindlessDevice(otherInstance);
                    RequireKind(other.GetBindlessIndex(borrowed), RhiErrorKind::InvalidUsage);
                    RequireKind(other.CreateRawBufferSrv(handle, kView),
                                RhiErrorKind::InvalidUsage);
                    Check(std::move(other).Shutdown());
                }

                buffer.Reset();
                RequireKind(device.GetBindlessIndex(borrowed), RhiErrorKind::InvalidUsage);
                core::Require(gpu.live.buffers == 1 && gpu.live.descriptors == 4,
                              "an unrecorded view did not pin its logically retired resource");
#if ORIGO_DEVELOPMENT_BUILD
                const auto& registry = detail::RhiTestAccess::GetDescriptors(device);
                const auto stats = registry.GetStats(false);
                const auto snapshot = registry.Inspect(false, bIndex);
                core::Require(stats.capacity == 3 && stats.reserved == 1 && stats.free == 0 &&
                                  stats.active == 2 && stats.retiring == 0 && stats.peak == 2 &&
                                  stats.exhaustions == 1 && snapshot &&
                                  snapshot->kind == rhi::DescriptorKind::StructuredBufferSrv &&
                                  snapshot->debugName == "records" &&
                                  snapshot->resourceName == "table" && snapshot->resourceRetiring &&
                                  snapshot->resourcePins == 2,
                              "bindless diagnostic snapshot did not identify the pinned resource");
#endif
                RawView moved = std::move(a);
                a.Reset();
                moved.Reset();
                moved.Reset();
                core::Require(gpu.live.buffers == 1 && gpu.live.descriptors == 3,
                              "releasing one view cleared the other pin");
                const size_t before = gpu.calls.size();
                b.Reset();
                core::Require(CallIndex(gpu, Operation::DestroyDescriptor, before) <
                                  CallIndex(gpu, Operation::DestroyResource, before),
                              "resource destruction preceded its final view");
                auto replacement = MakeDynamic(device);
                const auto beforeFailure = gpu.CountCalls(Operation::WriteDescriptor);
                const rhi::RhiError fail{"fake write descriptor", "view encoding failed"};
                gpu.Plan(Operation::WriteDescriptor, beforeFailure + 1, fail);
                RequireError(
                    Take<rhi::RhiError>(device.CreateRawBufferSrv(replacement.GetHandle(), kView)),
                    fail);
                const auto afterFailure = gpu.calls.size();
                replacement.Reset();
                core::Require(gpu.live.buffers == 0 && CallIndex(gpu, Operation::DestroyResource,
                                                                 afterFailure) == afterFailure,
                              "a failed view left a pin on its resource");
                auto sampled = Take(device.CreateTexture(
                    {4, 4, rhi::TextureFormat::Rgba8Unorm, rhi::TextureUsage::Sampled}));
                auto view = Take(device.CreateSampledTextureView(sampled.GetHandle()));
                core::Require(
                    Take(device.GetBindlessIndex(view.GetHandle())).GetValue() == bIndex &&
                        gpu.CountCalls(Operation::WriteDescriptor) == beforeFailure + 2,
                    "failed creation did not return its physical slot for a different view kind");
                RequireKind(device.GetBindlessIndex(borrowed), RhiErrorKind::InvalidUsage);
                view.Reset();
                sampled.Reset();
                Check(std::move(device).Shutdown());
            }
            RequireClean(gpu);
        }

        void CheckSamplerLeases()
        {
            fake::Gpu gpu;
            {
                auto instance = fake::CreateInstance(gpu);
                auto device = CreateBindlessDevice(instance);
                const auto point = Take(device.GetBuiltinSampler(rhi::BuiltinSampler::PointClamp));
                const auto linear =
                    Take(device.GetBuiltinSampler(rhi::BuiltinSampler::LinearClamp));
                core::Require(Take(device.GetBindlessIndex(point)).GetValue() == 1 &&
                                  Take(device.GetBindlessIndex(linear)).GetValue() == 2,
                              "wrong built-in sampler slots");
                auto builtin = Take(device.AcquireSampler({}));
                core::Require(builtin.GetHandle() == point,
                              "explicit acquisition did not share the built-in sampler");
                RequireKind(std::move(device).Shutdown(), RhiErrorKind::InvalidUsage);
                builtin.Reset();
                core::Require(Take(device.GetBindlessIndex(point)).GetValue() == 1,
                              "reset retired a built-in sampler");

                auto first = Take(device.AcquireSampler(kRepeat));
                auto second = Take(device.AcquireSampler(kRepeat));
                const auto shared = first.GetHandle();
                core::Require(shared == second.GetHandle() &&
                                  gpu.CountCalls(Operation::WriteDescriptor) == 3,
                              "deduplication changed identity or rewrote a published sampler");
                RequireKind(device.AcquireSampler({.addressV = rhi::SamplerAddress::Repeat}),
                            RhiErrorKind::OutOfDescriptors);
                auto owner = std::move(first);
                first.Reset();
                owner.Reset();
                owner.Reset();
                auto pipeline = MakeComputePipeline(device);
                const std::array<DescriptorReference, 2> samplers{shared, point};
                const BindingArguments bindings{.descriptors = samplers};
                auto& queue = device.GetGraphicsQueue();
                auto list = Take(queue.Begin());
                Check(list.Dispatch(pipeline.GetHandle(), bindings, {1, 1, 1}));
                second.Reset();
                RequireKind(device.GetBindlessIndex(shared), RhiErrorKind::InvalidUsage);
                RequireKind(list.Dispatch(pipeline.GetHandle(), bindings, {1, 1, 1}),
                            RhiErrorKind::InvalidUsage);
                RequireKind(device.AcquireSampler(kRepeat), RhiErrorKind::OutOfDescriptors);
                const auto used = Take(queue.Submit(std::move(list)));
                RequireKind(device.AcquireSampler(kRepeat), RhiErrorKind::OutOfDescriptors);
                gpu.Complete(used.GetValue());
                core::Require(Take(queue.Query(used)) == CompletionStatus::Completed,
                              "sampler use did not settle");
                auto fresh = Take(device.AcquireSampler(kRepeat));
                core::Require(fresh.GetHandle() != shared &&
                                  Take(device.GetBindlessIndex(fresh.GetHandle())).GetValue() == 3,
                              "reacquisition resurrected the retired sampler identity");
                fresh.Reset();
                pipeline.Reset();
                Check(std::move(device).Shutdown());
            }
            RequireClean(gpu);
        }

        void CheckRejectedSubmit(bool retry)
        {
            fake::Gpu gpu;
            const rhi::RhiError rejected{"fake submit", "not enqueued"};
            gpu.Plan(Operation::Submit, 2, detail::NativeNotEnqueued{rejected});
            {
                auto instance = fake::CreateInstance(gpu);
                auto device = CreateBindlessDevice(instance);
                auto& queue = device.GetGraphicsQueue();
                auto old = MakeDynamic(device);
                auto replacement = MakeDynamic(device);
                auto view = Take(device.CreateRawBufferSrv(old.GetHandle(), kView));
                auto lease = Take(device.AcquireSampler(kRepeat));
                const auto borrowed = view.GetHandle();
                const auto sampler = lease.GetHandle();
                auto pipeline = MakeComputePipeline(device);
                const std::array<DescriptorReference, 2> reachable{borrowed, sampler};
                const BindingArguments bindings{.descriptors = reachable};
                auto earlier = Take(queue.Begin());
                Check(earlier.Dispatch(pipeline.GetHandle(), bindings, {1, 1, 1}));
                const auto first = Take(queue.Submit(std::move(earlier)));
                auto list = Take(queue.Begin());
                Check(list.Dispatch(pipeline.GetHandle(), bindings, {1, 1, 1}));
                old.Reset();
                view.Reset();
                lease.Reset();
                const std::array<DescriptorReference, 1> retired{borrowed};
                RequireKind(
                    list.Dispatch(pipeline.GetHandle(), {.descriptors = retired}, {1, 1, 1}),
                    RhiErrorKind::InvalidUsage);
                auto notEnqueued = Take<rhi::NotEnqueued>(queue.Submit(std::move(list)));
                RequireError(notEnqueued.error, rejected);
                RequireKind(std::move(device).Shutdown(), RhiErrorKind::InvalidUsage);
                auto exhausted = [&]
                {
                    const auto calls = gpu.calls.size();
                    RequireKind(device.CreateRawBufferSrv(replacement.GetHandle(), kView),
                                RhiErrorKind::OutOfDescriptors);
                    RequireKind(device.AcquireSampler(kRepeat), RhiErrorKind::OutOfDescriptors);
                    core::Require(gpu.calls.size() == calls && gpu.live.descriptors == 4 &&
                                      gpu.live.buffers == 2,
                                  "exhaustion queried completion or reused a protected slot");
                };
                exhausted();
                if (retry)
                {
                    gpu.Complete(first.GetValue());
                    core::Require(Take(queue.Query(first)) == CompletionStatus::Completed,
                                  "earlier completion was not observed");
                    exhausted();
                    const auto retried = Take(queue.Submit(std::move(notEnqueued.list)));
                    core::Require(retried.GetValue() == first.GetValue() + 1,
                                  "retry changed the reservation");
                    RequireCalls(gpu, Operation::Submit, {1, 2, 2},
                                 "retry did not use the original native batch and value");
                    RequireCalls(gpu, Operation::End, {0, 0}, "retry finalized commands again");
                    exhausted();
                    gpu.Complete(retried.GetValue());
                    Take(queue.Query(retried));
                }
                else
                {
                    const size_t before = gpu.calls.size();
                    core::Require(!Take(queue.Cancel(std::move(notEnqueued.list))),
                                  "cancelling bindless work returned a point");
                    const auto reset = CallIndex(gpu, Operation::Reset, before);
                    exhausted();
                    gpu.Complete(first.GetValue());
                    core::Require(Take(queue.Query(first)) == CompletionStatus::Completed,
                                  "cancelled work hid the earlier completion");
                    const auto descriptor = CallIndex(gpu, Operation::DestroyDescriptor, before);
                    const auto resource = CallIndex(gpu, Operation::DestroyResource, before);
                    core::Require(
                        reset < descriptor && descriptor < resource &&
                            gpu.submitted == first.GetValue(),
                        "cancelling did not reset commands before freeing descriptors and "
                        "resources");
                }
                core::Require(gpu.bindings.size() == 2 && gpu.dispatches.size() == 2 &&
                                  gpu.live.descriptors == 2 && gpu.live.buffers == 1,
                              "settlement rerecorded bindings or retained completed view borrows");
                auto fresh = Take(device.CreateRawBufferSrv(replacement.GetHandle(), kView));
                core::Require(fresh.GetHandle() != borrowed &&
                                  Take(device.GetBindlessIndex(fresh.GetHandle())).GetValue() == 1,
                              "completed physical slot was not returned with a fresh CPU identity");
                fresh.Reset();
                replacement.Reset();
                pipeline.Reset();
                Check(std::move(device).Shutdown());
            }
            RequireClean(gpu);
        }

        size_t CheckDispatchRelease(const fake::Gpu& gpu, size_t before)
        {
            const auto storage = CallIndex(gpu, Operation::DestroyStorage, before);
            const auto pipeline = CallIndex(gpu, Operation::DestroyResource, before);
            const auto descriptor = CallIndex(gpu, Operation::DestroyDescriptor, before);
            const auto buffer = CallIndex(gpu, Operation::DestroyResource, pipeline + 1);
            const auto& targets = gpu.bindings.at(0).targets;
            const auto target = std::ranges::find(targets, gpu.calls[buffer].value,
                                                  &test::RecordedDescriptor::resource);
            core::Require(storage < pipeline && pipeline < descriptor && descriptor < buffer &&
                              target != targets.end(),
                          "dispatch did not release commands, pipeline, views and buffer in order");
            return buffer;
        }

        void CheckDiscardFailure(Operation failure)
        {
            fake::Gpu gpu;
            const rhi::RhiError fault{"fake command storage", "finalization failed"};
            gpu.Plan(failure, 1, fault);
            {
                auto instance = fake::CreateInstance(gpu);
                auto device = CreateBindlessDevice(instance);
                auto buffer = MakeDynamic(device);
                auto view = Take(device.CreateRawBufferSrv(buffer.GetHandle(), kView));
                auto pipeline = MakeComputePipeline(device);
                const std::array<DescriptorReference, 1> reachable{view.GetHandle()};
                auto& queue = device.GetGraphicsQueue();
                auto list = Take(queue.Begin());
                Check(list.Dispatch(pipeline.GetHandle(), {.descriptors = reachable}, {1, 1, 1}));
                buffer.Reset();
                view.Reset();
                pipeline.Reset();
                if (failure == Operation::End)
                {
                    RequireError(Take<rhi::RhiError>(queue.Submit(std::move(list))), fault);
                    RequireKind(queue.Submit(std::move(list)), RhiErrorKind::InvalidUsage);
                    core::Require(gpu.live.descriptors == 3 && gpu.live.buffers == 1 &&
                                      gpu.live.pipelines == 1 && gpu.submitted == 0,
                                  "command close failure settled its unsubmitted dispatch");
                }
                const auto before = gpu.calls.size();
                core::Require(!Take(queue.Cancel(std::move(list))),
                              "discarding a failed recording published a point");
                const auto resets = failure == Operation::Reset ? 1u : 0u;
                core::Require(gpu.CountCalls(Operation::Reset) == resets && gpu.submitted == 0,
                              "cancel must reset an open list but discard a failed close directly");
                CheckDispatchRelease(gpu, before);
                Check(std::move(device).Shutdown());
            }
            RequireClean(gpu);
        }

        void CheckGrowth(bool submit)
        {
            fake::Gpu gpu;
            {
                auto instance = fake::CreateInstance(gpu);
                auto device = CreateBindlessDevice(instance, {81, 3});
                auto& queue = device.GetGraphicsQueue();
                auto first = MakeDynamic(device);
                auto view = Take(device.CreateRawBufferSrv(first.GetHandle(), kView));
                const auto old = view.GetHandle();
                auto pipeline = MakeComputePipeline(device);
                const std::array<DescriptorReference, 2> reachable{old, old};
                auto list = Take(queue.Begin());
                Check(list.Dispatch(pipeline.GetHandle(), {.descriptors = reachable}, {1, 1, 1}));
                first.Reset();
                view.Reset();
                std::vector<rhi::OwnedBuffer> buffers;
                std::vector<RawView> views;
                for (size_t index = 0; index < 79; ++index)
                {
                    buffers.push_back(MakeDynamic(device));
                    views.push_back(
                        Take(device.CreateRawBufferSrv(buffers.back().GetHandle(), kView)));
                }
                RequireKind(device.CreateRawBufferSrv(buffers.back().GetHandle(), kView),
                            RhiErrorKind::OutOfDescriptors);
                core::Require(gpu.live.buffers == 80 && gpu.live.descriptors == 82,
                              "resource or descriptor storage did not survive registry growth");
                if (submit)
                {
                    const auto point = Take(queue.Submit(std::move(list)));
                    core::Require(Take(queue.Query(point)) == CompletionStatus::Pending &&
                                      gpu.live.buffers == 80,
                                  "growth invalidated the submitted references");
                    gpu.Complete(point.GetValue());
                    core::Require(Take(queue.Query(point)) == CompletionStatus::Completed,
                                  "growth batch did not complete");
                }
                else
                {
                    core::Require(!Take(queue.Cancel(std::move(list))),
                                  "cancelling growth batch published a point");
                }
                auto reused = Take(device.CreateRawBufferSrv(buffers.front().GetHandle(), kView));
                core::Require(
                    Take(device.GetBindlessIndex(reused.GetHandle())).GetValue() == 1 &&
                        reused.GetHandle() != old && gpu.live.buffers == 79 &&
                        gpu.live.descriptors == 82 &&
                        gpu.CountCalls(Operation::DestroyDescriptor) == 1 &&
                        gpu.CountCalls(Operation::DestroyResource) == 1,
                    "settlement after growth did not recycle exactly the original retired slot "
                    "and resource");
                RequireKind(device.GetBindlessIndex(old), RhiErrorKind::InvalidUsage);
            }
            RequireClean(gpu);
        }

        void CheckSubmitFault(RhiErrorKind kind)
        {
            fake::Gpu gpu;
            const rhi::RhiError fault{"fake submit", "bindless submission fault", {}, kind};
            gpu.Plan(Operation::Submit, 1, fault);
            {
                auto instance = fake::CreateInstance(gpu);
                auto device = CreateBindlessDevice(instance);
                auto& queue = device.GetGraphicsQueue();
                auto data = MakeDynamic(device);
                auto view = Take(device.CreateRawBufferSrv(data.GetHandle(), kView));
                auto sampler = Take(device.AcquireSampler(kRepeat));
                auto list = Take(queue.Begin());
                auto pipeline = MakeComputePipeline(device);
                const std::array<DescriptorReference, 2> reachable{view.GetHandle(),
                                                                   sampler.GetHandle()};
                Check(list.Dispatch(pipeline.GetHandle(), {.descriptors = reachable}, {1, 1, 1}));
                pipeline.Reset();
                data.Reset();
                view.Reset();
                sampler.Reset();
                const auto before = gpu.calls.size();
                RequireError(Take<rhi::RhiError>(queue.Submit(std::move(list))), fault);
                if (kind == RhiErrorKind::DeviceLost)
                {
                    CheckDispatchRelease(gpu, before);
                }
                RequireShutdownError(device, fault, 0, 0);
            }
            if (kind == RhiErrorKind::ExecutionUnknown)
            {
                core::Require(
                    gpu.retainDevice && gpu.live.bindless == 1 && gpu.live.descriptors == 4 &&
                        gpu.live.buffers == 1 && gpu.live.storages == 1 &&
                        gpu.live.pipelines == 1 && gpu.live.devices == 1 &&
                        gpu.live.instances == 1 && gpu.CountCalls(Operation::RetainBindless) == 1 &&
                        gpu.CountCalls(Operation::DestroyDescriptor) == 0 &&
                        gpu.CountCalls(Operation::DestroyResource) == 0,
                    "unknown execution destroyed or reused part of the protected native chain");
                RequireNoViolations(gpu);
            }
            else
            {
                RequireClean(gpu);
            }
        }

        void CheckShutdown(bool timeout)
        {
            fake::Gpu gpu;
            if (timeout)
            {
                gpu.Plan(Operation::ShutdownWait, 1, CompletionStatus::Timeout);
            }
            {
                auto instance = fake::CreateInstance(gpu);
                auto device = CreateBindlessDevice(instance);
                auto& queue = device.GetGraphicsQueue();
                auto data = MakeDynamic(device);
                auto view = Take(device.CreateRawBufferSrv(data.GetHandle(), kView));
                auto pipeline = MakeComputePipeline(device);
                const std::array<DescriptorReference, 1> reachable{view.GetHandle()};
                auto list = Take(queue.Begin());
                Check(list.Dispatch(pipeline.GetHandle(), {.descriptors = reachable}, {1, 1, 1}));
                const auto point = Take(queue.Submit(std::move(list)));
                data.Reset();
                view.Reset();
                pipeline.Reset();
                if (timeout)
                {
                    RequireShutdownError(
                        device, {"fake timeline wait", "device shutdown: graphics timeline"},
                        point.GetValue(), 0);
                }
                else
                {
                    Check(std::move(device).Shutdown());
                    const auto wait = CallIndex(gpu, Operation::ShutdownWait);
                    const auto buffer = CheckDispatchRelease(gpu, wait + 1);
                    core::Require(buffer < CallIndex(gpu, Operation::DestroyBindless),
                                  "shutdown released bindless storage before the buffer");
                }
            }
            if (timeout)
            {
                core::Require(CallIndex(gpu, Operation::ShutdownWait) <
                                      CallIndex(gpu, Operation::RetainBindless) &&
                                  gpu.live.bindless == 1 && gpu.live.descriptors == 3 &&
                                  gpu.live.buffers == 1 && gpu.live.pipelines == 1 &&
                                  gpu.live.storages == 1 &&
                                  gpu.CountCalls(Operation::DestroyDescriptor) == 0 &&
                                  gpu.CountCalls(Operation::DestroyResource) == 0,
                              "unconfirmed shutdown destroyed part of the protected native chain");
                RequireNoViolations(gpu);
            }
            else
            {
                RequireClean(gpu);
            }
        }
    }

    bool RunBindlessContract(std::string_view name)
    {
        constexpr ContractCase cases[]{
            {"bindless-requests", CheckRequests},
            {"bindless-views", CheckViews},
            {"bindless-sampler-leases", CheckSamplerLeases},
            {"bindless-submit-retry", [] { CheckRejectedSubmit(true); }},
            {"bindless-cancel-rejected", [] { CheckRejectedSubmit(false); }},
            {"bindless-close-failure",
             []
             {
                 CheckDiscardFailure(Operation::End);
                 CheckDiscardFailure(Operation::Reset);
             }},
            {"bindless-growth-submit", [] { CheckGrowth(true); }},
            {"bindless-growth-cancel", [] { CheckGrowth(false); }},
            {"bindless-device-lost", [] { CheckSubmitFault(RhiErrorKind::DeviceLost); }},
            {"bindless-execution-unknown",
             [] { CheckSubmitFault(RhiErrorKind::ExecutionUnknown); }},
            {"bindless-shutdown", [] { CheckShutdown(false); }},
            {"bindless-shutdown-timeout", [] { CheckShutdown(true); }},
        };
        return RunContractCase(name, cases);
    }
}
