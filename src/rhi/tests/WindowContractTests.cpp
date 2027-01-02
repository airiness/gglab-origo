#include "BindlessContractSupport.h"
#include "RhiTestAccess.h"
#include "SwapchainTestSupport.h"
#include "WindowFrame.h"

#include <origo/core/Platform.h>
#if ORIGO_PLATFORM(WINDOWS)
#include <origo/rhi/test/AllocationCounter.h>
#endif
#include <origo/core/Require.h>

#include <new>

namespace origo::rhi::tests
{
    namespace
    {
        using Color = std::array<float, 4>;

        constexpr Color kRed{1.0f, 0.0f, 0.0f, 1.0f};
        constexpr Color kCyan{0.0f, 1.0f, 1.0f, 1.0f};
        constexpr Color kReturnColor{0.0f, 0.0f, 0.0f, 1.0f};
        constexpr rhi::Extent2D kExtent{4, 4};
        constexpr rhi::Extent2D kRebuiltExtent{8, 6};
        constexpr fake::PresentedFrame kWarmup{1, 0, 1, kRed};
        constexpr fake::PresentedFrame kTarget{1, 1, 2, kCyan};
        constexpr fake::PresentedFrame kReturned{1, 1, 2, kReturnColor};

        struct Window
        {
            explicit Window(fake::Gpu& gpu, std::optional<rhi::BindlessDesc> bindless = {})
                : instance(fake::CreateInstance(gpu)), surface(fake::CreateSurface(instance)),
                  device(CreateDevice(instance, &surface, bindless)),
                  queue(device.GetGraphicsQueue()),
                  swapchain(Take(rhi::Swapchain::Create(device, queue, surface, {kExtent})))
            {
            }

            rhi::Instance instance;
            rhi::Surface surface;
            rhi::Device device;
            rhi::Queue& queue;
            rhi::Swapchain swapchain;
        };

        struct ImageIdentity
        {
            uint64_t acquisition;
            uint64_t generation;
            uint32_t index;

            bool operator==(const ImageIdentity&) const = default;
        };

        template <typename Image> ImageIdentity Identify(const Image& image)
        {
            return {image.GetAcquisitionId(), image.GetGeneration(), image.GetImageIndex()};
        }

        struct RecordedFrame
        {
            rhi::AcquiredImage image;
            rhi::CommandList list;
        };

        RecordedFrame RecordFrame(Window& window, const Color& color)
        {
            auto image = Take(window.swapchain.Acquire(kWaitTimeoutNs));
            Check(window.swapchain.ValidateAcquiredImage(window.queue, image));
            core::Require(image.GetGeneration() == window.swapchain.GetInfo().generation,
                          "the acquisition does not match the current swapchain generation");

            constexpr rhi::AccessScope kColorWrite{rhi::PipelineStage::ColorAttachmentOutput,
                                                   rhi::Access::ColorAttachmentWrite};
            constexpr rhi::AccessScope kNoAccess{rhi::PipelineStage::None, rhi::Access::None};
            auto list = Take(window.queue.Begin());
            Check(list.Barrier(image, {rhi::ImageLayout::Undefined,
                                       rhi::ImageLayout::ColorAttachment, kNoAccess, kColorWrite}));
            Check(list.BeginRendering(image, color));
            Check(list.EndRendering());
            Check(list.Barrier(image, {rhi::ImageLayout::ColorAttachment, rhi::ImageLayout::Present,
                                       kColorWrite, kNoAccess}));
            return {std::move(image), std::move(list)};
        }

        void Present(Window& window, rhi::PresentableImage&& image)
        {
            core::Require(Take(window.swapchain.Present(std::move(image))) ==
                              rhi::PresentStatus::Presented,
                          "expected a successful presentation");
        }

        void Confirm(rhi::Queue& queue, rhi::SyncPoint point)
        {
            core::Require(Take(queue.Wait(point, kWaitTimeoutNs)) == CompletionStatus::Completed,
                          "the submitted frame did not complete");
        }

        rhi::SyncPoint PresentFrame(Window& window, const Color& color)
        {
            auto frame = RecordFrame(window, color);
            auto sent = Take(window.queue.Submit(std::move(frame.list), std::move(frame.image)));
            Present(window, std::move(sent.image));
            return sent.point;
        }

        void WarmUp(Window& window)
        {
            const auto first = PresentFrame(window, kRed);
            core::Require(first.GetValue() == kWarmup.point, "unexpected first frame point");
            Confirm(window.queue, first);
        }

        void Close(Window& window)
        {
            Check(std::move(window.swapchain).Shutdown());
            Check(std::move(window.device).Shutdown());
        }

        void RequireFrames(const fake::Gpu& gpu, std::initializer_list<fake::PresentedFrame> frames)
        {
            core::Require(std::ranges::equal(gpu.presented, frames),
                          "unexpected native image, point or clear in the presentation sequence");
        }

        void RequireCompletedPair(const fake::Gpu& gpu, const fake::PresentedFrame& target)
        {
            RequireFrames(gpu, {kWarmup, target});
            core::Require(gpu.CountCalls(Operation::Acquire) == 2, "expected two native acquires");
            core::Require(gpu.CountCalls(Operation::CreateStorage) == 1,
                          "the confirmed first frame's command storage was not reused");
            RequireCalls(gpu, Operation::Wait, {kWarmup.point, target.point},
                         "work waits did not confirm the two frames in order");
            RequireCalls(gpu, Operation::ShutdownWait, {target.point, target.point},
                         "swapchain and device did not each wait for the last frame");
            RequireClean(gpu);
        }

        // A nonzero outstanding point means the image was submitted at that point but never
        // returned. Otherwise the image is still acquired.
        void RequireSwapchainError(Window& window, rhi::RhiError expected, uint64_t submitted,
                                   uint64_t confirmed,
                                   std::optional<ImageIdentity> outstanding = std::nullopt,
                                   uint64_t outstandingPoint = 0)
        {
            const auto error = std::move(window.swapchain).Shutdown();
            core::Require(error.has_value(), "swapchain shutdown did not report the failure");
            expected.message += std::format(
                "; last submitted timeline {}, last confirmed timeline {}", submitted, confirmed);
            if (outstanding)
            {
                expected.message += std::format(
                    "; unreturned acquisition {} (generation {}, image {}, {})",
                    outstanding->acquisition, outstanding->generation, outstanding->index,
                    outstandingPoint ? std::format("submitted at timeline {}", outstandingPoint)
                                     : std::string("acquired"));
            }
            else
            {
                expected.message += "; no unreturned image";
            }
            RequireError(*error, expected);
        }

        void RequireRetainedWindow(const fake::Gpu& gpu)
        {
            core::Require(gpu.live.instances == 1, "the native instance did not survive teardown");
            core::Require(gpu.live.surfaces == 1, "the native surface did not survive teardown");
            core::Require(gpu.live.devices == 1, "the native device did not survive teardown");
            core::Require(gpu.live.swapchains == 1 && gpu.live.swapchainImages == 2,
                          "the native swapchain or its images did not survive teardown");
            core::Require(gpu.live.storages == 1,
                          "the native command storage did not survive teardown");
            RequireNoViolations(gpu);
        }

        void RequireWindowFault(Window& window, const fake::Gpu& gpu, const rhi::RhiError& fault)
        {
            const auto calls = gpu.calls.size();
            RequireError(Take<rhi::RhiError>(window.swapchain.Acquire(kWaitTimeoutNs)), fault);
            RequireError(Take<rhi::RhiError>(window.queue.Begin()), fault);
            core::Require(gpu.calls.size() == calls,
                          "work reached the backend after a latched window fault");
        }

        void CheckWindowPresentModes()
        {
            constexpr SwapchainDesc kDefault{kExtent};
            static_assert(kDefault.presentMode == PresentMode::Fifo);
            fake::Gpu gpu;
            {
                auto instance = fake::CreateInstance(gpu);
                auto surface = fake::CreateSurface(instance);
                auto device = CreateDevice(instance, &surface);
                auto& queue = device.GetGraphicsQueue();
                for (const int value : {-1, 99})
                {
                    const auto unknown = static_cast<PresentMode>(value);
                    auto invalid = Swapchain::Create(device, queue, surface, {kExtent, unknown});
                    core::Require(!gpu.CountCalls(Operation::CreateSwapchain) &&
                                      IsUsageError(std::get_if<RhiError>(&invalid)),
                                  "an unknown present mode reached the backend or was accepted");
                    core::Require(std::string_view(GetPresentModeName(unknown)) == "UNKNOWN",
                                  "an unknown mode was reported as a supported mode");
                }

                const RhiError unsupported{"create swapchain", "IMMEDIATE unavailable"};
                gpu.Plan(Operation::CreateSwapchain, 1, unsupported);
                auto rejected =
                    Swapchain::Create(device, queue, surface, {kExtent, PresentMode::Immediate});
                RequireError(Take<RhiError>(std::move(rejected)), unsupported);
                RequireCalls(gpu, Operation::CreateSwapchain,
                             {static_cast<uint64_t>(PresentMode::Immediate)},
                             "the rejected mode was changed or retried");

                const auto checkMode = [&](SwapchainDesc desc, std::string_view name)
                {
                    auto chain = Take(Swapchain::Create(device, queue, surface, desc));
                    const auto first = chain.GetInfo();
                    core::Require(first.presentMode == desc.presentMode &&
                                      GetPresentModeName(first.presentMode) == name,
                                  "the created swapchain reported a different mode");
                    core::Require(Take(chain.Rebuild(kRebuiltExtent)) == RebuildStatus::Rebuilt,
                                  "the mode test did not rebuild");
                    const auto next = chain.GetInfo();
                    core::Require(next.generation == first.generation + 1 &&
                                      next.extent == kRebuiltExtent &&
                                      next.presentMode == desc.presentMode,
                                  "the rebuilt swapchain lost its mode");
                    Check(std::move(chain).Shutdown());
                };
                checkMode(kDefault, "FIFO");
                checkMode({kExtent, PresentMode::Mailbox}, "MAILBOX");
                checkMode({kExtent, PresentMode::Immediate}, "IMMEDIATE");
                Check(std::move(device).Shutdown());
            }
            RequireClean(gpu);
        }

        const rhi::RhiError kRejectedSubmit{"fake submit", "work was not enqueued"};

        void CheckWindowSubmitRetry()
        {
            fake::Gpu gpu;
            gpu.Plan(Operation::Submit, 2, rhi::detail::NativeNotEnqueued{kRejectedSubmit});
            {
                Window window(gpu);
                WarmUp(window);
                auto frame = RecordFrame(window, kCyan);
                const auto identity = Identify(frame.image);
                auto rejected = Take<rhi::ImageNotEnqueued>(
                    window.queue.Submit(std::move(frame.list), std::move(frame.image)));
                RequireError(rejected.error, kRejectedSubmit);
                core::Require(Identify(rejected.image) == identity,
                              "submit retry changed the acquire token");
                core::Require(gpu.submitted == kWarmup.point,
                              "a rejected submit advanced the timeline");

                auto sent =
                    Take(window.queue.Submit(std::move(rejected.list), std::move(rejected.image)));
                core::Require(Identify(sent.image) == identity,
                              "submit settled a different acquisition");
                core::Require(sent.point.GetValue() == kTarget.point,
                              "submit retry changed the reservation");
                Present(window, std::move(sent.image));
                Confirm(window.queue, sent.point);
                Close(window);
            }
            RequireCalls(gpu, Operation::Submit, {1, 2, 2},
                         "submit retry used a different native point");
            RequireCompletedPair(gpu, kTarget);
        }

        void CheckWindowReturn(bool exhaust)
        {
            fake::Gpu gpu;
            gpu.Plan(Operation::Submit, 2, rhi::detail::NativeNotEnqueued{kRejectedSubmit},
                     exhaust);
            {
                Window window(gpu);
                WarmUp(window);
                ImageIdentity identity;
                {
                    auto frame = RecordFrame(window, kCyan);
                    identity = Identify(frame.image);
                    auto page = Take(window.device.CreateTimestampPage(window.queue, 2));
                    const auto id = Take(frame.list.BeginTimestamps(page, 2));
                    Check(frame.list.WriteTimestamp(id, 0));
                    Check(frame.list.WriteTimestamp(id, 1));
                    Check(frame.list.EndTimestamps(id));
                    auto rejected = Take<rhi::CancelNotEnqueued>(window.swapchain.CancelAcquired(
                        std::move(frame.image), std::move(frame.list)));
                    RequireError(rejected.error, kRejectedSubmit);
                    core::Require(Identify(rejected.image) == identity,
                                  "return retry changed the acquire token");
                    core::Require(gpu.submitted == kWarmup.point,
                                  "a rejected return advanced the timeline");

                    auto retried = window.swapchain.CancelAcquired(std::move(rejected.image),
                                                                   std::move(rejected.list));
                    if (exhaust)
                    {
                        const auto again = Take<rhi::CancelNotEnqueued>(std::move(retried));
                        RequireError(again.error, kRejectedSubmit);
                        core::Require(Identify(again.image) == identity,
                                      "the second failed return changed the acquire token");
                    }
                    else
                    {
                        auto returned = Take(std::move(retried));
                        core::Require(returned.point.GetValue() == kTarget.point,
                                      "return retry changed the reservation");
                        core::Require(Identify(returned.image) == identity,
                                      "return settled a different acquisition");
                        Present(window, std::move(returned.image));
                        Confirm(window.queue, returned.point);
                        std::array<uint64_t, 2> ticks{};
                        auto read = window.queue.TryReadTimestamps(page, id, returned.point, ticks);
                        core::Require(Take<rhi::RhiError>(std::move(read)).kind ==
                                              RhiErrorKind::InvalidUsage &&
                                          !gpu.CountCalls(Operation::ResolveTimestamps) &&
                                          !gpu.CountCalls(Operation::ReadTimestamps),
                                      "image return published the discarded recording");
                    }
                }

                if (exhaust)
                {
                    RequireSwapchainError(window,
                                          {"swapchain shutdown",
                                           "an acquired image was never returned",
                                           {},
                                           RhiErrorKind::InvalidUsage},
                                          kWarmup.point, kWarmup.point, identity);
                    Check(std::move(window.device).Shutdown());
                }
                else
                {
                    Close(window);
                }
            }
            RequireCalls(gpu, Operation::Submit, {1, 2, 2},
                         "return retry used a different native point");
            if (exhaust)
            {
                RequireFrames(gpu, {kWarmup});
                core::Require(gpu.CountCalls(Operation::Acquire) == 2,
                              "expected two native acquires");
                RequireCalls(gpu, Operation::ShutdownWait, {1, 1},
                             "teardown waited for a rejected return");
                RequireClean(gpu);
            }
            else
            {
                RequireCompletedPair(gpu, kReturned);
            }
        }

        void CheckWindowPresentRetry(bool cleanup, bool failDescription = false)
        {
            fake::Gpu gpu;
            const rhi::RhiError error{"fake present", "presentation was not enqueued"};
            gpu.Plan(Operation::Present, 2, rhi::detail::NativeNotEnqueued{error});
            if (failDescription)
            {
                gpu.presentDiagnostic = [] { throw std::bad_alloc{}; };
            }
            {
                Window window(gpu);
                WarmUp(window);
                auto frame = RecordFrame(window, kCyan);
                const auto identity = Identify(frame.image);
                auto sent = [&]() -> rhi::SubmittedImage
                {
                    if (cleanup)
                    {
                        auto returned = Take(window.swapchain.CancelAcquired(
                            std::move(frame.image), std::move(frame.list)));
                        return {returned.point, std::move(returned.image)};
                    }
                    return Take(window.queue.Submit(std::move(frame.list), std::move(frame.image)));
                }();
                auto rejected =
                    Take<rhi::PresentNotEnqueued>(window.swapchain.Present(std::move(sent.image)));
                if (!failDescription)
                {
                    RequireError(rejected.error, error);
                }
                core::Require(!window.device.GetFaultKind() && !gpu.retainDevice,
                              "rejected presentation quarantined the device");
                core::Require(Identify(rejected.image) == identity,
                              "present retry changed the image token");
                RequireFrames(gpu, {kWarmup});
                Present(window, std::move(rejected.image));
                Confirm(window.queue, sent.point);
                Close(window);
            }
            RequireCalls(gpu, Operation::Submit, {1, 2},
                         "present retry submitted graphics work again");
            RequireCalls(gpu, Operation::Present, {1, 2, 2},
                         "present retry used a different native point");
            RequireCompletedPair(gpu, cleanup ? kReturned : kTarget);
        }

        struct FailedPresent
        {
            ImageIdentity image;
            rhi::SyncPoint point;
        };

        // Submits the target frame and presents it into a scripted native present error.
        FailedPresent PresentIntoError(Window& window, const rhi::RhiError& error)
        {
            auto frame = RecordFrame(window, kCyan);
            const auto identity = Identify(frame.image);
            auto sent = Take(window.queue.Submit(std::move(frame.list), std::move(frame.image)));
            core::Require(sent.point.GetValue() == kTarget.point, "unexpected target frame point");
            RequireError(Take<rhi::RhiError>(window.swapchain.Present(std::move(sent.image))),
                         error);
            return {identity, sent.point};
        }

        // The native present failed but returned the image. The swapchain no longer holds it, the
        // failure is not latched, and teardown still drains the queued present.
        void CheckWindowPresentErrorReturned(bool failDescription)
        {
            fake::Gpu gpu;
            const rhi::RhiError error{"fake present", "the image was returned without display"};
            gpu.Plan(Operation::Present, 2, rhi::detail::NativePresentError{error, true});
            {
                Window window(gpu);
                WarmUp(window);
                if (failDescription)
                {
                    gpu.presentDiagnostic = [] { throw std::bad_alloc{}; };
                    auto frame = RecordFrame(window, kCyan);
                    auto sent =
                        Take(window.queue.Submit(std::move(frame.list), std::move(frame.image)));
                    bool threw = false;
                    try
                    {
                        static_cast<void>(window.swapchain.Present(std::move(sent.image)));
                    }
                    catch (const std::bad_alloc&)
                    {
                        threw = true;
                    }
                    core::Require(threw && !window.device.GetFaultKind(),
                                  "an enqueued error became an unknown execution");
                    Confirm(window.queue, sent.point);
                }
                else
                {
                    const auto failed = PresentIntoError(window, error);
                    Confirm(window.queue, failed.point);
                }
                Close(window);
            }
            RequireFrames(gpu, {kWarmup});
            RequireCalls(gpu, Operation::Present, {kWarmup.point, kTarget.point},
                         "the failed present was retried");
            RequireCalls(gpu, Operation::ShutdownWait, {kTarget.point, kTarget.point},
                         "swapchain and device did not each wait for the last frame");
            core::Require(gpu.CountCalls(Operation::DrainPresentation) == 1,
                          "teardown did not drain the returned present");
            RequireClean(gpu);
        }

        // The native present failed without returning the image and left its execution unknown.
        // The failure is latched, shutdown reports the submitted image, and teardown keeps every
        // native object.
        void CheckWindowPresentExecutionUnknown()
        {
            fake::Gpu gpu;
            const rhi::RhiError fault{
                "fake present", "presentation outcome unknown", {}, RhiErrorKind::ExecutionUnknown};
            gpu.Plan(Operation::Present, 2, rhi::detail::NativePresentError{fault, false});
            {
                Window window(gpu);
                WarmUp(window);
                const auto failed = PresentIntoError(window, fault);
                RequireWindowFault(window, gpu, fault);
                RequireSwapchainError(window, fault, kTarget.point, kWarmup.point, failed.image,
                                      kTarget.point);
                RequireShutdownError(window.device, fault, kTarget.point, kWarmup.point);
            }
            RequireFrames(gpu, {kWarmup});
            RequireCalls(gpu, Operation::Present, {kWarmup.point, kTarget.point},
                         "the failed present was retried");
            RequireCalls(gpu, Operation::ShutdownWait, {},
                         "teardown waited after an unknown present");
            core::Require(gpu.CountCalls(Operation::DrainPresentation) == 0,
                          "teardown drained presentation after an unknown present");
            RequireRetainedWindow(gpu);
        }

        void FailDiagnostic()
        {
#if ORIGO_PLATFORM(WINDOWS)
            test::AllocationCounter::FailUntilCleared();
#endif
            throw std::bad_alloc{};
        }

        void CheckInjection()
        {
#if ORIGO_PLATFORM(WINDOWS)
            const bool injected = test::AllocationCounter::ClearPendingFailure();
            core::Require(injected, "allocation failure did not reach teardown");
#endif
        }

#if ORIGO_PLATFORM(WINDOWS)
        void CheckDeviceDescription()
        {
            fake::Gpu gpu;
            const RhiError failure{"wait", "unconfirmed"};
            gpu.Plan(Operation::ShutdownWait, 2, failure);
            gpu.waitDiagnostic = []
            { test::AllocationCounter::FailNextAllocation(sizeof("last submitted timeline")); };
            {
                Window window(gpu);
                PresentFrame(window, kRed);
                Check(std::move(window.swapchain).Shutdown());
                const auto error = std::move(window.device).Shutdown();
                const bool pending = test::AllocationCounter::ClearPendingFailure();
                core::Require(!pending && error && error->operation == failure.operation &&
                                  error->message == failure.message &&
                                  error->kind == failure.kind && gpu.retainDevice,
                              "device shutdown lost its first failure");
            }
        }

        void CheckShutdownDescription(bool fallbackFails)
        {
            fake::Gpu gpu;
            const RhiError failure{"drain", "unconfirmed"};
            gpu.Plan(Operation::DrainPresentation, 1, failure, fallbackFails);
            // Skip short error moves and fail the timeline suffix allocation.
            gpu.drainDiagnostic = []
            { test::AllocationCounter::FailNextAllocation(sizeof("last submitted timeline")); };
            {
                Window window(gpu);
                PresentFrame(window, kRed);
                const auto error = std::move(window.swapchain).Shutdown();
                const bool pending = test::AllocationCounter::ClearPendingFailure();
                core::Require(!pending && error && error->message == failure.message &&
                                  error->operation == failure.operation &&
                                  error->kind == failure.kind,
                              "shutdown lost the first failure while adding context");
                RequireCalls(gpu, Operation::ShutdownWait, {1, 1},
                             "the fallback did not wait for the original point");
                core::Require(gpu.CountCalls(Operation::DrainPresentation) == 2 &&
                                  gpu.retainDevice == fallbackFails,
                              "fallback did not follow the second drain result");
                Check(std::move(window.device).Shutdown());
            }
            if (fallbackFails)
            {
                RequireRetainedWindow(gpu);
            }
            else
            {
                RequireClean(gpu);
            }
        }
#endif

        void CheckLostWaitDiagnostic(bool explicitClose)
        {
            fake::Gpu gpu;
            gpu.Plan(Operation::ShutdownWait, 1,
                     RhiError{"wait", "lost", {}, RhiErrorKind::DeviceLost}, true);
            // Loss permits native destruction even under persistent allocation failure.
            // Preallocate the fake's call log, including the destruction records.
            constexpr size_t kTeardownCallCapacity = 64;
            gpu.calls.reserve(kTeardownCallCapacity);
            gpu.waitDiagnostic = FailDiagnostic;
            {
                Window window(gpu);
                PresentFrame(window, kRed);
                if (explicitClose)
                {
                    bool threw = false;
                    try
                    {
                        static_cast<void>(std::move(window.swapchain).Shutdown());
                    }
                    catch (const std::bad_alloc&)
                    {
                        threw = true;
                    }
                    CheckInjection();
                    core::Require(threw && window.device.GetFaultKind() == RhiErrorKind::DeviceLost,
                                  "graphics wait diagnostic changed confirmed device loss");
                }
            }
            if (!explicitClose)
            {
                CheckInjection();
            }
            core::Require(gpu.lost && !gpu.retainDevice && !gpu.completed &&
                              gpu.CountCalls(Operation::ShutdownWait) == 1 &&
                              !gpu.CountCalls(Operation::DrainPresentation),
                          "lost wait released as unknown, retried or claimed completion");
            RequireClean(gpu);
        }

        void CheckDrainDiagnostic(bool explicitClose)
        {
            fake::Gpu gpu;
            gpu.Plan(Operation::DrainPresentation, 1, RhiError{"drain", "unconfirmed"});
            gpu.drainDiagnostic = FailDiagnostic;
            {
                Window window(gpu);
                PresentFrame(window, kRed);
                if (explicitClose)
                {
                    bool threw = false;
                    try
                    {
                        static_cast<void>(std::move(window.swapchain).Shutdown());
                    }
                    catch (const std::bad_alloc&)
                    {
                        threw = true;
                    }
                    CheckInjection();
                    core::Require(threw && gpu.retainDevice && gpu.live.swapchains == 1 &&
                                      window.device.GetFaultKind() ==
                                          RhiErrorKind::ExecutionUnknown,
                                  "drain diagnostic released the unconfirmed chain");
                }
            }
            if (!explicitClose)
            {
                CheckInjection();
            }
            core::Require(gpu.CountCalls(Operation::DrainPresentation) == 1 &&
                              gpu.CountCalls(Operation::Present) == 1 && gpu.submitted == 1,
                          "retried the failed drain or presented again");
            RequireRetainedWindow(gpu);
        }

        void CheckPresentDiagnostic()
        {
            fake::Gpu gpu;
            gpu.Plan(Operation::Present, 1,
                     rhi::detail::NativePresentError{
                         {"present", "result unknown", {}, RhiErrorKind::ExecutionUnknown}, false});
            gpu.presentDiagnostic = FailDiagnostic;
            {
                Window window(gpu);
                auto frame = RecordFrame(window, kRed);
                auto sent =
                    Take(window.queue.Submit(std::move(frame.list), std::move(frame.image)));
                bool threw = false;
                try
                {
                    static_cast<void>(window.swapchain.Present(std::move(sent.image)));
                }
                catch (const std::bad_alloc&)
                {
                    threw = true;
                }
                CheckInjection();
                constexpr auto unknown = RhiErrorKind::ExecutionUnknown;
                core::Require(threw && window.device.GetFaultKind() == unknown && gpu.retainDevice,
                              "present diagnostic escaped without quarantining the device");
                const auto calls = gpu.calls.size();
                core::Require(
                    Take<RhiError>(window.swapchain.Acquire(kWaitTimeoutNs)).kind == unknown &&
                        Take<RhiError>(window.queue.Begin()).kind == unknown &&
                        Take<RhiError>(window.swapchain.Rebuild(kRebuiltExtent)).kind == unknown &&
                        gpu.calls.size() == calls,
                    "ordinary work reached the device after a throwing present");
                auto closed = std::move(window.swapchain).Shutdown();
                core::Require(closed && closed->kind == unknown, "shutdown lost the present fault");
                const auto device = std::move(window.device).Shutdown();
                core::Require(device && device->kind == unknown, "device lost the present fault");
            }
            core::Require(gpu.presentAttempts == 1 && gpu.submitted == 1 && !gpu.completed &&
                              !gpu.CountCalls(Operation::ShutdownWait) &&
                              !gpu.CountCalls(Operation::Reset) &&
                              !gpu.CountCalls(Operation::DrainPresentation),
                          "a throwing present made false progress");
            RequireRetainedWindow(gpu);
        }

        void CheckWindowWaitTimeout()
        {
            fake::Gpu gpu;
            gpu.Plan(Operation::Wait, 2, CompletionStatus::Timeout);
            {
                Window window(gpu);
                WarmUp(window);
                const auto point = PresentFrame(window, kCyan);
                core::Require(Take(window.queue.Wait(point, kWaitTimeoutNs)) ==
                                  CompletionStatus::Timeout,
                              "the second frame did not report the scripted timeout");
                core::Require(Take(window.queue.Query(point)) == CompletionStatus::Pending,
                              "a timeout confirmed the second frame");
                Confirm(window.queue, point);
                Close(window);
            }
            RequireFrames(gpu, {kWarmup, kTarget});
            core::Require(gpu.CountCalls(Operation::Acquire) == 2, "expected two native acquires");
            RequireCalls(gpu, Operation::Wait, {1, 2, 2}, "retry did not confirm the same frame");
            RequireCalls(gpu, Operation::ShutdownWait, {2, 2},
                         "swapchain and device did not each wait for the last frame");
            RequireClean(gpu);
        }

        enum class ShutdownScenario
        {
            AfterWorkTimeouts,
            FallbackCompletes,
            FallbackTimesOut
        };

        void CheckWindowShutdownTimeout(ShutdownScenario scenario)
        {
            fake::Gpu gpu;
            gpu.Plan(Operation::ShutdownWait, 1, CompletionStatus::Timeout);
            if (scenario == ShutdownScenario::AfterWorkTimeouts)
            {
                gpu.Plan(Operation::Wait, 2, CompletionStatus::Timeout, true);
            }
            const bool unconfirmed = scenario == ShutdownScenario::FallbackTimesOut;
            if (unconfirmed)
            {
                gpu.Plan(Operation::ShutdownWait, 2, CompletionStatus::Timeout);
            }
            {
                Window window(gpu);
                WarmUp(window);
                const auto point = PresentFrame(window, kCyan);
                if (scenario == ShutdownScenario::AfterWorkTimeouts)
                {
                    core::Require(Take(window.queue.Wait(point, kWaitTimeoutNs)) ==
                                          CompletionStatus::Timeout &&
                                      Take(window.queue.Wait(point, kWaitTimeoutNs)) ==
                                          CompletionStatus::Timeout,
                                  "expected two timeouts on the second frame");
                    RequireCalls(gpu, Operation::Wait, {1, 2, 2},
                                 "work waited on the wrong points");
                }
                RequireSwapchainError(
                    window, {"fake timeline wait", "swapchain shutdown: graphics timeline"},
                    kTarget.point, kWarmup.point);
                RequireCalls(gpu, Operation::ShutdownWait, {2, 2},
                             "swapchain did not retry only the last point during teardown");
                core::Require(gpu.CountCalls(Operation::Reset) == 1,
                              "timed-out command storage was reset again");
                core::Require(
                    gpu.CountCalls(Operation::DrainPresentation) == (unconfirmed ? 0u : 1u),
                    "presentation was drained without the required graphics confirmation");
                core::Require(gpu.live.swapchains == (unconfirmed ? 1u : 0u),
                              "the swapchain lifetime did not follow the fallback result");
                Check(std::move(window.device).Shutdown());
            }
            RequireFrames(gpu, {kWarmup, kTarget});
            core::Require(gpu.CountCalls(Operation::Acquire) == 2, "expected two native acquires");
            RequireCalls(gpu, Operation::ShutdownWait, {2, 2, 2},
                         "device shutdown did not wait once on the last frame");
            if (unconfirmed)
            {
                RequireRetainedWindow(gpu);
            }
            else
            {
                RequireClean(gpu);
            }
        }

        void CheckWindowSubmitFault(RhiErrorKind kind)
        {
            fake::Gpu gpu;
            const rhi::RhiError fault{
                "fake submit", "terminal window submission failure", {}, kind};
            gpu.Plan(Operation::Submit, 2, fault);
            {
                Window window(gpu);
                WarmUp(window);
                auto frame = RecordFrame(window, kCyan);
                const auto identity = Identify(frame.image);
                RequireError(Take<rhi::RhiError>(window.queue.Submit(std::move(frame.list),
                                                                     std::move(frame.image))),
                             fault);
                RequireWindowFault(window, gpu, fault);
                RequireSwapchainError(window, fault, kWarmup.point, kWarmup.point, identity);
                RequireShutdownError(window.device, fault, kWarmup.point, kWarmup.point);
            }
            RequireFrames(gpu, {kWarmup});
            core::Require(gpu.CountCalls(Operation::Acquire) == 2, "expected two native acquires");
            RequireCalls(gpu, Operation::Submit, {1, 2}, "unexpected submits after terminal fault");
            if (kind == RhiErrorKind::ExecutionUnknown)
            {
                RequireCalls(gpu, Operation::ShutdownWait, {},
                             "teardown waited on an unknown execution");
                core::Require(gpu.CountCalls(Operation::DrainPresentation) == 0,
                              "teardown drained presentation after unknown execution");
                RequireRetainedWindow(gpu);
            }
            else
            {
                RequireCalls(gpu, Operation::ShutdownWait, {1},
                             "swapchain waited on an unconfirmed submit");
                RequireClean(gpu);
            }
        }

        void CheckWindowRebuildFault(RhiErrorKind kind)
        {
            fake::Gpu gpu;
            const rhi::RhiError error{
                "fake rebuild collection", "could not collect old images", {}, kind};
            gpu.Plan(Operation::Rebuild, 1, error);
            {
                Window window(gpu);
                WarmUp(window);
                RequireError(Take<rhi::RhiError>(window.swapchain.Rebuild(kRebuiltExtent)), error);
                const auto info = window.swapchain.GetInfo();
                core::Require(info.generation == 2 && info.extent == kRebuiltExtent,
                              "the published generation did not remain current");
                if (kind == RhiErrorKind::DeviceLost)
                {
                    RequireWindowFault(window, gpu, error);
                    RequireSwapchainError(window, error, kWarmup.point, kWarmup.point);
                    RequireShutdownError(window.device, error, kWarmup.point, kWarmup.point);
                    RequireFrames(gpu, {kWarmup});
                }
                else
                {
                    Confirm(window.queue, PresentFrame(window, kRed));
                    Confirm(window.queue, PresentFrame(window, kCyan));
                    RequireFrames(gpu, {kWarmup, {2, 0, 2, kRed}, {2, 1, 3, kCyan}});
                    Close(window);
                }
            }
            RequireClean(gpu);
        }

        void CheckExpiredAcquisition()
        {
            fake::Gpu gpu;
            {
                Window window(gpu);
                auto frame = RecordFrame(window, kRed);
                auto sent =
                    Take(window.queue.Submit(std::move(frame.list), std::move(frame.image)));
                Present(window, std::move(sent.image));
                Confirm(window.queue, sent.point);

                auto returned = Take(window.swapchain.Acquire(kWaitTimeoutNs));
                const auto returnedIndex = returned.GetImageIndex();
                auto release =
                    Take<rhi::ReturnedImage>(window.swapchain.CancelAcquired(std::move(returned)));
                Present(window, std::move(release.image));
                Confirm(window.queue, release.point);
                Confirm(window.queue, PresentFrame(window, kRed));
                auto reacquired = Take(window.swapchain.Acquire(kWaitTimeoutNs));
                core::Require(reacquired.GetImageIndex() == returnedIndex &&
                                  reacquired.GetAcquisitionId() != returned.GetAcquisitionId(),
                              "the same back buffer was not acquired under a new identity");
                auto list = Take(window.queue.Begin());
                const auto calls = gpu.CountCalls(Operation::RecordResource);
                for (const auto* expired : {&frame.image, &returned})
                {
                    const auto error =
                        list.Barrier(*expired, {rhi::ImageLayout::Undefined,
                                                rhi::ImageLayout::ColorAttachment,
                                                {},
                                                {rhi::PipelineStage::ColorAttachmentOutput,
                                                 rhi::Access::ColorAttachmentWrite}});
                    core::Require(error && error->kind == RhiErrorKind::InvalidUsage,
                                  "an expired acquisition could still record");
                }
                core::Require(gpu.CountCalls(Operation::RecordResource) == calls,
                              "an expired acquisition reached native recording");
                Take(window.queue.Cancel(std::move(list)));
                auto cleanup = Take<rhi::ReturnedImage>(
                    window.swapchain.CancelAcquired(std::move(reacquired)));
                Present(window, std::move(cleanup.image));
                Confirm(window.queue, cleanup.point);
                Close(window);
            }
            RequireClean(gpu);
        }

        void CheckAdapterCapacity()
        {
            fake::Gpu gpu;
            gpu.bindlessLimits = {8, 3};
            {
                Window window(gpu);
                WarmUp(window);
                core::Require(!window.device.GetBindlessInfo() &&
                                  gpu.CountCalls(Operation::CheckBindless) == 0,
                              "a basic window clear required bindless storage");
                constexpr BindlessDesc draw{128, 4};
                const auto selection = SelectAdapters(Take(window.instance.EnumerateAdapters(
                    {.surface = &window.surface, .bindless = draw})));
                core::Require(selection.attempts.empty() && selection.candidates.size() == 1 &&
                                  selection.candidates.front().rejectionReasons ==
                                      std::vector<std::string>{
                                          "resource descriptor capacity exceeds the adapter limit",
                                          "sampler descriptor capacity exceeds the adapter limit"},
                              "the same adapter qualified for a draw beyond its descriptor limits");
                Close(window);
            }
            RequireFrames(gpu, {kWarmup});
            RequireClean(gpu);
        }

        void CheckBindlessReturn()
        {
            fake::Gpu gpu;
            {
                Window window(gpu, rhi::BindlessDesc{3, 3});
                constexpr auto sampled = rhi::ImageLayout::ShaderReadOnly;
                constexpr auto color = rhi::ImageLayout::ColorAttachment;
                constexpr rhi::AccessScope shaderRead{rhi::PipelineStage::ComputeShader,
                                                      rhi::Access::ShaderRead};
                constexpr rhi::AccessScope colorWrite{rhi::PipelineStage::ColorAttachmentOutput,
                                                      rhi::Access::ColorAttachmentWrite};
                auto buffer = Take(window.device.CreateBuffer(
                    {128, rhi::MemoryUsage::Dynamic, rhi::BufferUsage::ShaderRead}));
                auto view = Take(window.device.CreateRawBufferSrv(buffer.GetHandle(), {0, 64}));
                auto texture = Take(window.device.CreateTexture(
                    {kExtent.width, kExtent.height, rhi::TextureFormat::Rgba8Unorm,
                     rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled}));
                const auto target = texture.GetHandle();
                auto textureView = Take(window.device.CreateSampledTextureView(target));
                auto prepare = Take(window.queue.Begin());
                Check(prepare.Barrier(target,
                                      {rhi::ImageLayout::Undefined, sampled, {}, shaderRead}));
                const auto prepared = Take(window.queue.Submit(std::move(prepare)));
                Confirm(window.queue, prepared);

                auto pipeline = MakeComputePipeline(window.device);
                auto frame = RecordFrame(window, kCyan);
                const std::array<DescriptorReference, 2> references{view.GetHandle(),
                                                                    textureView.GetHandle()};
                Check(frame.list.Dispatch(pipeline.GetHandle(), {.descriptors = references},
                                          {1, 1, 1}));
                const auto& slot = detail::RhiTestAccess::GetTextureSlot(window.device, target);
                core::Require(slot.pendingLayout == sampled && slot.pending,
                              "sampling did not register the texture in the window batch");
                buffer.Reset();
                view.Reset();
                const auto firstReturnCall = gpu.calls.size();
                auto returned = Take<rhi::ReturnedImage>(
                    window.swapchain.CancelAcquired(std::move(frame.image), std::move(frame.list)));
                core::Require(returned.point.GetValue() == prepared.GetValue() + 1 &&
                                  gpu.live.descriptors == 3 && gpu.live.buffers == 0 &&
                                  gpu.bindings.size() == 1 && gpu.dispatches.size() == 1,
                              "return commands retained the discarded bindless work");
                core::Require(!slot.pendingLayout && !slot.pending &&
                                  slot.lastSubmittedUse == prepared.GetValue(),
                              "image return kept the discarded texture recording");

                const auto reset = CallIndex(gpu, Operation::Reset, firstReturnCall);
                const auto descriptor =
                    CallIndex(gpu, Operation::DestroyDescriptor, firstReturnCall);
                const auto resource = CallIndex(gpu, Operation::DestroyResource, firstReturnCall);
                const auto submit = CallIndex(gpu, Operation::Submit, firstReturnCall);
                core::Require(reset < descriptor && descriptor < resource && resource < submit,
                              "image return did not discard bindless references before reusing the "
                              "reservation");
                pipeline.Reset();
                core::Require(gpu.live.pipelines == 0,
                              "image return kept the discarded dispatch pipeline in flight");
                Present(window, std::move(returned.image));
                Confirm(window.queue, returned.point);
                RequireFrames(gpu, {{1, 0, returned.point.GetValue(), kReturnColor}});

                auto next = Take(window.queue.Begin());
                Check(next.Barrier(target, {sampled, color, shaderRead, colorWrite}));
                Check(next.BeginRendering(target, {}));
                Check(next.EndRendering());
                Take(window.queue.Cancel(std::move(next)));
                textureView.Reset();
                texture.Reset();
                Close(window);
            }
            RequireClean(gpu);
        }

        void CheckHostSettlement()
        {
            const detail::NativeNotEnqueued rejected{kRejectedSubmit};
            for (bool recorded : {false, true})
            {
                fake::Gpu gpu;
                const RhiError begin{"fake begin", "not started"};
                if (recorded)
                {
                    gpu.Plan(Operation::Submit, 1, rejected);
                }
                else
                {
                    gpu.Plan(Operation::Begin, 1, begin);
                }
                const size_t attempts = recorded ? 1 : 0;
                gpu.Plan(Operation::Submit, attempts + 1, rejected);
                gpu.Plan(Operation::Present, 1, rejected);
                {
                    Window window(gpu);
                    WindowFrame frame(window.queue, window.swapchain);
                    bool failed = false;
                    try
                    {
                        static_cast<void>(frame.Render(false));
                    }
                    catch (const std::runtime_error& error)
                    {
                        failed = error.what() == FormatError(recorded ? kRejectedSubmit : begin);
                    }
                    core::Require(failed && frame.Pending() && !gpu.submitted &&
                                      gpu.CountCalls(Operation::Submit) == attempts,
                                  "failed host frame must retain the original acquisition");
                    core::Require(
                        !frame.Settle() && frame.Pending() && !gpu.submitted &&
                            gpu.CountCalls(Operation::Submit) == attempts + 1 &&
                            !gpu.presentAttempts,
                        "rejected return lost the original list or advanced the timeline");
                    core::Require(!frame.Settle() && frame.Pending() && gpu.submitted == 1 &&
                                      !gpu.presentAttempts,
                                  "return did not produce exactly one cleanup submission");
                    const auto begins = gpu.CountCalls(Operation::Begin);
                    core::Require(!frame.Settle() && frame.Pending() && gpu.presentAttempts == 1 &&
                                      !frame.Settle() && !frame.Pending() &&
                                      gpu.presentAttempts == 2 &&
                                      gpu.CountCalls(Operation::Acquire) == 1 &&
                                      gpu.CountCalls(Operation::Begin) == begins &&
                                      gpu.CountCalls(Operation::Submit) == attempts + 2,
                                  "cleanup retry re-recorded work or published a business frame");
                    RequireFrames(gpu, {{1, 0, 1, kReturnColor}});
                    Close(window);
                }
                RequireClean(gpu);
            }

            fake::Gpu gpu;
            gpu.Plan(Operation::Present, 1, rejected);
            gpu.Plan(Operation::Present, 2, rejected);
            gpu.Plan(Operation::Present, 3, PresentStatus::OutOfDate);
            {
                Window window(gpu);
                WindowFrame frame(window.queue, window.swapchain);
                core::Require(
                    !frame.Render(false) && frame.Pending() && gpu.submitted == 1 &&
                        gpu.presentAttempts == 1 && !frame.Render(true) && frame.Pending() &&
                        gpu.presentAttempts == 2 && frame.Settle() == PresentStatus::OutOfDate &&
                        !frame.Pending() && gpu.presentAttempts == 3 &&
                        gpu.CountCalls(Operation::Acquire) == 1 &&
                        gpu.CountCalls(Operation::Begin) == 1 &&
                        gpu.CountCalls(Operation::Submit) == 1 &&
                        Take(window.swapchain.Rebuild(kRebuiltExtent)) == RebuildStatus::Rebuilt,
                    "host must retry only Present and release the image before rebuild");
                Close(window);
            }
            RequireClean(gpu);
        }

        constexpr ContractCase kCases[] = {
            {"window-present-modes", CheckWindowPresentModes},
            {"window-host-settlement", CheckHostSettlement},
            {"window-submit-not-enqueued", CheckWindowSubmitRetry},
            {"window-cleanup-not-enqueued", [] { CheckWindowReturn(false); }},
            {"window-cleanup-exhausted", [] { CheckWindowReturn(true); }},
            {"window-present-not-enqueued", [] { CheckWindowPresentRetry(false); }},
            {"window-cleanup-present-not-enqueued", [] { CheckWindowPresentRetry(true); }},
            {"window-present-error-returned", [] { CheckWindowPresentErrorReturned(false); }},
            {"window-returned-diagnostic", [] { CheckWindowPresentErrorReturned(true); }},
            {"window-present-execution-unknown", CheckWindowPresentExecutionUnknown},
            {"window-drain-diagnostic", [] { CheckDrainDiagnostic(true); }},
            {"window-drain-fallback", [] { CheckDrainDiagnostic(false); }},
            {"window-present-diagnostic", CheckPresentDiagnostic},
#if ORIGO_PLATFORM(WINDOWS)
            {"window-device-description", CheckDeviceDescription},
            {"window-shutdown-description", [] { CheckShutdownDescription(true); }},
            {"window-shutdown-description-recovered", [] { CheckShutdownDescription(false); }},
#endif
            {"window-wait-lost-diagnostic", [] { CheckLostWaitDiagnostic(true); }},
            {"window-wait-lost-fallback", [] { CheckLostWaitDiagnostic(false); }},
            {"window-reject-diagnostic", [] { CheckWindowPresentRetry(false, true); }},
            {"window-return-diagnostic", [] { CheckWindowPresentRetry(true, true); }},
            {"window-wait-timeout", CheckWindowWaitTimeout},
            {"window-wait-exhausted",
             [] { CheckWindowShutdownTimeout(ShutdownScenario::AfterWorkTimeouts); }},
            {"window-shutdown-timeout",
             [] { CheckWindowShutdownTimeout(ShutdownScenario::FallbackCompletes); }},
            {"window-shutdown-unconfirmed",
             [] { CheckWindowShutdownTimeout(ShutdownScenario::FallbackTimesOut); }},
            {"window-device-lost", [] { CheckWindowSubmitFault(RhiErrorKind::DeviceLost); }},
            {"window-execution-unknown",
             [] { CheckWindowSubmitFault(RhiErrorKind::ExecutionUnknown); }},
            {"window-rebuild-collect-error",
             [] { CheckWindowRebuildFault(RhiErrorKind::Backend); }},
            {"window-rebuild-device-lost",
             [] { CheckWindowRebuildFault(RhiErrorKind::DeviceLost); }},
            {"window-expired-acquisition", CheckExpiredAcquisition},
            {"window-adapter-capacity", CheckAdapterCapacity},
            {"window-bindless-return", CheckBindlessReturn},
        };
    }

    bool RunWindowContract(std::string_view name)
    {
        return RunContractCase(name, kCases);
    }
}
