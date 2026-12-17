#include "BindlessRhiProbe.h"
#include "DrawProbeSupport.h"
#include "RhiTestAccess.h"

#include <BindlessProbe/OtherTriangle.h>
#include <BindlessProbe/PipelineStages.h>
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
        using drawprobe::DescribeStage;
        using tests::Check;
        using tests::Take;

        struct Pipelines
        {
            OwnedGraphicsPipeline graphics;
            OwnedComputePipeline compute;
        };

        Pipelines LoadPipelines(Device& device, std::span<const std::byte> stages, size_t offset,
                                bool checkCreation)
        {
            // Only this disposable copy backs the bytecode views passed to the device.
            std::vector<std::byte> storage(offset);
            storage.insert(storage.end(), stages.begin(), stages.end());
            const auto container = drawprobe::TakeShader(
                shader::ShaderContainer::Open(std::span(storage).subspan(offset)));
            const auto strategy = device.GetBindlessInfo()->strategy;
            const shader::ShaderIdentity expected{ids::kProgramId, ids::kLayoutSignature};
            const auto entry = [&](shader::ShaderStage stage)
            {
                const auto result = drawprobe::FindStage(container, expected,
                                                         ids::kDefaultVariantId, stage, strategy);
                core::Require(reinterpret_cast<uintptr_t>(result.bytecode.data()) %
                                      alignof(uint32_t) ==
                                  offset,
                              "unexpected shader view alignment");
                return result;
            };
            const auto fragment = entry(shader::ShaderStage::Fragment);
            const GraphicsPipelineDesc graphics{
                DescribeStage(entry(shader::ShaderStage::Vertex), ShaderStage::Vertex, strategy,
                              ids::kDefaultVertexPassSizeBytes, ids::kDefaultVertexPushSizeBytes),
                DescribeStage(fragment, ShaderStage::Fragment, strategy,
                              ids::kDefaultFragmentPassSizeBytes,
                              ids::kDefaultFragmentPushSizeBytes)};
            const auto cs = entry(shader::ShaderStage::Compute);
            const ComputePipelineDesc compute{DescribeStage(cs, ShaderStage::Compute, strategy,
                                                            ids::kDefaultComputePassSizeBytes,
                                                            ids::kDefaultComputePushSizeBytes),
                                              cs.threadGroupSize};
            if (!offset)
            {
                auto& queue = device.GetGraphicsQueue();
                const auto before = RhiTestAccess::PipelineCount<ComputePipelineHandle>(queue);
                CheckPipelineLimits(device, graphics, compute);
                if (checkCreation)
                {
                    auto wrong = fragment.key;
                    wrong.variantId = other::kDefaultVariantId;
                    core::Require(std::get<shader::ContainerError>(container.FindEntry(
                                      expected, wrong)) == shader::ContainerError::EntryNotFound,
                                  "accepted a different program's variant");
                    core::Require(std::get<shader::ContainerError>(container.FindEntry(
                                      {other::kProgramId, other::kLayoutSignature}, wrong)) ==
                                      shader::ContainerError::ProgramMismatch,
                                  "accepted a different program with the same expected layout");
                    CheckPipelineRollback(device, graphics, compute);
                }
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

    void CheckDevicePipelines(Device& device, std::span<const std::byte> stages)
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
        const auto footprint = Take(device.GetCopyFootprint(desc));
        const drawprobe::OffscreenResult target(device, desc, footprint);
        const auto texture = target.texture.GetHandle();
        auto output = Take(device.CreateBuffer(
            {4, MemoryUsage::GpuOnly, BufferUsage::ShaderReadWrite | BufferUsage::CopySource}));
        auto uav = Take(device.CreateStructuredBufferUav(output.GetHandle(), {0, 4}, 4));
        core::Require(Take(device.GetBindlessIndex(uav.GetHandle())).GetValue() == 1,
                      "expected the first writable slot");
        auto readback = Take(device.CreateReadbackBuffer(kOutputSize));
        const std::array<DescriptorReference, 1> reachable{uav.GetHandle()};
        // Both capacities exercise actual Draw/Dispatch. Creation faults and alignment only need
        // the small heap, which also runs on adapters unable to allocate the default heap.
        const bool checkCreation =
            device.GetBindlessInfo()->resourceCapacity == kSmallCapacity.resources;
        for (size_t offset = 0; offset < (checkCreation ? 2u : 1u); ++offset)
        {
            auto pipelines = LoadPipelines(device, stages, offset, checkCreation);
            const auto graphics = pipelines.graphics.GetHandle();
            const auto compute = pipelines.compute.GetHandle();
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
            Check(list.Barrier(texture, {offset ? ImageLayout::CopySource : ImageLayout::Undefined,
                                         ImageLayout::ColorAttachment,
                                         offset ? copy : AccessScope{}, color}));
            Check(list.BeginRendering(texture, {0, 0, 0, 1}));
            Check(list.Draw(graphics, {}, draw));
            Check(list.EndRendering());
            const auto image = target.Copy(list, {0, footprint.rowPitchBytes});
            std::unique_ptr<GatedReadback> gate;
            if (checkCreation)
            {
                ObservePipelineDestruction(queue, graphics, compute);
                gate = BlockQueue(device, readback.GetHandle());
            }
            const auto submitted = Take(queue.Submit(std::move(list)));
            if (gate)
            {
                core::Require(Take(queue.Query(submitted)) == CompletionStatus::Pending,
                              "expected gated submission");
                pipelines.graphics.Reset();
                pipelines.compute.Reset();
                auto next = Take(queue.Begin());
                const auto rejected = next.Dispatch(compute, {.descriptors = reachable}, {1, 1, 1});
                core::Require(rejected && rejected->kind == RhiErrorKind::InvalidUsage,
                              "retired compute handle accepted new work");
                Check(next.Barrier(
                    texture, {ImageLayout::CopySource, ImageLayout::ColorAttachment, copy, color}));
                Check(next.BeginRendering(texture, {0, 0, 0, 1}));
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
            }
            core::Require(Take(queue.Wait(submitted, 5'000'000'000)) == CompletionStatus::Completed,
                          "pipeline submission timed out");
            if (gate)
            {
                core::Require(RhiTestAccess::PipelineCount<GraphicsPipelineHandle>(queue) == 0 &&
                                  RhiTestAccess::PipelineCount<ComputePipelineHandle>(queue) ==
                                      existingCompute,
                              "completed retired pipeline remained");
                core::Require(NativePipelineDestructions() == std::array{1u, 1u},
                              "expected one native destruction per pipeline");
            }
            const auto data = Take(device.MapReadback(readback.GetHandle(), number));
            uint32_t value;
            std::memcpy(&value, data.GetBytes().data(), sizeof(value));
            core::Require(value == 0x12345678, "unexpected pipeline dispatch output");
            const auto pixels = Take(device.MapReadback(target.readback.GetHandle(), image));
            drawprobe::CheckPixel(pixels, "Pipeline draw", 1, 1, {0, 255, 0, 255});
            std::cout << "Pipeline container offset " << offset
                      << ": public Draw green pixel with nonzero first, compute 0x12345678"
                      << (gate ? ", both retired after completion" : "") << '\n';
        }
    }
}
