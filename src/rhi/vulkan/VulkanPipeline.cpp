#include "VulkanBindless.h"
#include "VulkanCommandList.h"
#include "VulkanDevice.h"
#include "VulkanResources.h"
#include "VulkanResults.h"

#include <cstring>

namespace origo::rhi::vulkan
{
    namespace
    {
        struct Module
        {
            explicit Module(VkDevice device) : device(device) {}
            Module(const Module&) = delete;
            ~Module()
            {
                if (module)
                {
                    vkDestroyShaderModule(device, module, nullptr);
                }
            }

            std::optional<RhiError> Create(const PipelineShader& input)
            {
                name = input.entryPoint;
                std::vector<uint32_t> words(input.bytecode.size() / sizeof(uint32_t));
                std::memcpy(words.data(), input.bytecode.data(), input.bytecode.size());
                const VkShaderModuleCreateInfo info{.sType =
                                                        VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                                    .codeSize = input.bytecode.size(),
                                                    .pCode = words.data()};
                VkShaderModule created{};
                const auto result = vkCreateShaderModule(device, &info, nullptr, &created);
                if (result != VK_SUCCESS)
                {
                    return Error("vkCreateShaderModule", name.c_str(), result);
                }
                module = created;
                return {};
            }

            VkPipelineShaderStageCreateInfo Stage(VkShaderStageFlagBits stage) const
            {
                return {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                        .stage = stage,
                        .module = module,
                        .pName = name.c_str()};
            }
            VkDevice device;
            VkShaderModule module{};
            std::string name;
        };

        struct Pipeline final : detail::PipelineBackend
        {
            Pipeline(Device& owner, VkPipelineBindPoint point) : owner(owner), point(point) {}
            ~Pipeline() override
            {
                if (pipeline && !owner.retainNative)
                {
                    vkDestroyPipeline(owner.device, pipeline, nullptr);
                }
            }
            void Bind(detail::CommandStorage& storage) override
            {
                vkCmdBindPipeline(static_cast<GraphicsCommands&>(storage).commands, point,
                                  pipeline);
            }
            Device& owner;
            VkPipelineBindPoint point;
            VkPipeline pipeline{};
            PFN_vkCmdDrawMeshTasksIndirectEXT drawMeshIndirect{};
        };

        VkFormat ColorFormat(TextureFormat format)
        {
            switch (format)
            {
            case TextureFormat::Rgba8Unorm:
                return VK_FORMAT_R8G8B8A8_UNORM;
            case TextureFormat::Bgra8Unorm:
                return VK_FORMAT_B8G8R8A8_UNORM;
            case TextureFormat::Rgba8Srgb:
                return VK_FORMAT_R8G8B8A8_SRGB;
            case TextureFormat::Bgra8Srgb:
                return VK_FORMAT_B8G8R8A8_SRGB;
            case TextureFormat::D32Float:
                break;
            }
            return VK_FORMAT_UNDEFINED;
        }
    }

    void GraphicsCommands::DrawMeshIndirect(detail::PipelineBackend& pipeline,
                                            detail::BufferBackend& buffer,
                                            const DrawMeshIndirectArguments& arguments)
    {
        static_assert(sizeof(VkDrawMeshTasksIndirectCommandEXT) == sizeof(MeshIndirectRecord));
        SetRasterArea(arguments.viewport, arguments.scissor);
        static_cast<Pipeline&>(pipeline).drawMeshIndirect(
            commands, static_cast<Buffer&>(buffer).buffer, arguments.offsetBytes, 1,
            sizeof(MeshIndirectRecord));
    }

    detail::PipelineResult Bindless::CreatePipeline(const ComputePipelineDesc& desc)
    {
        Module module(m_Owner.device);
        if (auto error = module.Create(desc.compute))
        {
            return std::move(*error);
        }
        const VkComputePipelineCreateInfo info{.sType =
                                                   VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
                                               .stage = module.Stage(VK_SHADER_STAGE_COMPUTE_BIT),
                                               .layout = m_Layout};
        auto pipeline = std::make_unique<Pipeline>(m_Owner, VK_PIPELINE_BIND_POINT_COMPUTE);
        const auto result = vkCreateComputePipelines(m_Owner.device, VK_NULL_HANDLE, 1, &info,
                                                     nullptr, &pipeline->pipeline);
        if (result != VK_SUCCESS)
        {
            return Error("vkCreateComputePipelines", module.name.c_str(), result);
        }
        return pipeline;
    }

    detail::PipelineResult Bindless::CreatePipeline(const detail::RasterPipelineDesc& desc)
    {
        const bool mesh = desc.geometry.stage == ShaderStage::Mesh;
        const auto operation = mesh ? "create mesh pipeline" : "create graphics pipeline";
        if (!mesh && !m_Owner.shaderDrawParameters)
        {
            return detail::UsageError(operation, "shaderDrawParameters is not enabled");
        }
        // The pushed UBO and the color output both count in the fragment stage.
        constexpr uint64_t fixedResources = 2;
        if (fixedResources > m_Owner.maxPerStageResources ||
            m_Info.resourceCapacity + fixedResources > m_Owner.maxPerStageUpdateAfterBindResources)
        {
            return detail::UsageError(
                operation, "fragment resources and color attachment exceed per-stage limits");
        }
        const auto format = ColorFormat(desc.colorFormat);
        VkFormatProperties properties{};
        vkGetPhysicalDeviceFormatProperties(m_Owner.gpu, format, &properties);
        if (!(properties.optimalTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT))
        {
            return detail::UsageError(operation, "unsupported color attachment format");
        }
        const bool alpha = desc.colorBlend == ColorBlendMode::Alpha;
        if (alpha &&
            !(properties.optimalTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT))
        {
            return detail::UsageError(operation,
                                      "color attachment format does not support blending");
        }
        if (desc.depthFormat)
        {
            vkGetPhysicalDeviceFormatProperties(m_Owner.gpu, VK_FORMAT_D32_SFLOAT, &properties);
            if (!(properties.optimalTilingFeatures &
                  VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT))
            {
                return detail::UsageError(operation, "D32 depth attachments are unsupported");
            }
        }
        Module geometry(m_Owner.device);
        if (auto error = geometry.Create(desc.geometry))
        {
            return std::move(*error);
        }
        Module fragment(m_Owner.device);
        if (auto error = fragment.Create(desc.fragment))
        {
            return std::move(*error);
        }
        const VkPipelineShaderStageCreateInfo stages[]{
            geometry.Stage(mesh ? VK_SHADER_STAGE_MESH_BIT_EXT : VK_SHADER_STAGE_VERTEX_BIT),
            fragment.Stage(VK_SHADER_STAGE_FRAGMENT_BIT)};
        const VkPipelineRenderingCreateInfo rendering{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
            .colorAttachmentCount = 1,
            .pColorAttachmentFormats = &format,
            .depthAttachmentFormat = desc.depthFormat ? VK_FORMAT_D32_SFLOAT : VK_FORMAT_UNDEFINED};
        const VkPipelineVertexInputStateCreateInfo input{
            VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        const VkPipelineInputAssemblyStateCreateInfo assembly{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
            .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
        const VkPipelineViewportStateCreateInfo viewport{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
            .viewportCount = 1,
            .scissorCount = 1};
        const VkPipelineRasterizationStateCreateInfo raster{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
            .polygonMode = VK_POLYGON_MODE_FILL,
            .cullMode = static_cast<VkCullModeFlags>(
                desc.cullMode == CullMode::Back ? VK_CULL_MODE_BACK_BIT : VK_CULL_MODE_NONE),
            .frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE,
            .lineWidth = 1.0f};
        const VkPipelineMultisampleStateCreateInfo samples{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
            .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT};
        const VkPipelineDepthStencilStateCreateInfo depth{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
            .depthTestEnable = VK_TRUE,
            .depthWriteEnable = VK_TRUE,
            .depthCompareOp = VK_COMPARE_OP_GREATER};
        const VkPipelineColorBlendAttachmentState attachment{
            .blendEnable = alpha ? VK_TRUE : VK_FALSE,
            .srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA,
            .dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
            .colorBlendOp = VK_BLEND_OP_ADD,
            .srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE,
            .dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
            .alphaBlendOp = VK_BLEND_OP_ADD,
            .colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                              VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT};
        const VkPipelineColorBlendStateCreateInfo blend{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
            .attachmentCount = 1,
            .pAttachments = &attachment};
        const VkDynamicState states[]{VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        const VkPipelineDynamicStateCreateInfo dynamic{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
            .dynamicStateCount = 2,
            .pDynamicStates = states};
        const VkGraphicsPipelineCreateInfo info{
            .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
            .pNext = &rendering,
            .stageCount = 2,
            .pStages = stages,
            .pVertexInputState = mesh ? nullptr : &input,
            .pInputAssemblyState = mesh ? nullptr : &assembly,
            .pViewportState = &viewport,
            .pRasterizationState = &raster,
            .pMultisampleState = &samples,
            .pDepthStencilState = desc.depthFormat ? &depth : nullptr,
            .pColorBlendState = &blend,
            .pDynamicState = &dynamic,
            .layout = m_Layout};
        auto pipeline = std::make_unique<Pipeline>(m_Owner, VK_PIPELINE_BIND_POINT_GRAPHICS);
        if (mesh)
        {
            pipeline->drawMeshIndirect = reinterpret_cast<PFN_vkCmdDrawMeshTasksIndirectEXT>(
                vkGetDeviceProcAddr(m_Owner.device, "vkCmdDrawMeshTasksIndirectEXT"));
            if (!pipeline->drawMeshIndirect)
            {
                return RhiError{
                    "vkGetDeviceProcAddr", "vkCmdDrawMeshTasksIndirectEXT unavailable", {}};
            }
        }
        const auto result = vkCreateGraphicsPipelines(m_Owner.device, VK_NULL_HANDLE, 1, &info,
                                                      nullptr, &pipeline->pipeline);
        if (result != VK_SUCCESS)
        {
            return Error("vkCreateGraphicsPipelines", geometry.name.c_str(), result);
        }
        return pipeline;
    }
}
