#include "BindlessRhiProbe.h"
#include "ContractTestSupport.h"
#include "RhiTestAccess.h"
#include "VulkanBindless.h"
#include "VulkanDevice.h"
#include "VulkanResources.h"

#include <origo/core/Require.h>

#include <vk_mem_alloc.h>

namespace
{
    enum class Failure
    {
        None,
        FragmentModule,
        Graphics,
        Compute
    };
    struct ModuleCounts
    {
        unsigned created = 0;
        unsigned destroyed = 0;
    };
    thread_local Failure failure;
    thread_local ModuleCounts modules;
    thread_local std::array<VkPipeline, 2> latestPipelines{};
    thread_local std::array<VkPipeline, 2> observedPipelines{};
    thread_local std::array<unsigned, 2> destructions{};
    thread_local VkImageView observedAttachment = VK_NULL_HANDLE;
    thread_local unsigned attachmentDestructions = 0;
    thread_local bool failDepthView = false;

    template <typename Function> Function Command(VkDevice device, const char* name)
    {
        return reinterpret_cast<Function>(vkGetDeviceProcAddr(device, name));
    }
}

// Forward ordinary calls to device dispatch. The selected failure occurs after earlier modules exist.
extern "C" VKAPI_ATTR VkResult VKAPI_CALL
vkCreateShaderModule(VkDevice device, const VkShaderModuleCreateInfo* info,
                     const VkAllocationCallbacks* allocator, VkShaderModule* module)
{
    if (failure == Failure::FragmentModule && modules.created == 1)
    {
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    const auto result = Command<PFN_vkCreateShaderModule>(device, "vkCreateShaderModule")(
        device, info, allocator, module);
    if (result == VK_SUCCESS)
    {
        ++modules.created;
    }
    return result;
}
extern "C" VKAPI_ATTR void VKAPI_CALL vkDestroyShaderModule(VkDevice device, VkShaderModule module,
                                                            const VkAllocationCallbacks* allocator)
{
    Command<PFN_vkDestroyShaderModule>(device, "vkDestroyShaderModule")(device, module, allocator);
    ++modules.destroyed;
}
extern "C" VKAPI_ATTR VkResult VKAPI_CALL
vkCreateGraphicsPipelines(VkDevice device, VkPipelineCache cache, uint32_t count,
                          const VkGraphicsPipelineCreateInfo* info,
                          const VkAllocationCallbacks* allocator, VkPipeline* pipelines)
{
    if (failure == Failure::Graphics)
    {
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    const auto result = Command<PFN_vkCreateGraphicsPipelines>(device, "vkCreateGraphicsPipelines")(
        device, cache, count, info, allocator, pipelines);
    if (result == VK_SUCCESS && count == 1)
    {
        latestPipelines[0] = pipelines[0];
    }
    return result;
}
extern "C" VKAPI_ATTR VkResult VKAPI_CALL vkCreateComputePipelines(
    VkDevice device, VkPipelineCache cache, uint32_t count, const VkComputePipelineCreateInfo* info,
    const VkAllocationCallbacks* allocator, VkPipeline* pipelines)
{
    if (failure == Failure::Compute)
    {
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    const auto result = Command<PFN_vkCreateComputePipelines>(device, "vkCreateComputePipelines")(
        device, cache, count, info, allocator, pipelines);
    if (result == VK_SUCCESS && count == 1)
    {
        latestPipelines[1] = pipelines[0];
    }
    return result;
}

extern "C" VKAPI_ATTR void VKAPI_CALL vkDestroyPipeline(VkDevice device, VkPipeline pipeline,
                                                        const VkAllocationCallbacks* allocator)
{
    Command<PFN_vkDestroyPipeline>(device, "vkDestroyPipeline")(device, pipeline, allocator);
    for (size_t index = 0; index < observedPipelines.size(); ++index)
    {
        if (observedPipelines[index] && pipeline == observedPipelines[index])
        {
            ++destructions[index];
        }
    }
}

extern "C" VKAPI_ATTR void VKAPI_CALL vkDestroyImageView(VkDevice device, VkImageView view,
                                                         const VkAllocationCallbacks* allocator)
{
    Command<PFN_vkDestroyImageView>(device, "vkDestroyImageView")(device, view, allocator);
    if (observedAttachment && view == observedAttachment)
    {
        ++attachmentDestructions;
    }
}

extern "C" VKAPI_ATTR VkResult VKAPI_CALL vkCreateImageView(VkDevice device,
                                                            const VkImageViewCreateInfo* info,
                                                            const VkAllocationCallbacks* allocator,
                                                            VkImageView* view)
{
    if (failDepthView && info->format == VK_FORMAT_D32_SFLOAT)
    {
        failDepthView = false;
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    return Command<PFN_vkCreateImageView>(device, "vkCreateImageView")(device, info, allocator,
                                                                       view);
}

namespace origo::rhi::test
{
    namespace
    {
        void CheckLayoutLimits()
        {
            constexpr BindlessDesc request{10, 3};
            VkPhysicalDeviceLimits limits{};
            limits.maxPerStageDescriptorUniformBuffers = 1;
            limits.maxDescriptorSetUniformBuffers = 1;
            limits.maxPerStageResources = 1;
            limits.maxBoundDescriptorSets = 2;
            limits.maxPushConstantsSize = kPushSize;
            limits.maxUniformBufferRange = kPassSize;
            limits.maxStorageBufferRange = 4;
            VkPhysicalDeviceVulkan12Properties indexing{};
            indexing.maxPerStageDescriptorUpdateAfterBindUniformBuffers = 1;
            indexing.maxDescriptorSetUpdateAfterBindUniformBuffers = 1;
            indexing.maxPerStageDescriptorUpdateAfterBindSamplers = request.samplerCapacity;
            indexing.maxDescriptorSetUpdateAfterBindSamplers = request.samplerCapacity;
            indexing.maxPerStageDescriptorUpdateAfterBindSampledImages = request.resourceCapacity;
            indexing.maxDescriptorSetUpdateAfterBindSampledImages = request.resourceCapacity;
            indexing.maxPerStageDescriptorUpdateAfterBindStorageBuffers = request.resourceCapacity;
            indexing.maxDescriptorSetUpdateAfterBindStorageBuffers = request.resourceCapacity;
            indexing.maxPerStageUpdateAfterBindResources = request.resourceCapacity + 1;
            indexing.maxUpdateAfterBindDescriptorsInAllPools =
                request.resourceCapacity + request.samplerCapacity;
            std::vector<std::string> reasons;
            vulkan::CheckBindlessLayoutLimits(request, limits, indexing, 1, reasons);
            if (!reasons.empty())
            {
                throw std::runtime_error("exact Vulkan layout budget was rejected");
            }
            --indexing.maxPerStageUpdateAfterBindResources;
            vulkan::CheckBindlessLayoutLimits(request, limits, indexing, 1, reasons);
            if (reasons.size() != 1 ||
                !reasons.front().starts_with("maxPerStageUpdateAfterBindResources"))
            {
                throw std::runtime_error(
                    "Vulkan layout did not count the push UBO in the combined budget");
            }
            reasons.clear();
            ++indexing.maxPerStageUpdateAfterBindResources;
            --indexing.maxUpdateAfterBindDescriptorsInAllPools;
            vulkan::CheckBindlessLayoutLimits(request, limits, indexing, 1, reasons);
            if (reasons.size() != 1 ||
                !reasons.front().starts_with("maxUpdateAfterBindDescriptorsInAllPools"))
            {
                throw std::runtime_error(
                    "Vulkan descriptor pool budget was not checked independently");
            }
        }
    }

    void ArmDepthViewFailure()
    {
        failDepthView = true;
    }

    AllocationTotals NativeAllocationTotals(Device& device)
    {
        const auto& native =
            static_cast<const vulkan::Device&>(detail::RhiTestAccess::GetDeviceBackend(device));
        VmaTotalStatistics statistics{};
        vmaCalculateStatistics(native.allocator, &statistics);
        const auto& total = statistics.total.statistics;
        return {total.allocationCount, total.allocationBytes};
    }

    void ObserveColorAttachmentDestruction(Device& device, TextureHandle target)
    {
        const auto& slot = detail::RhiTestAccess::GetTextureSlot(device, target);
        observedAttachment = static_cast<const vulkan::Image&>(*slot.backend).AttachmentView({});
        attachmentDestructions = 0;
    }

    unsigned NativeColorAttachmentDestructions()
    {
        return attachmentDestructions;
    }

    void ObservePipelineDestruction(Queue&, GraphicsPipelineHandle graphics,
                                    ComputePipelineHandle compute)
    {
        observedPipelines = latestPipelines;
        if (graphics == GraphicsPipelineHandle{})
        {
            observedPipelines[0] = VK_NULL_HANDLE;
        }
        if (compute == ComputePipelineHandle{})
        {
            observedPipelines[1] = VK_NULL_HANDLE;
        }
        destructions = {};
    }

    std::array<unsigned, 2> NativePipelineDestructions()
    {
        return destructions;
    }

    void CheckPipelineRollback(Device& device, const GraphicsPipelineDesc& graphics,
                               const ComputePipelineDesc& compute)
    {
        using tests::Take;
        CheckLayoutLimits();
        auto& native =
            static_cast<vulkan::Device&>(detail::RhiTestAccess::GetDeviceBackend(device));
        core::Require(native.shaderDrawParameters, "logical device lacks shaderDrawParameters");
        const auto capacity = device.GetBindlessInfo()->resourceCapacity;
        const auto originalPerStage = native.maxPerStageResources;
        const auto originalUpdate = native.maxPerStageUpdateAfterBindResources;
        native.maxPerStageResources = 2;
        native.maxPerStageUpdateAfterBindResources = capacity + 2;
        Take(device.CreateGraphicsPipeline(graphics));
        modules = {};
        native.shaderDrawParameters = false;
        auto rejected = Take<RhiError>(device.CreateGraphicsPipeline(graphics));
        core::Require(rejected.kind == RhiErrorKind::InvalidUsage &&
                          rejected.message.find("shaderDrawParameters") != std::string::npos,
                      "missing graphics feature was accepted");
        Take(device.CreateComputePipeline(compute));
        auto target = Take(device.CreateTexture({1, 1}));
        auto& queue = device.GetGraphicsQueue();
        auto list = Take(queue.Begin());
        tests::Check(list.Barrier(target.GetHandle(), {ImageLayout::Undefined,
                                                       ImageLayout::ColorAttachment,
                                                       {},
                                                       {PipelineStage::ColorAttachmentOutput,
                                                        Access::ColorAttachmentWrite}}));
        tests::Check(list.BeginRendering(target.GetHandle(), {}));
        tests::Check(list.EndRendering());
        const auto cleared = Take(queue.Submit(std::move(list)));
        core::Require(Take(queue.Wait(cleared, 5'000'000'000)) == CompletionStatus::Completed,
                      "clear requires shader draw parameters");
        native.shaderDrawParameters = true;
        for (bool ordinary : {true, false})
        {
            native.maxPerStageResources = ordinary ? 1 : 2;
            native.maxPerStageUpdateAfterBindResources = capacity + (ordinary ? 2 : 1);
            core::Require(Take<RhiError>(device.CreateGraphicsPipeline(graphics)).kind ==
                              RhiErrorKind::InvalidUsage,
                          "fragment resource limit was exceeded");
            Take(device.CreateComputePipeline(compute));
        }
        core::Require(modules.created == 3 && modules.destroyed == 3,
                      "a rejected graphics configuration reached shader module creation");
        native.maxPerStageResources = originalPerStage;
        native.maxPerStageUpdateAfterBindResources = originalUpdate;
        for (const auto fault : {Failure::FragmentModule, Failure::Graphics, Failure::Compute})
        {
            modules = {};
            failure = fault;
            auto error = fault == Failure::Compute
                             ? Take<RhiError>(device.CreateComputePipeline(compute))
                             : Take<RhiError>(device.CreateGraphicsPipeline(graphics));
            failure = Failure::None;
            const auto expected = fault == Failure::Graphics ? 2u : 1u;
            core::Require(error.backendCode && error.kind == RhiErrorKind::Backend &&
                              error.operation ==
                                  (fault == Failure::FragmentModule ? "vkCreateShaderModule"
                                   : fault == Failure::Graphics     ? "vkCreateGraphicsPipelines"
                                                                    : "vkCreateComputePipelines"),
                          "wrong native failure");
            core::Require(modules.created == expected && modules.destroyed == expected,
                          "native failure leaked a temporary shader module");
        }
    }
}
