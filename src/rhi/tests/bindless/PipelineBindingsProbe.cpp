#include "BindlessRhiProbe.h"
#include "BindlessProbeShared.h"
#include "ContractTestSupport.h"
#include "RhiTestAccess.h"

#include <BindlessProbe/PipelineBindings.h>
#include <origo/core/Require.h>
#include <origo/shader/ShaderContainer.h>

#include <cstring>
#include <iostream>

namespace origo::rhi::test
{
    namespace
    {
        using tests::Check;
        using tests::Take;
        namespace ids = shader::ids::BindlessProbe::PipelineBindings;
        static_assert(ids::kDefaultFragmentPassSizeBytes == sizeof(BindlessProbeAbi::PassData) &&
                      ids::kDefaultComputePassSizeBytes == sizeof(BindlessProbeAbi::PassData) &&
                      ids::kDefaultFragmentPushSizeBytes == sizeof(BindlessProbeAbi::PushData) &&
                      ids::kDefaultComputePushSizeBytes == sizeof(BindlessProbeAbi::PushData));

        constexpr uint64_t kWordBytes = sizeof(uint32_t);
        const TextureDesc kColorTarget{8, 8};
        constexpr AccessScope kShaderWrite{PipelineStage::ComputeShader, Access::ShaderReadWrite};
        constexpr AccessScope kColorWrite{PipelineStage::ColorAttachmentOutput,
                                          Access::ColorAttachmentWrite};
        constexpr AccessScope kCopyRead{PipelineStage::Copy, Access::CopyRead};
        constexpr AccessScope kCopyWrite{PipelineStage::Copy, Access::CopyWrite};
        constexpr AccessScope kHostRead{PipelineStage::Host, Access::HostRead};

        template <typename T> T TakeShader(std::variant<T, shader::ContainerError> result)
        {
            if (const auto* error = std::get_if<shader::ContainerError>(&result))
            {
                throw std::runtime_error(std::string(shader::DescribeContainerError(*error)));
            }
            return std::get<T>(std::move(result));
        }

        struct Markers
        {
            uint8_t pass;
            uint8_t push;
            uint8_t srv;
        };

        struct Input
        {
            Input(Device& device, Markers markers)
                : constants(Take(device.CreateBuffer(
                      {kPassSize, MemoryUsage::Dynamic, BufferUsage::ConstantBuffer}))),
                  values(Take(device.CreateBuffer(
                      {kWordBytes, MemoryUsage::Dynamic, BufferUsage::ShaderRead}))),
                  srv(Take(device.CreateStructuredBufferSrv(values.GetHandle(), {0, kWordBytes},
                                                            kWordBytes))),
                  markers(markers)
            {
                const BindlessProbeAbi::PassData pass{
                    Take(device.GetBindlessIndex(srv.GetHandle())).GetValue(), 0, markers.pass, 0};
                Check(device.WriteBuffer(constants.GetHandle(), 0,
                                         std::as_bytes(std::span{&pass, 1})));
                const uint32_t value = markers.srv;
                Check(
                    device.WriteBuffer(values.GetHandle(), 0, std::as_bytes(std::span{&value, 1})));
            }

            BindingArguments Bindings(const BindlessProbeAbi::PushData& push,
                                      std::span<const DescriptorReference> descriptors) const
            {
                return {PassConstants{constants.GetHandle(), 0, kPassSize},
                        std::as_bytes(std::span{&push, 1}), descriptors};
            }

            void Print(std::string_view label) const
            {
                std::cout << label << " read back (" << unsigned(markers.pass) << ','
                          << unsigned(markers.push) << ',' << unsigned(markers.srv) << ")\n";
            }

            OwnedBuffer constants;
            OwnedBuffer values;
            OwnedDescriptor<DescriptorKind::StructuredBufferSrv> srv;
            Markers markers;
        };

        struct DispatchWork
        {
            DispatchWork(Device& device, Markers markers)
                : input(device, markers),
                  output(Take(device.CreateBuffer(
                      {kWordBytes, MemoryUsage::GpuOnly,
                       BufferUsage::ShaderReadWrite | BufferUsage::CopySource}))),
                  uav(Take(device.CreateStructuredBufferUav(output.GetHandle(), {0, kWordBytes},
                                                            kWordBytes))),
                  readback(Take(device.CreateReadbackBuffer(kWordBytes))),
                  outputIndex(Take(device.GetBindlessIndex(uav.GetHandle())).GetValue())
            {
            }

            ReadbackRecord Record(CommandList& list, ComputePipelineHandle pipeline) const
            {
                const BindlessProbeAbi::PushData push{0, outputIndex, input.markers.push, 0};
                const std::array<DescriptorReference, 2> descriptors{input.srv.GetHandle(),
                                                                     uav.GetHandle()};
                Check(list.Dispatch(pipeline, input.Bindings(push, descriptors), {1, 1, 1}));
                Check(list.Barrier(output.GetHandle(), kShaderWrite, kCopyRead));
                const auto copied = Take(list.CopyBufferToReadback(
                    output.GetHandle(), readback.GetHandle(), {0, 0, kWordBytes}));
                Check(list.Barrier(readback.GetHandle(), kCopyWrite, kHostRead));
                return copied;
            }

            void Verify(Device& device, ReadbackRecord copied, std::string_view label) const
            {
                const auto mapped = Take(device.MapReadback(readback.GetHandle(), copied));
                uint32_t actual{};
                std::memcpy(&actual, mapped.GetBytes().data(), sizeof(actual));
                const auto [pass, push, srv] = input.markers;
                const auto expected =
                    uint32_t{pass} | (uint32_t{push} << 8) | (uint32_t{srv} << 16);
                core::Require(actual == expected, std::format("{} expected 0x{:06x}, got 0x{:06x}",
                                                              label, expected, actual));
                input.Print(label);
            }

            Input input;
            OwnedBuffer output;
            OwnedDescriptor<DescriptorKind::StructuredBufferUav> uav;
            OwnedBuffer readback;
            uint32_t outputIndex;
        };

        struct DrawWork
        {
            DrawWork(Device& device, Markers markers)
                : input(device, markers), target(Take(device.CreateTexture(kColorTarget))),
                  footprint(Take(device.GetCopyFootprint(kColorTarget))),
                  readback(Take(device.CreateReadbackBuffer(footprint.sizeBytes)))
            {
            }

            ReadbackRecord Record(CommandList& list, GraphicsPipelineHandle pipeline) const
            {
                const DrawArguments arguments{
                    .vertexCount = 3,
                    .viewport = {0, 0, static_cast<float>(kColorTarget.width),
                                 static_cast<float>(kColorTarget.height)},
                    .scissor = {0, 0, kColorTarget.width, kColorTarget.height}};
                const auto image = target.GetHandle();
                Check(list.Barrier(
                    image,
                    {ImageLayout::Undefined, ImageLayout::ColorAttachment, {}, kColorWrite}));
                Check(list.BeginRendering(image, {0, 0, 0, 1}));
                const BindlessProbeAbi::PushData push{0, 0, input.markers.push, 0};
                const std::array<DescriptorReference, 1> descriptors{input.srv.GetHandle()};
                Check(list.Draw(pipeline, input.Bindings(push, descriptors), arguments));
                Check(list.EndRendering());
                Check(list.Barrier(image, {ImageLayout::ColorAttachment, ImageLayout::CopySource,
                                           kColorWrite, kCopyRead}));
                const auto copied = Take(list.CopyTextureToBuffer(image, readback.GetHandle(),
                                                                  {0, footprint.rowPitchBytes}));
                Check(list.Barrier(readback.GetHandle(), kCopyWrite, kHostRead));
                return copied;
            }

            void Verify(Device& device, ReadbackRecord copied, std::string_view label) const
            {
                const auto mapped = Take(device.MapReadback(readback.GetHandle(), copied));
                const auto [pass, push, srv] = input.markers;
                const std::array<uint8_t, 4> rgba{pass, push, srv, 255};
                const auto expected = std::as_bytes(std::span{rgba});
                for (uint32_t y = 0; y < kColorTarget.height; ++y)
                {
                    for (uint32_t x = 0; x < kColorTarget.width; ++x)
                    {
                        const size_t offset =
                            size_t{y} * footprint.rowPitchBytes + x * expected.size();
                        core::Require(
                            std::ranges::equal(mapped.GetBytes().subspan(offset, expected.size()),
                                               expected),
                            std::format("{} pixel ({},{}) differs from ({},{},{},255)", label, x, y,
                                        pass, push, srv));
                    }
                }
                input.Print(label);
            }

            Input input;
            OwnedTexture target;
            CopyFootprint footprint;
            OwnedBuffer readback;
        };

        void SubmitAndWait(Queue& queue, CommandList&& list, std::string_view sequence)
        {
            const auto point = Take(queue.Submit(std::move(list)));
            core::Require(Take(queue.Wait(point, detail::kGraphicsWaitTimeoutNs)) ==
                              CompletionStatus::Completed,
                          std::format("{} timed out", sequence));
            std::cout << sequence << " completed at graphics timeline " << point.GetValue() << '\n';
        }
    }

    void CheckPipelineBindings(Device& device, std::span<const std::byte> bytes)
    {
        const auto container = TakeShader(shader::ShaderContainer::Open(bytes));
        const auto strategy = device.GetBindlessInfo()->strategy;
        const bool vulkan = strategy == BindlessStrategy::VulkanMutableV1;
        const auto find = [&](shader::ShaderStage stage)
        {
            return TakeShader(container.FindEntry(
                {ids::kProgramId, ids::kLayoutSignature},
                {vulkan ? shader::TargetProfile::VulkanSpirv16 : shader::TargetProfile::D3d12Sm66,
                 vulkan ? shader::BindingStrategy::VulkanMutableV1
                        : shader::BindingStrategy::D3d12DirectV1,
                 ids::kDefaultVariantId, stage}));
        };
        const auto stage =
            [&](const shader::ShaderEntry& entry, ShaderStage kind, uint32_t pass, uint32_t push)
        {
            return PipelineShader{kind,
                                  vulkan ? ShaderProfile::VulkanSpirv16 : ShaderProfile::D3d12Sm66,
                                  strategy,
                                  entry.entryPoint,
                                  entry.bytecode,
                                  pass,
                                  push};
        };
        const auto cs = find(shader::ShaderStage::Compute);
        const auto compute = Take(device.CreateComputePipeline(
            {stage(cs, ShaderStage::Compute, ids::kDefaultComputePassSizeBytes,
                   ids::kDefaultComputePushSizeBytes),
             cs.threadGroupSize}));
        const auto graphics = Take(device.CreateGraphicsPipeline(
            {stage(find(shader::ShaderStage::Vertex), ShaderStage::Vertex,
                   ids::kDefaultVertexPassSizeBytes, ids::kDefaultVertexPushSizeBytes),
             stage(find(shader::ShaderStage::Fragment), ShaderStage::Fragment,
                   ids::kDefaultFragmentPassSizeBytes, ids::kDefaultFragmentPushSizeBytes)}));

        auto& queue = device.GetGraphicsQueue();
        const DispatchWork a(device, {17, 33, 65});
        const DrawWork draw(device, {81, 97, 113});
        const DispatchWork b(device, {129, 145, 161});
        const DrawWork drawC(device, {23, 39, 71});
        const DispatchWork c(device, {87, 103, 119});
        const DrawWork drawD(device, {135, 151, 167});

        auto first = Take(queue.Begin());
        const auto* storage = &detail::RhiTestAccess::GetCommands(queue);
        const auto resultA = a.Record(first, compute.GetHandle());
        const auto pixels = draw.Record(first, graphics.GetHandle());
        const auto resultB = b.Record(first, compute.GetHandle());
        SubmitAndWait(queue, std::move(first), "Dispatch A -> Draw -> Dispatch B");
        a.Verify(device, resultA, "Dispatch A");
        draw.Verify(device, pixels, "Draw");
        b.Verify(device, resultB, "Dispatch B");

        auto second = Take(queue.Begin());
        core::Require(&detail::RhiTestAccess::GetCommands(queue) == storage,
                      "Second list did not reuse the completed command storage");
        const auto pixelsC = drawC.Record(second, graphics.GetHandle());
        const auto resultC = c.Record(second, compute.GetHandle());
        const auto pixelsD = drawD.Record(second, graphics.GetHandle());
        SubmitAndWait(queue, std::move(second),
                      "Reset same storage: Draw C -> Dispatch C -> Draw D");
        drawC.Verify(device, pixelsC, "Draw C");
        c.Verify(device, resultC, "Dispatch C");
        drawD.Verify(device, pixelsD, "Draw D");
    }
}
