#include "BindlessRhiProbe.h"
#include "ContractTestSupport.h"
#include "RhiTestAccess.h"

#include <BindlessProbe/DrawSystemValues.h>
#include <BindlessProbe/DrawVertexCounts.h>
#include <origo/core/Require.h>
#include <origo/shader/ShaderContainer.h>

#include <iostream>

namespace origo::rhi::test
{
    namespace
    {
        using detail::RhiTestAccess;
        using tests::Check;
        using tests::Take;
        namespace counts = shader::ids::BindlessProbe::DrawVertexCounts;
        namespace systemValues = shader::ids::BindlessProbe::DrawSystemValues;

        struct StageBindings
        {
            uint32_t passSize;
            uint32_t pushSize;
        };

        struct DrawProgram
        {
            shader::ShaderIdentity identity;
            uint64_t variantId;
            StageBindings vertex;
            StageBindings fragment;
        };

        constexpr DrawProgram kVertexCountProgram{
            {counts::kProgramId, counts::kLayoutSignature},
            counts::kDefaultVariantId,
            {counts::kDefaultVertexPassSizeBytes, counts::kDefaultVertexPushSizeBytes},
            {counts::kDefaultFragmentPassSizeBytes, counts::kDefaultFragmentPushSizeBytes}};
        constexpr DrawProgram kSystemValueProgram{
            {systemValues::kProgramId, systemValues::kLayoutSignature},
            systemValues::kDefaultVariantId,
            {systemValues::kDefaultVertexPassSizeBytes, systemValues::kDefaultVertexPushSizeBytes},
            {systemValues::kDefaultFragmentPassSizeBytes,
             systemValues::kDefaultFragmentPushSizeBytes}};

        constexpr uint32_t kExtent = 16;
        constexpr uint32_t kVertexCounts = 5;
        constexpr uint32_t kVerticesPerTriangle = 3;
        const TextureDesc kTarget{kExtent, kExtent};
        constexpr std::array<uint8_t, 4> kBackground{0, 0, 0, 255};
        constexpr std::array<uint8_t, 4> kTriangle{0, 255, 0, 255};
        constexpr AccessScope kColorWrite{PipelineStage::ColorAttachmentOutput,
                                          Access::ColorAttachmentWrite};
        constexpr AccessScope kDepthReadWrite{PipelineStage::DepthTests,
                                              Access::DepthAttachmentReadWrite};
        constexpr AccessScope kCopyRead{PipelineStage::Copy, Access::CopyRead};
        constexpr AccessScope kCopyWrite{PipelineStage::Copy, Access::CopyWrite};
        constexpr AccessScope kHostRead{PipelineStage::Host, Access::HostRead};

        DrawArguments TriangleDraw(uint32_t vertexCount)
        {
            return {.vertexCount = vertexCount,
                    .viewport = {0, 0, kExtent, kExtent},
                    .scissor = {0, 0, kExtent, kExtent}};
        }

        GraphicsPipelineDesc LoadPipelineDesc(Device& device, std::span<const std::byte> bytes,
                                              const DrawProgram& program)
        {
            const auto opened = shader::ShaderContainer::Open(bytes);
            if (const auto* error = std::get_if<shader::ContainerError>(&opened))
            {
                throw std::runtime_error(std::string(shader::DescribeContainerError(*error)));
            }
            const auto& container = std::get<shader::ShaderContainer>(opened);
            const auto strategy = device.GetBindlessInfo()->strategy;
            const bool vulkan = strategy == BindlessStrategy::VulkanMutableV1;
            const auto entry = [&](shader::ShaderStage stage)
            {
                const auto found = container.FindEntry(
                    program.identity, {vulkan ? shader::TargetProfile::VulkanSpirv16
                                              : shader::TargetProfile::D3d12Sm66,
                                       vulkan ? shader::BindingStrategy::VulkanMutableV1
                                              : shader::BindingStrategy::D3d12DirectV1,
                                       program.variantId, stage});
                if (const auto* error = std::get_if<shader::ContainerError>(&found))
                {
                    throw std::runtime_error(std::string(shader::DescribeContainerError(*error)));
                }
                return std::get<shader::ShaderEntry>(found);
            };
            const auto stage =
                [&](const shader::ShaderEntry& input, ShaderStage kind, StageBindings bindings)
            {
                return PipelineShader{kind,
                                      vulkan ? ShaderProfile::VulkanSpirv16
                                             : ShaderProfile::D3d12Sm66,
                                      strategy,
                                      input.entryPoint,
                                      input.bytecode,
                                      bindings.passSize,
                                      bindings.pushSize};
            };
            const auto vs = entry(shader::ShaderStage::Vertex);
            const auto fs = entry(shader::ShaderStage::Fragment);
            return {stage(vs, ShaderStage::Vertex, program.vertex),
                    stage(fs, ShaderStage::Fragment, program.fragment)};
        }

        OwnedGraphicsPipeline LoadPipeline(Device& device, std::span<const std::byte> bytes,
                                           const DrawProgram& program)
        {
            return Take(device.CreateGraphicsPipeline(LoadPipelineDesc(device, bytes, program)));
        }

        bool InsideTriangle(uint32_t x, uint32_t y)
        {
            // Match the shader's right triangle in target coordinates. Its diagonal goes
            // through no pixel center because the horizontal leg is odd and the vertical leg even.
            constexpr uint32_t kOrigin = 2;
            constexpr uint32_t kWidth = 9;
            constexpr uint32_t kHeight = 8;
            if (x < kOrigin || y < kOrigin)
            {
                return false;
            }
            const auto dx = 2 * (x - kOrigin) + 1;
            const auto dy = 2 * (y - kOrigin) + 1;
            return dx * kHeight + dy * kWidth < 2 * kWidth * kHeight;
        }

        void CheckPixels(const ReadbackBufferMapping& mapping, uint32_t vertexCount)
        {
            size_t trianglePixels = 0;
            const size_t rowPitch = mapping.GetLayout().rowPitchBytes;
            for (uint32_t y = 0; y < kExtent; ++y)
            {
                for (uint32_t x = 0; x < kExtent; ++x)
                {
                    const bool inside = vertexCount >= kVerticesPerTriangle && InsideTriangle(x, y);
                    const auto& expected = inside ? kTriangle : kBackground;
                    const auto pixel = mapping.GetBytes().subspan(
                        y * rowPitch + x * expected.size(), expected.size());
                    if (!std::ranges::equal(pixel, std::as_bytes(std::span{expected})))
                    {
                        throw std::runtime_error(
                            std::format("Draw({}) pixel ({},{}) did not match the triangle mask",
                                        vertexCount, x, y));
                    }
                    trianglePixels += inside;
                }
            }
            std::cout << "Draw(" << vertexCount << ") readback: " << trianglePixels
                      << " triangle texels, " << kExtent * kExtent - trianglePixels
                      << " background texels\n";
        }

        void ResetColorOwner(Queue& queue, OwnedTexture& owner, const detail::TextureSlot& slot)
        {
            const auto recording = RhiTestAccess::GetRecordingState(queue);
            owner.Reset();
            core::Require(RhiTestAccess::GetRecordingState(queue) == recording && slot.pending &&
                              slot.pendingLayout == ImageLayout::ColorAttachment &&
                              slot.state == detail::ResourceState::Retiring && slot.backend &&
                              NativeColorAttachmentDestructions() == 0,
                          "resetting the color owner disturbed its active recording interval");
        }

        void RejectRetiredAttachment(Queue& queue, TextureHandle image, BufferHandle readback,
                                     BufferImageLayout layout)
        {
            auto list = Take(queue.Begin());
            const auto recording = RhiTestAccess::GetRecordingState(queue);
            const auto begin = list.BeginRendering(image, {});
            core::Require(begin && begin->kind == RhiErrorKind::InvalidUsage &&
                              begin->message == "texture handle or acquisition is invalid" &&
                              RhiTestAccess::GetRecordingState(queue) == recording,
                          "BeginRendering accepted the retired handle or changed the batch");
            const auto barrier =
                list.Barrier(image, {ImageLayout::ColorAttachment, ImageLayout::CopySource,
                                     kColorWrite, kCopyRead});
            core::Require(barrier && barrier->kind == RhiErrorKind::InvalidUsage &&
                              barrier->message == "texture handle or acquisition is invalid" &&
                              RhiTestAccess::GetRecordingState(queue) == recording,
                          "Barrier accepted the retired handle or changed the batch");
            const auto copy = Take<RhiError>(list.CopyTextureToBuffer(image, readback, layout));
            core::Require(copy.kind == RhiErrorKind::InvalidUsage &&
                              copy.message == "copy resource handle is invalid" &&
                              RhiTestAccess::GetRecordingState(queue) == recording,
                          "CopyTextureToBuffer accepted the retired handle or changed the batch");
            core::Require(!Take(queue.Cancel(std::move(list))),
                          "retired-handle rejection required a submission");
            std::cout
                << "Retired handle rejected by BeginRendering, Barrier, and CopyTextureToBuffer\n";
        }

        void CheckPendingColorAttachmentUse(Queue& queue, SyncPoint point,
                                            const detail::TextureSlot& slot)
        {
            core::Require(Take(queue.Query(point)) == CompletionStatus::Pending && !slot.pending &&
                              !slot.pendingLayout && slot.lastSubmittedUse == point.GetValue() &&
                              slot.backend && NativeColorAttachmentDestructions() == 0,
                          "the retired attachment did not keep only its submitted use");
            std::cout << "Color attachment pending timeline " << point.GetValue()
                      << ", native destructions 0\n";
        }

        void CompleteColorAttachmentUse(Queue& queue, GatedReadback& gate, SyncPoint point,
                                        const detail::TextureSlot& slot)
        {
            gate.Release();
            core::Require(Take(queue.Wait(point, detail::kGraphicsWaitTimeoutNs)) ==
                              CompletionStatus::Completed,
                          "timed out waiting for the last color attachment use");
            core::Require(!slot.backend && NativeColorAttachmentDestructions() == 1,
                          "the last completion did not destroy the native attachment exactly once");
            std::cout << "Color attachment completed timeline " << point.GetValue()
                      << ", native destructions 1\n";
        }

        void SubmitAfterColorReset(Device& device, GraphicsPipelineHandle pipeline,
                                   BufferHandle readback, BufferImageLayout layout)
        {
            std::cout << "Color attachment submit after owner reset\n";
            auto target = Take(device.CreateTexture(kTarget));
            const auto image = target.GetHandle();
            const auto& slot = RhiTestAccess::GetTextureSlot(device, image);
            ObserveColorAttachmentDestruction(device, image);
            const auto gate = BlockQueue(device, readback);
            auto& queue = device.GetGraphicsQueue();
            auto list = Take(queue.Begin());
            Check(list.Barrier(
                image, {ImageLayout::Undefined, ImageLayout::ColorAttachment, {}, kColorWrite}));
            Check(list.BeginRendering(image, {0, 0, 0, 1}));
            ResetColorOwner(queue, target, slot);
            Check(list.Draw(pipeline, {}, TriangleDraw(kVerticesPerTriangle)));
            Check(list.EndRendering());
            const auto point = Take(queue.Submit(std::move(list)));
            CheckPendingColorAttachmentUse(queue, point, slot);
            RejectRetiredAttachment(queue, image, readback, layout);
            CompleteColorAttachmentUse(queue, *gate, point, slot);
        }

        void CancelAfterColorReset(Device& device, GraphicsPipelineHandle pipeline,
                                   BufferHandle readback, BufferImageLayout layout, bool draw)
        {
            std::cout << "Color attachment cancel after owner reset ("
                      << (draw ? "draw" : "clear only") << ")\n";
            auto target = Take(device.CreateTexture(kTarget));
            const auto image = target.GetHandle();
            const auto& slot = RhiTestAccess::GetTextureSlot(device, image);
            ObserveColorAttachmentDestruction(device, image);
            const auto gate = BlockQueue(device, readback);
            auto& queue = device.GetGraphicsQueue();
            auto earlier = Take(queue.Begin());
            Check(earlier.Barrier(
                image, {ImageLayout::Undefined, ImageLayout::ColorAttachment, {}, kColorWrite}));
            Check(earlier.BeginRendering(image, {0, 0, 0, 1}));
            Check(earlier.Draw(pipeline, {}, TriangleDraw(kVerticesPerTriangle)));
            Check(earlier.EndRendering());
            Check(earlier.Barrier(image, {ImageLayout::ColorAttachment, ImageLayout::CopySource,
                                          kColorWrite, kCopyRead}));
            const auto record = Take(earlier.CopyTextureToBuffer(image, readback, layout));
            Check(earlier.Barrier(readback, kCopyWrite, kHostRead));
            Check(earlier.Barrier(image, {ImageLayout::CopySource, ImageLayout::ColorAttachment,
                                          kCopyRead, kColorWrite}));
            const auto point = Take(queue.Submit(std::move(earlier)));
            core::Require(Take(queue.Query(point)) == CompletionStatus::Pending,
                          "the earlier attachment use bypassed the queue gate");

            auto current = Take(queue.Begin());
            Check(current.BeginRendering(image, {1, 0, 1, 1}));
            ResetColorOwner(queue, target, slot);
            if (draw)
            {
                Check(current.Draw(pipeline, {}, TriangleDraw(kVerticesPerTriangle)));
            }
            Check(current.EndRendering());
            core::Require(!Take(queue.Cancel(std::move(current))),
                          "cancelling an offscreen batch required a submission");
            CheckPendingColorAttachmentUse(queue, point, slot);
            RejectRetiredAttachment(queue, image, readback, layout);
            CompleteColorAttachmentUse(queue, *gate, point, slot);
            CheckPixels(Take(device.MapReadback(readback, record)), kVerticesPerTriangle);
        }

        void CheckSystemValueReadback(Device& device, GraphicsPipelineHandle pipeline,
                                      const TextureDesc& target, const DrawArguments& draw)
        {
            const auto texture = Take(device.CreateTexture(target));
            const auto footprint = Take(device.GetCopyFootprint(target));
            const auto readback = Take(device.CreateReadbackBuffer(footprint.sizeBytes));
            const auto image = texture.GetHandle();
            const auto buffer = readback.GetHandle();
            auto& queue = device.GetGraphicsQueue();
            auto list = Take(queue.Begin());
            Check(list.Barrier(
                image, {ImageLayout::Undefined, ImageLayout::ColorAttachment, {}, kColorWrite}));
            Check(list.BeginRendering(image, {0, 0, 0, 1}));
            Check(list.Draw(pipeline, {}, draw));
            Check(list.EndRendering());
            Check(list.Barrier(image, {ImageLayout::ColorAttachment, ImageLayout::CopySource,
                                       kColorWrite, kCopyRead}));
            const auto record =
                Take(list.CopyTextureToBuffer(image, buffer, {0, footprint.rowPitchBytes}));
            Check(list.Barrier(buffer, kCopyWrite, kHostRead));
            const auto submitted = Take(queue.Submit(std::move(list)));
            core::Require(Take(queue.Wait(submitted, detail::kGraphicsWaitTimeoutNs)) ==
                              CompletionStatus::Completed,
                          "draw system values probe timed out");

            struct Sample
            {
                uint32_t x, y;
                std::array<uint8_t, 4> color;
            };
            constexpr Sample samples[] = {{3, 3, {255, 0, 0, 255}},    {10, 3, {0, 255, 0, 255}},
                                          {3, 10, {0, 0, 255, 255}},   {19, 3, {0, 255, 255, 255}},
                                          {26, 3, {255, 0, 255, 255}}, {19, 10, {255, 255, 0, 255}},
                                          {14, 14, kBackground},       {30, 14, kBackground}};
            const auto mapping = Take(device.MapReadback(buffer, record));
            for (const auto& sample : samples)
            {
                const auto pixel = mapping.GetBytes().subspan(
                    sample.y * mapping.GetLayout().rowPitchBytes + sample.x * sample.color.size(),
                    sample.color.size());
                const auto result = std::format(
                    "firstVertex={} firstInstance={} pixel ({},{}) = #{:02x}{:02x}{:02x}{:02x}",
                    draw.firstVertex, draw.firstInstance, sample.x, sample.y,
                    std::to_integer<unsigned>(pixel[0]), std::to_integer<unsigned>(pixel[1]),
                    std::to_integer<unsigned>(pixel[2]), std::to_integer<unsigned>(pixel[3]));
                core::Require(std::ranges::equal(pixel, std::as_bytes(std::span{sample.color})),
                              result + " did not match the expected color");
                std::cout << result << '\n';
            }
        }
    }

    void CheckDrawVertexCounts(Device& device, std::span<const std::byte> bytes)
    {
        const auto pipeline = LoadPipeline(device, bytes, kVertexCountProgram);
        const auto target = Take(device.CreateTexture(kTarget));
        const auto footprint = Take(device.GetCopyFootprint(kTarget));
        const auto image = target.GetHandle();
        std::array<OwnedBuffer, kVertexCounts> readbacks;
        for (auto& readback : readbacks)
        {
            readback = Take(device.CreateReadbackBuffer(footprint.sizeBytes));
        }

        auto& queue = device.GetGraphicsQueue();
        auto list = Take(queue.Begin());
        std::vector<ReadbackRecord> records;
        records.reserve(readbacks.size());
        auto before = ImageLayout::Undefined;
        AccessScope source{};
        for (uint32_t index = 0; index < kVertexCounts; ++index)
        {
            Check(list.Barrier(image, {before, ImageLayout::ColorAttachment, source, kColorWrite}));
            Check(list.BeginRendering(image, {0, 0, 0, 1}));
            Check(list.Draw(pipeline.GetHandle(), {}, TriangleDraw(index + 1)));
            Check(list.EndRendering());
            Check(list.Barrier(image, {ImageLayout::ColorAttachment, ImageLayout::CopySource,
                                       kColorWrite, kCopyRead}));
            const auto buffer = readbacks[index].GetHandle();
            records.push_back(
                Take(list.CopyTextureToBuffer(image, buffer, {0, footprint.rowPitchBytes})));
            Check(list.Barrier(buffer, kCopyWrite, kHostRead));
            before = ImageLayout::CopySource;
            source = kCopyRead;
        }
        const auto submitted = Take(queue.Submit(std::move(list)));
        core::Require(Take(queue.Wait(submitted, detail::kGraphicsWaitTimeoutNs)) ==
                          CompletionStatus::Completed,
                      "vertex count probe timed out");
        for (uint32_t index = 0; index < kVertexCounts; ++index)
        {
            const auto mapping =
                Take(device.MapReadback(readbacks[index].GetHandle(), records[index]));
            CheckPixels(mapping, index + 1);
        }
    }

    void CheckColorAttachmentLifetime(Device& device, std::span<const std::byte> bytes)
    {
        const auto pipeline = LoadPipeline(device, bytes, kVertexCountProgram);
        const auto footprint = Take(device.GetCopyFootprint(kTarget));
        const auto readback = Take(device.CreateReadbackBuffer(footprint.sizeBytes));
        const BufferImageLayout layout{0, footprint.rowPitchBytes};
        SubmitAfterColorReset(device, pipeline.GetHandle(), readback.GetHandle(), layout);
        CancelAfterColorReset(device, pipeline.GetHandle(), readback.GetHandle(), layout, true);
        CancelAfterColorReset(device, pipeline.GetHandle(), readback.GetHandle(), layout, false);
    }

    void CheckDrawSystemValues(Device& device, std::span<const std::byte> bytes)
    {
        constexpr uint32_t kWidth = 32;
        constexpr uint32_t kHeight = 16;
        const TextureDesc target{kWidth, kHeight};
        constexpr DrawArguments control{.vertexCount = kVerticesPerTriangle,
                                        .instanceCount = 2,
                                        .viewport = {0, 0, kWidth, kHeight},
                                        .scissor = {0, 0, kWidth, kHeight}};
        auto offset = control;
        offset.firstVertex = 3;
        offset.firstInstance = 5;
        const auto pipeline = LoadPipeline(device, bytes, kSystemValueProgram);
        CheckSystemValueReadback(device, pipeline.GetHandle(), target, offset);
        CheckSystemValueReadback(device, pipeline.GetHandle(), target, control);
    }

    void CheckDepthDraw(Device& device, std::span<const std::byte> bytes)
    {
        auto pipelineDesc = LoadPipelineDesc(device, bytes, kVertexCountProgram);
        const auto colorOnly = Take(device.CreateGraphicsPipeline(pipelineDesc));
        pipelineDesc.depthFormat = TextureFormat::Rgba8Unorm;
        core::Require(Take<RhiError>(device.CreateGraphicsPipeline(pipelineDesc)).kind ==
                          RhiErrorKind::InvalidUsage,
                      "accepted a color format in the pipeline depth slot");
        pipelineDesc.depthFormat = TextureFormat::D32Float;
        const auto depthPipeline = Take(device.CreateGraphicsPipeline(pipelineDesc));
        pipelineDesc.colorFormat = TextureFormat::Bgra8Unorm;
        const auto otherColor = Take(device.CreateGraphicsPipeline(pipelineDesc));

        const TextureDesc depthDesc{kExtent, kExtent, TextureFormat::D32Float,
                                    TextureUsage::DepthAttachment};
        const auto target = Take(device.CreateTexture(kTarget));
        const auto depth = Take(device.CreateTexture(depthDesc));
        auto largerDepth = depthDesc;
        ++largerDepth.width;
        const auto wrongExtent = Take(device.CreateTexture(largerDepth));
        const auto image = target.GetHandle();
        const auto z = depth.GetHandle();
        core::Require(Take<RhiError>(device.CreateSampledTextureView(z)).kind ==
                          RhiErrorKind::InvalidUsage,
                      "created a sampled view of D32");

        const auto footprint = Take(device.GetCopyFootprint(kTarget));
        const auto readback = Take(device.CreateReadbackBuffer(footprint.sizeBytes));
        const BufferImageLayout layout{0, footprint.rowPitchBytes};
        const auto buffer = readback.GetHandle();
        const auto upload = Take(device.CreateBuffer(
            {footprint.sizeBytes, MemoryUsage::Upload, BufferUsage::CopySource}));
        auto& queue = device.GetGraphicsQueue();
        auto list = Take(queue.Begin());
        const auto rejected = [&](auto attempt, std::string_view message)
        {
            const auto before = RhiTestAccess::GetRecordingState(queue);
            const auto error = attempt();
            core::Require(error && error->kind == RhiErrorKind::InvalidUsage &&
                              error->message == message,
                          std::string(message));
            core::Require(RhiTestAccess::GetRecordingState(queue) == before,
                          "rejected depth operation changed the recording state");
        };
        rejected([&] { return list.BeginRendering(z, {}); },
                 "target must have color attachment usage");
        rejected([&] { return list.BeginRendering(image, {}, image); },
                 "depth target must be a live D32 attachment");
        rejected([&] { return list.BeginRendering(image, {}, wrongExtent.GetHandle()); },
                 "color and depth attachment extents differ");
        rejected([&] { return list.CopyBufferToTexture(upload.GetHandle(), z, layout); },
                 "unsupported buffer to texture copy usages");
        const auto before = RhiTestAccess::GetRecordingState(queue);
        core::Require(Take<RhiError>(list.CopyTextureToBuffer(z, buffer, layout)).kind ==
                              RhiErrorKind::InvalidUsage &&
                          RhiTestAccess::GetRecordingState(queue) == before,
                      "D32 readback copy was accepted or changed the recording state");

        Check(list.Barrier(
            image, {ImageLayout::Undefined, ImageLayout::ColorAttachment, {}, kColorWrite}));
        Check(list.BeginRendering(image, {0, 0, 0, 1}));
        const auto draw = TriangleDraw(kVerticesPerTriangle);
        rejected([&] { return list.Draw(depthPipeline.GetHandle(), {}, draw); },
                 "pipeline depth format differs from the active attachment");
        Check(list.EndRendering());

        Check(list.Barrier(image, {ImageLayout::ColorAttachment, ImageLayout::ColorAttachment,
                                   kColorWrite, kColorWrite}));
        Check(list.Barrier(
            z, {ImageLayout::Undefined, ImageLayout::DepthAttachment, {}, kDepthReadWrite}));
        Check(list.BeginRendering(image, {0, 0, 0, 1}, z));
        const auto active = RhiTestAccess::GetRecordingState(queue);
        const auto& depthSlot = RhiTestAccess::GetTextureSlot(device, z);
        core::Require(active.depthAttachment == &depthSlot && depthSlot.pending &&
                          depthSlot.pendingLayout == ImageLayout::DepthAttachment,
                      "D32 was not tracked as an active batch reference");
        rejected([&] { return list.Draw(colorOnly.GetHandle(), {}, draw); },
                 "pipeline depth format differs from the active attachment");
        rejected([&] { return list.Draw(otherColor.GetHandle(), {}, draw); },
                 "pipeline format differs from the active attachment");
        Check(list.Draw(depthPipeline.GetHandle(), {}, draw));
        Check(list.EndRendering());
        core::Require(!RhiTestAccess::GetRecordingState(queue).depthAttachment &&
                          depthSlot.pending &&
                          depthSlot.pendingLayout == ImageLayout::DepthAttachment,
                      "EndRendering lost the batch depth reference or left an active attachment");
        Check(list.Barrier(image, {ImageLayout::ColorAttachment, ImageLayout::CopySource,
                                   kColorWrite, kCopyRead}));
        const auto record = Take(list.CopyTextureToBuffer(image, buffer, layout));
        Check(list.Barrier(buffer, kCopyWrite, kHostRead));
        const auto point = Take(queue.Submit(std::move(list)));
        core::Require(Take(queue.Wait(point, detail::kGraphicsWaitTimeoutNs)) ==
                          CompletionStatus::Completed,
                      "D32 draw timed out");
        CheckPixels(Take(device.MapReadback(buffer, record)), kVerticesPerTriangle);
        std::cout << "D32 draw and attachment mismatch checks passed\n";
    }
}
