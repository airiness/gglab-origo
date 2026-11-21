#include "VulkanDevice.h"

#include "SurfaceSupport.h"

#include <algorithm>
#include <atomic>
#include <bit>
#include <cstdio>
#include <limits>
#include <utility>

namespace origo::rhi
{
    namespace
    {
        VkResult QueryColorTarget(VkPhysicalDevice gpu, VkImageFormatProperties& properties)
        {
            return vkGetPhysicalDeviceImageFormatProperties(
                gpu, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL,
                vulkan::kColorTargetUsage, 0, &properties);
        }

        // Replaces the queue family and retirement details from enumeration with what the
        // device actually uses.
        void SetPresentationDetails(AdapterInfo& adapter, uint32_t queueFamilyIndex,
                                    const char* presentFenceExtension)
        {
            std::erase_if(adapter.backendDetails,
                          [](const AdapterDetail& detail)
                          {
                              return detail.key == "graphicsQueueFamily" ||
                                     detail.key == "graphicsPresentQueueFamily" ||
                                     detail.key == "swapchainRetirement";
                          });
            vulkan::AddQueueFamilyDetail(adapter, queueFamilyIndex, true);
            vulkan::AddSwapchainRetirementDetail(adapter, presentFenceExtension);
        }

#if ORIGO_DEVELOPMENT_BUILD
        // Each case replaces calls by operation and per-operation call number, so it does not
        // depend on timeline values. The window fault tests present one frame before the
        // target.
        vulkan::FaultPlan MakeFaultPlan(WindowFaultTest test)
        {
            using vulkan::FaultOperation;
            using vulkan::FaultPlan;
            constexpr auto kNotEnqueued = VK_ERROR_OUT_OF_HOST_MEMORY;
            switch (test)
            {
            case WindowFaultTest::None:
                return {};
            case WindowFaultTest::SubmitNotEnqueued:
            case WindowFaultTest::CleanupNotEnqueued:
                return FaultPlan{{FaultOperation::Submit, 2, kNotEnqueued}};
            case WindowFaultTest::CleanupExhausted:
                return FaultPlan{{FaultOperation::Submit, 2, kNotEnqueued, true}};
            case WindowFaultTest::PresentNotEnqueued:
            case WindowFaultTest::CleanupPresentNotEnqueued:
                return FaultPlan{{FaultOperation::Present, 2, kNotEnqueued}};
            case WindowFaultTest::WaitTimeout:
                return FaultPlan{{FaultOperation::TimelineWait, 2, VK_TIMEOUT}};
            case WindowFaultTest::WaitExhausted:
                return FaultPlan{{FaultOperation::TimelineWait, 2, VK_TIMEOUT, true},
                                 {FaultOperation::ShutdownTimelineWait, 1, VK_TIMEOUT}};
            case WindowFaultTest::DeviceLost:
                return FaultPlan{{FaultOperation::Submit, 2, VK_ERROR_DEVICE_LOST}};
            case WindowFaultTest::ShutdownWaitTimeout:
                return FaultPlan{{FaultOperation::ShutdownTimelineWait, 1, VK_TIMEOUT}};
            case WindowFaultTest::ShutdownDeviceLost:
                return FaultPlan{{FaultOperation::ShutdownIdleWait, 1, VK_ERROR_DEVICE_LOST}};
            }
            return {};
        }
#endif
    }

    uint64_t vulkan::TakeObjectId()
    {
        static std::atomic<uint64_t> next{1};
        return next.fetch_add(1, std::memory_order_relaxed);
    }

    RhiError vulkan::UsageError(const char* operation, const char* message)
    {
        return {operation, message, {}, RhiErrorKind::InvalidUsage};
    }

    bool vulkan::IsColorTexture(const TextureDesc& desc)
    {
        return desc.format == TextureFormat::Rgba8Unorm && desc.width && desc.height;
    }

    bool vulkan::IsCopyRowPitch(uint32_t pitch, uint64_t rowBytes)
    {
        return pitch >= rowBytes && pitch % kRgba8BytesPerTexel == 0 &&
               pitch <= static_cast<uint32_t>(std::numeric_limits<int32_t>::max());
    }

    uint64_t vulkan::GetCopySize(const TextureDesc& desc, uint32_t rowPitchBytes)
    {
        return static_cast<uint64_t>(desc.height - 1) * rowPitchBytes +
               static_cast<uint64_t>(desc.width) * kRgba8BytesPerTexel;
    }

    std::optional<uint32_t> vulkan::FindMemoryType(const VkPhysicalDeviceMemoryProperties& memory,
                                                   uint32_t allowedTypes,
                                                   VkMemoryPropertyFlags required)
    {
        for (uint32_t i = 0; i < memory.memoryTypeCount; ++i)
        {
            if ((allowedTypes & (1u << i)) &&
                (memory.memoryTypes[i].propertyFlags & required) == required)
            {
                return i;
            }
        }
        return {};
    }

    std::optional<RhiError> vulkan::CheckColorReadback(const PhysicalAdapter& gpu,
                                                       const TextureDesc& desc,
                                                       std::vector<std::string>& reasons)
    {
        VkImageFormatProperties image{};
        const VkResult result = QueryColorTarget(gpu.handle, image);
        if (result != VK_SUCCESS && result != VK_ERROR_FORMAT_NOT_SUPPORTED)
        {
            return RhiError{"vkGetPhysicalDeviceImageFormatProperties", gpu.info.name, result};
        }
        if (result == VK_ERROR_FORMAT_NOT_SUPPORTED ||
            !(image.sampleCounts & VK_SAMPLE_COUNT_1_BIT) || image.maxExtent.width < desc.width ||
            image.maxExtent.height < desc.height)
        {
            reasons.emplace_back(
                std::to_string(desc.width) + "x" + std::to_string(desc.height) +
                " single-sample RGBA8_UNORM color attachment / transfer source unavailable");
        }
        VkPhysicalDeviceMemoryProperties memory{};
        vkGetPhysicalDeviceMemoryProperties(gpu.handle, &memory);
        if (!FindMemoryType(memory, UINT32_MAX, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT))
        {
            reasons.emplace_back("no host-visible memory type");
        }
        return {};
    }

    Device::State::State(Instance::State& owner)
        : instance(owner), graphics(std::make_unique<Queue::State>(*this))
    {
    }

    void Device::State::CheckThread() const
    {
        ORIGO_DEV_ASSERT(instance->ownerThread == std::this_thread::get_id());
    }

    RhiError Device::State::Error(const char* operation, const char* message, VkResult result,
                                  bool executionUnknown)
    {
        auto kind = RhiErrorKind::Backend;
        if (result == VK_ERROR_DEVICE_LOST)
        {
            kind = RhiErrorKind::DeviceLost;
        }
        else if (executionUnknown)
        {
            kind = RhiErrorKind::ExecutionUnknown;
        }
        RhiError error{operation, message, result, kind};
        if (!fault && (kind == RhiErrorKind::DeviceLost || kind == RhiErrorKind::ExecutionUnknown))
        {
            fault = error;
        }
        return error;
    }

    std::optional<RhiError> Device::State::Drain()
    {
        drained = true;
        auto& queue = *graphics.m_State;
        if (fault)
        {
            if (fault->kind == RhiErrorKind::ExecutionUnknown)
            {
                RetainNativeUntilExit();
            }
            return queue.DescribeCompletion(*fault);
        }
        if (queue.submitted)
        {
            auto waited =
                queue.WaitNative(queue.submitted, vulkan::kGraphicsWaitTimeoutNs,
                                 vulkan::FaultOperation::ShutdownTimelineWait, "device shutdown");
            if (const auto* error = std::get_if<RhiError>(&waited))
            {
                if (error->kind != RhiErrorKind::DeviceLost)
                {
                    RetainNativeUntilExit();
                }
                return queue.DescribeCompletion(*error);
            }
            if (std::get<CompletionStatus>(waited) == CompletionStatus::Timeout)
            {
                RetainNativeUntilExit();
                return queue.DescribeCompletion(
                    {"vkWaitSemaphores", "device shutdown: graphics timeline", VK_TIMEOUT});
            }
        }
        return {};
    }

    void Device::State::RetainNativeUntilExit()
    {
        // A child may already have abandoned its native handles. Keep its parents alive
        // even if a later wait succeeds or confirms device loss.
        retainNative = true;
        instance->retainUntilExit = true;
    }

    Device::State::~State()
    {
        CheckThread();
        ORIGO_DEV_ASSERT(liveChildren == 0 && !graphics.m_State->pending);
        if (!drained)
        {
            // Only real results decide whether native objects can be freed.
            DisableFaults();
            if (const auto error = Drain())
            {
                // The checks treat this marker as a failure: real results could not confirm
                // completion either.
                std::fprintf(stderr, "device teardown: completion unconfirmed (%s: %s)\n",
                             error->operation.c_str(), error->message.c_str());
            }
        }
        graphics.m_State.reset();
        if (!retainNative && device)
        {
            vkDestroyDevice(device, nullptr);
        }
    }

    Device::Device(std::unique_ptr<State> state) : m_State(std::move(state))
    {
    }
    Device::Device(Device&&) noexcept = default;
    Device::~Device() = default;

    std::optional<RhiError> Device::Shutdown() &&
    {
        if (!m_State)
        {
            return vulkan::UsageError("device shutdown", "no device");
        }
        m_State->CheckThread();
        if (m_State->liveChildren || m_State->graphics.m_State->pending)
        {
            return vulkan::UsageError("device shutdown",
                                      "resources or a pending command list still exist");
        }
        auto state = std::move(m_State);
        return state->Drain();
    }

    const AdapterInfo& Device::GetAdapterInfo() const
    {
        m_State->CheckThread();
        return m_State->adapter;
    }

    Queue& Device::GetGraphicsQueue()
    {
        m_State->CheckThread();
        return m_State->graphics;
    }

    std::variant<CopyFootprint, RhiError> Device::GetCopyFootprint(const TextureDesc& desc,
                                                                   uint32_t rowPitchAlignment) const
    {
        m_State->CheckThread();
        constexpr const char* operation = "query copy footprint";
        if (!vulkan::IsColorTexture(desc) || desc.width > m_State->maxColorExtent.width ||
            desc.height > m_State->maxColorExtent.height)
        {
            return vulkan::UsageError(operation, "unsupported texture description");
        }
        if (!std::has_single_bit(rowPitchAlignment))
        {
            return vulkan::UsageError(operation, "row alignment must be a nonzero power of two");
        }
        constexpr uint32_t texelBytes = vulkan::kRgba8BytesPerTexel;
        const uint32_t alignment = std::max(texelBytes, rowPitchAlignment);
        const uint64_t rowBytes = static_cast<uint64_t>(desc.width) * texelBytes;
        const uint64_t rowPitch = (rowBytes + alignment - 1) & ~(uint64_t{alignment} - 1);
        if (rowPitch > std::numeric_limits<int32_t>::max())
        {
            return vulkan::UsageError(operation, "row pitch exceeds the backend limit");
        }
        const auto pitch = static_cast<uint32_t>(rowPitch);
        return CopyFootprint{pitch, alignment, texelBytes, vulkan::GetCopySize(desc, pitch)};
    }

    std::variant<Device, AdapterRejection, RhiError>
    Instance::CreateDevice(const AdapterId& adapter, const DeviceDesc& desc)
    {
        auto& owner = *m_State;
        ORIGO_DEV_ASSERT(owner.ownerThread == std::this_thread::get_id());
        if (desc.colorReadback && !vulkan::IsColorTexture(*desc.colorReadback))
        {
            return vulkan::UsageError("create device", "unsupported readback texture description");
        }
#if !ORIGO_DEVELOPMENT_BUILD
        if (desc.faultTest != WindowFaultTest::None)
        {
            return vulkan::UsageError("create device",
                                      "fault simulation requires a development build");
        }
#endif
        auto found = owner.FindAdapter(adapter);
        if (auto* error = std::get_if<RhiError>(&found))
        {
            return std::move(*error);
        }
        const auto& gpu = std::get<vulkan::PhysicalAdapter>(found);
        std::optional<vulkan::PresentationSetup> presentation;
        if (desc.presentation)
        {
            const auto& target = *desc.presentation->m_State;
            if (&*target.instance != &owner)
            {
                return vulkan::UsageError("create device",
                                          "the presentation surface comes from another instance");
            }
            // Enumeration keeps no presentation setup. Probe again for the queue family,
            // swapchain support and present fences, which may have changed with the window.
            AdapterRejection rejection;
            auto probed =
                vulkan::ProbePresentation(gpu, target.surface, owner.extensions, rejection.reasons);
            if (auto* error = std::get_if<RhiError>(&probed))
            {
                return std::move(*error);
            }
            if (!std::holds_alternative<vulkan::PresentationSetup>(probed))
            {
                return rejection;
            }
            presentation = std::get<vulkan::PresentationSetup>(probed);
        }
        else if (!gpu.graphicsQueueFamilyIndex)
        {
            return RhiError{"create device", gpu.info.name + ": no graphics queue family", {}};
        }

        auto state = std::make_unique<Device::State>(owner);
        auto& queue = *state->graphics.m_State;
        queue.familyIndex =
            presentation ? presentation->queueFamilyIndex : *gpu.graphicsQueueFamilyIndex;
        const char* presentFenceExtension =
            presentation ? presentation->presentFenceExtension : nullptr;
        const char* extensions[] = {VK_KHR_SWAPCHAIN_EXTENSION_NAME, presentFenceExtension};
        const size_t extensionCount = presentation ? (presentFenceExtension ? 2 : 1) : 0;
        VkPhysicalDeviceSwapchainMaintenance1FeaturesEXT maintenance{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SWAPCHAIN_MAINTENANCE_1_FEATURES_EXT};
        maintenance.swapchainMaintenance1 = VK_TRUE;
        auto created = vulkan::CreateGraphicsDevice(gpu, queue.familyIndex,
                                                    std::span(extensions, extensionCount),
                                                    presentFenceExtension ? &maintenance : nullptr);
        if (auto* error = std::get_if<RhiError>(&created))
        {
            return std::move(*error);
        }
        state->gpu = gpu.handle;
        state->device = std::get<VkDevice>(created);
        state->adapter = gpu.info;
        state->presentation = presentation.has_value();
        state->presentFenceExtension = presentFenceExtension;
        if (presentation)
        {
            SetPresentationDetails(state->adapter, queue.familyIndex, presentFenceExtension);
        }
#if ORIGO_DEVELOPMENT_BUILD
        state->faults = MakeFaultPlan(desc.faultTest);
#endif
        vkGetPhysicalDeviceMemoryProperties(gpu.handle, &state->memory);
        VkPhysicalDeviceVulkan13Properties vulkan13{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_PROPERTIES};
        VkPhysicalDeviceProperties2 properties{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
        properties.pNext = &vulkan13;
        vkGetPhysicalDeviceProperties2(gpu.handle, &properties);
        state->maxBufferSize = vulkan13.maxBufferSize;
        VkImageFormatProperties image{};
        const auto colorResult = QueryColorTarget(gpu.handle, image);
        if (colorResult != VK_SUCCESS && colorResult != VK_ERROR_FORMAT_NOT_SUPPORTED)
        {
            return state->Error("vkGetPhysicalDeviceImageFormatProperties", "color target",
                                colorResult);
        }
        if (colorResult == VK_SUCCESS && (image.sampleCounts & VK_SAMPLE_COUNT_1_BIT))
        {
            state->maxColorExtent = {image.maxExtent.width, image.maxExtent.height};
        }
        Device device(std::move(state));

        if (desc.colorReadback)
        {
            auto footprint = device.GetCopyFootprint(*desc.colorReadback);
            if (auto* error = std::get_if<RhiError>(&footprint))
            {
                return AdapterRejection{{error->message}};
            }
            const auto size = std::get<CopyFootprint>(footprint).sizeBytes;
            if (size > device.m_State->maxBufferSize)
            {
                return AdapterRejection{{"requested readback exceeds the maximum buffer size"}};
            }
            VkBufferCreateInfo bufferInfo{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
            bufferInfo.size = size;
            bufferInfo.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
            VkBuffer probe = VK_NULL_HANDLE;
            const auto native = device.m_State->device;
            const auto result = vkCreateBuffer(native, &bufferInfo, nullptr, &probe);
            if (result != VK_SUCCESS)
            {
                return device.m_State->Error("vkCreateBuffer", "readback buffer probe", result);
            }
            VkMemoryRequirements requirements{};
            vkGetBufferMemoryRequirements(native, probe, &requirements);
            vkDestroyBuffer(native, probe, nullptr);
            if (!vulkan::FindMemoryType(device.m_State->memory, requirements.memoryTypeBits,
                                        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT))
            {
                return AdapterRejection{
                    {"transfer destination buffer has no compatible host-visible memory type"}};
            }
        }

        const auto native = device.m_State->device;
        vkGetDeviceQueue(native, queue.familyIndex, 0, &queue.queue);
        if (!queue.queue)
        {
            return RhiError{"vkGetDeviceQueue", gpu.info.name + ": no graphics queue returned", {}};
        }
        const auto result = vulkan::CreateGraphicsTimeline(native, &queue.timeline);
        if (result != VK_SUCCESS)
        {
            queue.timeline = VK_NULL_HANDLE;
            return device.m_State->Error("vkCreateSemaphore", "graphics timeline", result);
        }
        return device;
    }
}
