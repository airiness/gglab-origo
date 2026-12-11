#include "BindlessRhiProbe.h"
#include "ContractTestSupport.h"
#include "RhiTestAccess.h"

#include <BindlessProbe/OtherTriangle.h>
#include <BindlessProbe/PipelineStages.h>
#include <origo/core/BinaryFile.h>
#include <origo/core/Require.h>
#include <origo/shader/ShaderContainer.h>

#include <cstring>
#include <iostream>
#include <utility>

namespace origo::rhi::test
{
    namespace
    {
        namespace ids = shader::ids::BindlessProbe::PipelineStages;
        namespace other = shader::ids::BindlessProbe::OtherTriangle;
        static_assert(other::kDefaultFragmentPassSizeBytes == ids::kDefaultFragmentPassSizeBytes &&
                      other::kDefaultFragmentPushSizeBytes == ids::kDefaultFragmentPushSizeBytes);
        using detail::RhiTestAccess;
        using tests::Check;
        using tests::Take;
        struct Pipelines
        {
            OwnedGraphicsPipeline graphics;
            OwnedComputePipeline compute;
        };

        Pipelines LoadPipelines(Device& device, const std::filesystem::path& file, size_t offset)
        {
            auto loaded = core::ReadBinaryFile(file);
            const auto* readError = std::get_if<core::BinaryFileError>(&loaded);
            core::Require(!readError || *readError != core::BinaryFileError::Read,
                          "cannot read pipeline container");
            auto* data = std::get_if<std::vector<std::byte>>(&loaded);
            core::Require(data && !data->empty(), "cannot open " + file.string());
            auto storage = std::move(*data);
            storage.insert(storage.begin(), offset, std::byte{});
            const auto bytes = std::span(storage).subspan(offset);
            const auto opened = shader::ShaderContainer::Open(bytes);
            if (const auto* error = std::get_if<shader::ContainerError>(&opened))
            {
                throw std::runtime_error(file.string() + ": " +
                                         std::string(shader::DescribeContainerError(*error)));
            }
            const auto& container = std::get<shader::ShaderContainer>(opened);
            const auto strategy = device.GetBindlessInfo()->strategy;
            const bool vulkan = strategy == BindlessStrategy::VulkanMutableV1;
            const shader::ShaderIdentity expected{ids::kProgramId, ids::kLayoutSignature};
            const shader::ShaderKey key{vulkan ? shader::TargetProfile::VulkanSpirv16
                                               : shader::TargetProfile::D3d12Sm66,
                                        vulkan ? shader::BindingStrategy::VulkanMutableV1
                                               : shader::BindingStrategy::D3d12DirectV1,
                                        ids::kDefaultVariantId, shader::ShaderStage::Vertex};
            auto wrong = key;
            wrong.stage = shader::ShaderStage::Fragment;
            wrong.variantId = other::kDefaultVariantId;
            core::Require(std::get<shader::ContainerError>(container.FindEntry(expected, wrong)) ==
                              shader::ContainerError::EntryNotFound,
                          "accepted a different program's variant");
            core::Require(std::get<shader::ContainerError>(container.FindEntry(
                              {other::kProgramId, other::kLayoutSignature}, wrong)) ==
                              shader::ContainerError::ProgramMismatch,
                          "accepted a different program with the same expected layout");
            const auto entry = [&](shader::ShaderStage stage)
            {
                auto query = key;
                query.stage = stage;
                auto found = container.FindEntry(expected, query);
                if (auto* error = std::get_if<shader::ContainerError>(&found))
                {
                    throw std::runtime_error("PipelineStages default stage " +
                                             std::to_string(static_cast<unsigned>(stage)) + ": " +
                                             std::string(shader::DescribeContainerError(*error)));
                }
                auto result = std::get<shader::ShaderEntry>(found);
                core::Require(reinterpret_cast<uintptr_t>(result.bytecode.data()) %
                                      alignof(uint32_t) ==
                                  offset,
                              "unexpected shader view alignment");
                return result;
            };
            const auto stage = [&](const shader::ShaderEntry& input, ShaderStage shaderStage,
                                   uint32_t pass, uint32_t push)
            {
                return PipelineShader{shaderStage,
                                      vulkan ? ShaderProfile::VulkanSpirv16
                                             : ShaderProfile::D3d12Sm66,
                                      strategy,
                                      input.entryPoint,
                                      input.bytecode,
                                      pass,
                                      push};
            };
            const GraphicsPipelineDesc graphics{
                stage(entry(shader::ShaderStage::Vertex), ShaderStage::Vertex,
                      ids::kDefaultVertexPassSizeBytes, ids::kDefaultVertexPushSizeBytes),
                stage(entry(shader::ShaderStage::Fragment), ShaderStage::Fragment,
                      ids::kDefaultFragmentPassSizeBytes, ids::kDefaultFragmentPushSizeBytes)};
            const auto cs = entry(shader::ShaderStage::Compute);
            const ComputePipelineDesc compute{stage(cs, ShaderStage::Compute,
                                                    ids::kDefaultComputePassSizeBytes,
                                                    ids::kDefaultComputePushSizeBytes),
                                              cs.threadGroupSize};
            if (!offset)
            {
                auto& queue = device.GetGraphicsQueue();
                const auto before = RhiTestAccess::PipelineCount<ComputePipelineHandle>(queue);
                CheckPipelineRollback(device, graphics, compute);
                core::Require(RhiTestAccess::PipelineCount<GraphicsPipelineHandle>(queue) == 0 &&
                                  RhiTestAccess::PipelineCount<ComputePipelineHandle>(queue) ==
                                      before,
                              "failed creation published a native pipeline");
            }
            Pipelines result{Take(device.CreateGraphicsPipeline(graphics)),
                             Take(device.CreateComputePipeline(compute))};
            std::ranges::fill(storage, std::byte{0xcd});
            return result;
        }
    }

    void CheckPipelineCreation(Device& device, const std::filesystem::path& artifact)
    {
        constexpr AccessScope write{PipelineStage::ComputeShader, Access::ShaderReadWrite};
        constexpr AccessScope copy{PipelineStage::Copy, Access::CopyRead};
        constexpr AccessScope copied{PipelineStage::Copy, Access::CopyWrite};
        constexpr AccessScope host{PipelineStage::Host, Access::HostRead};
        constexpr AccessScope color{PipelineStage::ColorAttachmentOutput,
                                    Access::ColorAttachmentWrite};
        auto& queue = device.GetGraphicsQueue();
        const auto existingCompute = RhiTestAccess::PipelineCount<ComputePipelineHandle>(queue);
        constexpr uint32_t kExtent = 4;
        const TextureDesc desc{kExtent, kExtent};
        constexpr DrawArguments draw{.firstVertex = 3,
                                     .vertexCount = 3,
                                     .firstInstance = 5,
                                     .viewport = {0, 0, kExtent, kExtent},
                                     .scissor = {0, 0, kExtent, kExtent}};
        auto texture = Take(device.CreateTexture(desc));
        auto footprint = Take(device.GetCopyFootprint(desc));
        auto imageReadback = Take(device.CreateReadbackBuffer(footprint.sizeBytes));
        auto output = Take(device.CreateBuffer(
            {4, MemoryUsage::GpuOnly, BufferUsage::ShaderReadWrite | BufferUsage::CopySource}));
        auto uav = Take(device.CreateStructuredBufferUav(output.GetHandle(), {0, 4}, 4));
        core::Require(Take(device.GetBindlessIndex(uav.GetHandle())).GetValue() == 1,
                      "expected the first writable slot");
        auto readback = Take(device.CreateReadbackBuffer(kOutputSize));
        const std::array<DescriptorReference, 1> reachable{uav.GetHandle()};
        for (size_t offset : {0u, 1u})
        {
            auto pipelines = LoadPipelines(device, artifact, offset);
            const auto graphics = pipelines.graphics.GetHandle();
            const auto compute = pipelines.compute.GetHandle();
            ObservePipelineDestruction(queue, graphics, compute);
            auto gate = BlockQueue(device, readback.GetHandle());
            auto list = Take(queue.Begin());
            if (offset)
            {
                Check(list.Barrier(output.GetHandle(), copy, write));
            }
            Check(list.Dispatch(compute, {.descriptors = reachable}, {1, 1, 1}));
            Check(list.Barrier(output.GetHandle(), write, copy));
            const auto number = Take(
                list.CopyBufferToReadback(output.GetHandle(), readback.GetHandle(), {0, 0, 4}));
            Check(list.Barrier(readback.GetHandle(), copied, host));
            Check(
                list.Barrier(texture.GetHandle(),
                             {offset ? ImageLayout::CopySource : ImageLayout::Undefined,
                              ImageLayout::ColorAttachment, offset ? copy : AccessScope{}, color}));
            Check(list.BeginRendering(texture.GetHandle(), {0, 0, 0, 1}));
            Check(list.Draw(graphics, {}, draw));
            Check(list.EndRendering());
            Check(list.Barrier(texture.GetHandle(), {ImageLayout::ColorAttachment,
                                                     ImageLayout::CopySource, color, copy}));
            const auto image = Take(list.CopyTextureToBuffer(
                texture.GetHandle(), imageReadback.GetHandle(), {0, footprint.rowPitchBytes}));
            Check(list.Barrier(imageReadback.GetHandle(), copied, host));
            const auto submitted = Take(queue.Submit(std::move(list)));
            core::Require(Take(queue.Query(submitted)) == CompletionStatus::Pending,
                          "expected gated submission");
            pipelines.graphics.Reset();
            pipelines.compute.Reset();
            auto next = Take(queue.Begin());
            const auto rejected = next.Dispatch(compute, {.descriptors = reachable}, {1, 1, 1});
            core::Require(rejected && rejected->kind == RhiErrorKind::InvalidUsage,
                          "retired compute handle accepted new work");
            Check(next.Barrier(texture.GetHandle(), {ImageLayout::CopySource,
                                                     ImageLayout::ColorAttachment, copy, color}));
            Check(next.BeginRendering(texture.GetHandle(), {0, 0, 0, 1}));
            const auto rejectedDraw = next.Draw(graphics, {}, draw);
            core::Require(rejectedDraw && rejectedDraw->kind == RhiErrorKind::InvalidUsage,
                          "retired graphics handle accepted new work");
            Check(next.EndRendering());
            Take(queue.Cancel(std::move(next)));
            core::Require(RhiTestAccess::PipelineCount<GraphicsPipelineHandle>(queue) == 1 &&
                              RhiTestAccess::PipelineCount<ComputePipelineHandle>(queue) ==
                                  existingCompute + 1,
                          "in-flight pipeline was released");
            core::Require(NativePipelineDestructions() == std::array{0u, 0u},
                          "destroyed a pending native pipeline");
            gate->Release();
            core::Require(Take(queue.Wait(submitted, 5'000'000'000)) == CompletionStatus::Completed,
                          "pipeline submission timed out");
            core::Require(RhiTestAccess::PipelineCount<GraphicsPipelineHandle>(queue) == 0 &&
                              RhiTestAccess::PipelineCount<ComputePipelineHandle>(queue) ==
                                  existingCompute,
                          "completed retired pipeline remained");
            core::Require(NativePipelineDestructions() == std::array{1u, 1u},
                          "expected one native destruction per pipeline");
            const auto data = Take(device.MapReadback(readback.GetHandle(), number));
            uint32_t value;
            std::memcpy(&value, data.GetBytes().data(), sizeof(value));
            core::Require(value == 0x12345678, "unexpected pipeline dispatch output");
            const auto pixels = Take(device.MapReadback(imageReadback.GetHandle(), image));
            const std::array green{std::byte{0}, std::byte{255}, std::byte{0}, std::byte{255}};
            core::Require(std::ranges::equal(
                              pixels.GetBytes().subspan(footprint.rowPitchBytes + 4, 4), green),
                          "unexpected pipeline draw pixel");
            std::cout << "Pipeline container offset " << offset
                      << ": public Draw green pixel with nonzero first, compute 0x12345678, both "
                         "retired after completion\n";
        }
    }
}
