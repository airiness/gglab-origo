#include "VulkanResults.h"

#include "ContractTestSupport.h"

#include <origo/core/Require.h>

#include <iostream>

namespace
{
    namespace vulkan = origo::rhi::vulkan;
    namespace detail = origo::rhi::detail;
    using namespace origo::rhi::tests;
    using rhi::PresentStatus;

    void CheckDiagnostic(const rhi::RhiError& error, const char* operation, const char* context,
                         VkResult result, RhiErrorKind kind)
    {
        RequireError(error, {operation, context, {}, kind});
        const auto value = static_cast<int32_t>(result);
        const auto text = std::format("VkResult {}", value);
        origo::core::Require(error.backendCode && error.backendCode->type == "VkResult" &&
                                 error.backendCode->value == value &&
                                 error.backendCode->text == text,
                             std::format("{}: expected native diagnostic {}", operation, text));
    }

    void CheckSubmit()
    {
        constexpr const char* operation = "vkQueueSubmit2";
        constexpr const char* frame = "swapchain frame";
        constexpr const char* cleanup = "swapchain image return";

        origo::core::Require(
            std::holds_alternative<std::monostate>(vulkan::ClassifySubmit(VK_SUCCESS, frame)),
            "successful submit did not report success");
        for (const auto result : {VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY})
        {
            const auto rejected =
                Take<detail::NativeNotEnqueued>(vulkan::ClassifySubmit(result, frame));
            CheckDiagnostic(rejected.error, operation, frame, result, RhiErrorKind::Backend);
            const auto rejectedCleanup =
                Take<detail::NativeNotEnqueued>(vulkan::ClassifySubmit(result, cleanup));
            CheckDiagnostic(rejectedCleanup.error, operation, cleanup, result,
                            RhiErrorKind::Backend);
        }
        CheckDiagnostic(Take<rhi::RhiError>(vulkan::ClassifySubmit(VK_ERROR_DEVICE_LOST, frame)),
                        operation, frame, VK_ERROR_DEVICE_LOST, RhiErrorKind::DeviceLost);
        CheckDiagnostic(Take<rhi::RhiError>(vulkan::ClassifySubmit(VK_ERROR_UNKNOWN, frame)),
                        operation, frame, VK_ERROR_UNKNOWN, RhiErrorKind::ExecutionUnknown);
    }

    void CheckPresent()
    {
        constexpr const char* operation = "vkQueuePresentKHR";
        constexpr const char* context = "swapchain present";
        struct StatusCase
        {
            VkResult result;
            PresentStatus status;
        };

        constexpr StatusCase statuses[] = {
            {VK_SUCCESS, PresentStatus::Presented},
            {VK_SUBOPTIMAL_KHR, PresentStatus::Suboptimal},
            {VK_ERROR_OUT_OF_DATE_KHR, PresentStatus::OutOfDate},
        };
        for (const auto& test : statuses)
        {
            origo::core::Require(
                Take(vulkan::ClassifyPresent(test.result)) == test.status &&
                    vulkan::IsPresentEnqueued(test.result),
                std::format("unexpected present status or queue effect for VkResult {}",
                            static_cast<int32_t>(test.result)));
        }

        for (const auto result : {VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY})
        {
            const auto rejected = Take<detail::NativeNotEnqueued>(vulkan::ClassifyPresent(result));
            CheckDiagnostic(rejected.error, operation, context, result, RhiErrorKind::Backend);
            origo::core::Require(!vulkan::IsPresentEnqueued(result),
                                 "a rejected present queued a semaphore wait");
        }

        struct ErrorCase
        {
            VkResult result;
            RhiErrorKind kind;
            bool returned;
        };

        constexpr ErrorCase errors[] = {
            {VK_ERROR_SURFACE_LOST_KHR, RhiErrorKind::Backend, true},
            {VK_ERROR_DEVICE_LOST, RhiErrorKind::DeviceLost, false},
            {VK_ERROR_UNKNOWN, RhiErrorKind::ExecutionUnknown, false},
        };
        for (const auto& test : errors)
        {
            const auto failed =
                Take<detail::NativePresentError>(vulkan::ClassifyPresent(test.result));
            CheckDiagnostic(failed.error, operation, context, test.result, test.kind);
            origo::core::Require(
                failed.returned == test.returned &&
                    vulkan::IsPresentEnqueued(test.result) == test.returned,
                std::format("unexpected present return or queue effect for VkResult {}",
                            static_cast<int32_t>(test.result)));
        }
    }

    void CheckTimelineWait()
    {
        constexpr const char* operation = "vkWaitSemaphores";
        constexpr const char* context = "graphics timeline";
        constexpr const char* shutdown = "swapchain shutdown: graphics timeline";

        origo::core::Require(Take(vulkan::ClassifyTimelineWait(VK_SUCCESS, context)) ==
                                 CompletionStatus::Completed,
                             "successful wait did not confirm completion");
        origo::core::Require(Take(vulkan::ClassifyTimelineWait(VK_TIMEOUT, context)) ==
                                     CompletionStatus::Timeout &&
                                 Take(vulkan::ClassifyTimelineWait(VK_TIMEOUT, shutdown)) ==
                                     CompletionStatus::Timeout,
                             "timeline timeout did not return a timeout status");
        CheckDiagnostic(
            Take<rhi::RhiError>(vulkan::ClassifyTimelineWait(VK_ERROR_DEVICE_LOST, context)),
            operation, context, VK_ERROR_DEVICE_LOST, RhiErrorKind::DeviceLost);
        CheckDiagnostic(
            Take<rhi::RhiError>(vulkan::ClassifyTimelineWait(VK_ERROR_UNKNOWN, context)), operation,
            context, VK_ERROR_UNKNOWN, RhiErrorKind::Backend);
        CheckDiagnostic(vulkan::DescribeTimelineWaitTimeout(shutdown), operation, shutdown,
                        VK_TIMEOUT, RhiErrorKind::Backend);
    }

    void CheckPresentationDiagnostics()
    {
        constexpr const char* waitForFences = "vkWaitForFences";
        constexpr const char* retiredPresents = "retired swapchain presents";
        CheckDiagnostic(vulkan::Error(waitForFences, retiredPresents, VK_ERROR_OUT_OF_HOST_MEMORY),
                        waitForFences, retiredPresents, VK_ERROR_OUT_OF_HOST_MEMORY,
                        RhiErrorKind::Backend);
        CheckDiagnostic(vulkan::Error(waitForFences, retiredPresents, VK_ERROR_DEVICE_LOST),
                        waitForFences, retiredPresents, VK_ERROR_DEVICE_LOST,
                        RhiErrorKind::DeviceLost);

        constexpr const char* waitIdle = "vkDeviceWaitIdle";
        constexpr const char* shutdown = "swapchain shutdown: device idle";
        CheckDiagnostic(vulkan::Error(waitIdle, shutdown, VK_ERROR_DEVICE_LOST), waitIdle, shutdown,
                        VK_ERROR_DEVICE_LOST, RhiErrorKind::DeviceLost);
    }
}

int main()
{
    try
    {
        CheckSubmit();
        CheckPresent();
        CheckTimelineWait();
        CheckPresentationDiagnostics();
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
