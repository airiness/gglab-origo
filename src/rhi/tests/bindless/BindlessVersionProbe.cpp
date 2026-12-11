#include "BindlessRhiProbe.h"

#include "ContractTestSupport.h"

#include <origo/core/Require.h>

#include <algorithm>
#include <cstring>
#include <iostream>

namespace origo::rhi::test
{
    namespace
    {
        using tests::Check;
        using tests::Take;
        using References = std::array<DescriptorReference, 7>;

        constexpr uint64_t kWaitNs = 5'000'000'000;
        constexpr uint32_t kMaterialOffset = kViewAlignment;
        constexpr AccessScope kCopyRead{PipelineStage::Copy, Access::CopyRead};
        constexpr AccessScope kCopyWrite{PipelineStage::Copy, Access::CopyWrite};
        constexpr AccessScope kShaderRead{PipelineStage::ComputeShader, Access::ShaderRead};
        constexpr AccessScope kShaderWrite{PipelineStage::ComputeShader, Access::ShaderReadWrite};
        constexpr AccessScope kHostRead{PipelineStage::Host, Access::HostRead};
        constexpr uint32_t kRedPassMarker = 171;
        constexpr uint32_t kCyanPassMarker = 272;
        constexpr std::array<uint8_t, 4> kRed{255, 0, 0, 255};
        constexpr std::array<uint8_t, 4> kCyan{0, 255, 255, 255};

        struct SharedInputs
        {
            SharedInputs(Device& device, const Fixture& fixture)
                : buffer(
                      Take(device.CreateBuffer({kUploadSize, MemoryUsage::Dynamic,
                                                BufferUsage::CopySource | BufferUsage::ShaderRead,
                                                "version shared inputs"}))),
                  work(Take(device.CreateStructuredBufferSrv(
                      buffer.GetHandle(), {kWorkListView.offset, kWorkListView.size},
                      sizeof(uint32_t)))),
                  raw(Take(device.CreateRawBufferSrv(
                      buffer.GetHandle(),
                      {kRawInputViews.front().offset, kRawInputViews.front().size}))),
                  structured(Take(device.CreateStructuredBufferSrv(
                      buffer.GetHandle(),
                      {kStructuredInputViews.front().offset, kStructuredInputViews.front().size},
                      sizeof(BindlessProbeAbi::Values)))),
                  sampler(Take(device.GetBuiltinSampler(BuiltinSampler::PointClamp)))
            {
                auto upload = fixture.upload;
                for (uint32_t pixel = 0; pixel < kTextureWidth; ++pixel)
                {
                    std::memcpy(upload.data() + kTextureOffset + pixel * kRed.size(), kRed.data(),
                                kRed.size());
                    std::memcpy(upload.data() + kTextureOffset + kViewAlignment +
                                    pixel * kCyan.size(),
                                kCyan.data(), kCyan.size());
                }
                Check(device.WriteBuffer(buffer.GetHandle(), 0, upload));
            }

            OwnedBuffer buffer;
            OwnedDescriptor<DescriptorKind::StructuredBufferSrv> work;
            OwnedDescriptor<DescriptorKind::RawBufferSrv> raw;
            OwnedDescriptor<DescriptorKind::StructuredBufferSrv> structured;
            SamplerHandle sampler;
        };

        struct MaterialVersion
        {
            MaterialVersion(Device& device, const SharedInputs& shared, uint32_t value,
                            uint32_t uploadOffset)
                : buffer(Take(device.CreateBuffer(
                      {kMaterialOffset + 2 * sizeof(BindlessProbeAbi::Material),
                       MemoryUsage::Dynamic, BufferUsage::ShaderRead | BufferUsage::ConstantBuffer,
                       "material table version"}))),
                  texture(Take(device.CreateTexture(
                      {kTextureWidth, 1, TextureFormat::Rgba8Unorm,
                       TextureUsage::Sampled | TextureUsage::CopyDestination, "version texture"}))),
                  table(Take(device.CreateStructuredBufferSrv(
                      buffer.GetHandle(), {kMaterialOffset, 2 * sizeof(BindlessProbeAbi::Material)},
                      sizeof(BindlessProbeAbi::Material)))),
                  sampled(Take(device.CreateSampledTextureView(texture.GetHandle()))),
                  sampledIndex(Take(device.GetBindlessIndex(sampled.GetHandle())).GetValue()),
                  passValue(value), textureOffset(uploadOffset)
            {
                const BindlessProbeAbi::PassData pass{
                    Take(device.GetBindlessIndex(shared.work.GetHandle())).GetValue(),
                    Take(device.GetBindlessIndex(table.GetHandle())).GetValue(), value, 0};
                const BindlessProbeAbi::Material material{
                    sampledIndex, Take(device.GetBindlessIndex(shared.sampler)).GetValue(),
                    Take(device.GetBindlessIndex(shared.raw.GetHandle())).GetValue(),
                    Take(device.GetBindlessIndex(shared.structured.GetHandle())).GetValue()};
                const std::array tableContents{material, material};
                Check(
                    device.WriteBuffer(buffer.GetHandle(), 0, std::as_bytes(std::span(&pass, 1))));
                Check(device.WriteBuffer(buffer.GetHandle(), kMaterialOffset,
                                         std::as_bytes(std::span(tableContents))));
            }

            void Upload(CommandList& list, BufferHandle source) const
            {
                const auto image = texture.GetHandle();
                Check(list.Barrier(image, {ImageLayout::Undefined,
                                           ImageLayout::CopyDestination,
                                           {PipelineStage::None, Access::None},
                                           kCopyWrite}));
                Check(list.CopyBufferToTexture(source, image, {textureOffset, kTextureRowPitch}));
                Check(list.Barrier(image, {ImageLayout::CopyDestination,
                                           ImageLayout::ShaderReadOnly, kCopyWrite, kShaderRead}));
            }

            OwnedBuffer buffer;
            OwnedTexture texture;
            OwnedDescriptor<DescriptorKind::StructuredBufferSrv> table;
            OwnedDescriptor<DescriptorKind::SampledTexture> sampled;
            uint32_t sampledIndex;
            uint32_t passValue;
            uint32_t textureOffset;
        };

        struct Result
        {
            Result(Device& device, uint32_t value)
                : output(Take(
                      device.CreateBuffer({kOutputSize, MemoryUsage::GpuOnly,
                                           BufferUsage::CopySource | BufferUsage::CopyDestination |
                                               BufferUsage::ShaderReadWrite,
                                           "version result"}))),
                  readback(Take(device.CreateReadbackBuffer(kOutputSize))),
                  uav(Take(device.CreateStructuredBufferUav(
                      output.GetHandle(),
                      {kOutputOffset, kLaneCount * sizeof(BindlessProbeAbi::Record)},
                      sizeof(BindlessProbeAbi::Record)))),
                  push{1, Take(device.GetBindlessIndex(uav.GetHandle())).GetValue(), value, 0}
            {
            }

            References Reachable(const SharedInputs& inputs, const MaterialVersion& version) const
            {
                return {inputs.work.GetHandle(),
                        version.table.GetHandle(),
                        version.sampled.GetHandle(),
                        inputs.raw.GetHandle(),
                        inputs.structured.GetHandle(),
                        uav.GetHandle(),
                        inputs.sampler};
            }

            std::optional<RhiError> Bind(CommandList& list, const SharedInputs& inputs,
                                         const MaterialVersion& version,
                                         std::span<const DescriptorReference> references) const
            {
                // The test producer knows which handles it encoded in the table.
                const auto expected = Reachable(inputs, version);
                if (!std::ranges::is_permutation(expected, references))
                {
                    return RhiError{"version bindings",
                                    "descriptor set does not cover table version",
                                    {},
                                    RhiErrorKind::InvalidUsage};
                }
                const BindingArguments arguments{
                    PassConstants{version.buffer.GetHandle(), 0, kPassSize},
                    std::as_bytes(std::span(&push, 1)), references};
                return detail::BindingAccess::RecordCompute(list, arguments, kProbeLayout);
            }

            ReadbackRecord Record(Queue& queue, CommandList& list, ComputeDispatch& compute,
                                  const SharedInputs& inputs, const MaterialVersion& version)
            {
                const auto source = inputs.buffer.GetHandle();
                Check(list.CopyBuffer(source, output.GetHandle(),
                                      {kOutputInitializer, 0, kOutputSize}));
                Check(list.Barrier(source, kCopyRead, kShaderRead));
                Check(list.Barrier(output.GetHandle(), kCopyWrite, kShaderWrite));
                const auto references = Reachable(inputs, version);
                Check(Bind(list, inputs, version, references));
                compute.Dispatch(queue);
                Check(list.Barrier(output.GetHandle(), kShaderWrite, kCopyRead));
                auto record = Take(list.CopyBufferToReadback(
                    output.GetHandle(), readback.GetHandle(), {0, 0, kOutputSize}));
                Check(list.Barrier(readback.GetHandle(), kCopyWrite, kHostRead));
                return record;
            }

            void CheckReadback(Device& device, const ReadbackRecord& record,
                               const std::array<uint8_t, 4>& color, uint32_t passValue,
                               std::string_view label) const
            {
                const auto mapping = Take(device.MapReadback(readback.GetHandle(), record));
                const auto bytes = mapping.GetBytes();
                core::Require(bytes.size() == kOutputSize, "unexpected version readback size");
                for (uint32_t lane = 0; lane < kLaneCount; ++lane)
                {
                    BindlessProbeAbi::Record value;
                    std::memcpy(&value, bytes.data() + kOutputOffset + lane * sizeof(value),
                                sizeof(value));
                    core::Require(std::ranges::equal(value.rgba.components, color) &&
                                      value.raw == 401 && value.structured == 603 &&
                                      value.pass == passValue && value.push == push.value,
                                  std::string(label) + " version readback lane " +
                                      std::to_string(lane));
                }
                std::cout << label << " rgba=" << unsigned(color[0]) << ',' << unsigned(color[1])
                          << ',' << unsigned(color[2]) << ',' << unsigned(color[3])
                          << " raw=401 structured=603 pass=" << passValue << " push=" << push.value
                          << " in all " << kLaneCount << " lanes\n";
            }

            OwnedBuffer output;
            OwnedBuffer readback;
            OwnedDescriptor<DescriptorKind::StructuredBufferUav> uav;
            BindlessProbeAbi::PushData push;
        };
    }

    void CheckIndependentBindings(Device& device, ComputeDispatch& compute, const Fixture& fixture)
    {
        const SharedInputs inputs(device, fixture);
        const MaterialVersion red(device, inputs, kRedPassMarker, kTextureOffset);
        const MaterialVersion cyan(device, inputs, kCyanPassMarker,
                                   kTextureOffset + kViewAlignment);
        Result a(device, 311);
        Result b(device, 322);
        auto& queue = device.GetGraphicsQueue();
        auto list = Take(queue.Begin());
        red.Upload(list, inputs.buffer.GetHandle());
        const auto readA = a.Record(queue, list, compute, inputs, red);
        cyan.Upload(list, inputs.buffer.GetHandle());
        const auto readB = b.Record(queue, list, compute, inputs, cyan);
        const auto point = Take(queue.Submit(std::move(list)));
        core::Require(Take(queue.Wait(point, kWaitNs)) == CompletionStatus::Completed,
                      "independent bindings did not complete");
        a.CheckReadback(device, readA, kRed, kRedPassMarker, "Same list A red");
        b.CheckReadback(device, readB, kCyan, kCyanPassMarker, "Same list B cyan");
    }

    void CheckVersionReplacement(Device& device, ComputeDispatch& compute, const Fixture& fixture,
                                 bool submitOld)
    {
        const SharedInputs inputs(device, fixture);
        auto red =
            std::make_unique<MaterialVersion>(device, inputs, kRedPassMarker, kTextureOffset);
        Result g(device, 311);
        Result a(device, 321);
        Result b(device, 322);
        auto gate = BlockQueue(device, g.readback.GetHandle());
        auto& queue = device.GetGraphicsQueue();
        auto listG = Take(queue.Begin());
        red->Upload(listG, inputs.buffer.GetHandle());
        const auto readG = g.Record(queue, listG, compute, inputs, *red);
        const auto pointG = Take(queue.Submit(std::move(listG)));
        core::Require(Take(queue.Query(pointG)) == CompletionStatus::Pending,
                      "red reference dispatch must stay in flight");

        auto listA = Take(queue.Begin());
        const auto readA = a.Record(queue, listA, compute, inputs, *red);
        const auto write = device.WriteBuffer(red->buffer.GetHandle(), kMaterialOffset,
                                              std::as_bytes(std::span(kCyan)));
        core::Require(write && write->kind == RhiErrorKind::InvalidUsage,
                      "an in-flight material table accepted a host write");
        const MaterialVersion cyan(device, inputs, kCyanPassMarker,
                                   kTextureOffset + kViewAlignment);
        core::Require(cyan.sampledIndex != red->sampledIndex,
                      "cyan reused the live red descriptor");

        auto finalRedPoint = pointG;
        if (submitOld)
        {
            finalRedPoint = Take(queue.Submit(std::move(listA)));
        }
        else
        {
            core::Require(!Take<std::optional<SyncPoint>>(queue.Cancel(std::move(listA))),
                          "cancelled material dispatch signaled a queue point");
            core::Require(
                std::holds_alternative<RhiError>(device.MapReadback(a.readback.GetHandle(), readA)),
                "cancelled material dispatch produced a readback");
        }

        auto listB = Take(queue.Begin());
        const auto wrongVersion = b.Bind(listB, inputs, cyan, b.Reachable(inputs, *red));
        core::Require(wrongVersion && wrongVersion->kind == RhiErrorKind::InvalidUsage,
                      "cyan table accepted the red descriptor set");
        const auto reachable = b.Reachable(inputs, cyan);
        auto incomplete = reachable;
        incomplete[2] = incomplete[0];
        const auto missingDescriptor = b.Bind(listB, inputs, cyan, std::span(incomplete));
        core::Require(missingDescriptor && missingDescriptor->kind == RhiErrorKind::InvalidUsage,
                      "cyan table accepted a set missing its indirect texture");
        cyan.Upload(listB, inputs.buffer.GetHandle());
        const auto readB = b.Record(queue, listB, compute, inputs, cyan);
        const auto pointB = Take(queue.Submit(std::move(listB)));
        const auto redSlot = red->sampledIndex;
        red.reset();
        const auto premature = device.CreateSampledTextureView(cyan.texture.GetHandle());
        const auto* error = std::get_if<RhiError>(&premature);
        core::Require(error && error->kind == RhiErrorKind::OutOfDescriptors,
                      "a retired red descriptor was reusable before the queue gate opened");

        gate->Release();
        core::Require(Take(queue.Wait(finalRedPoint, kWaitNs)) == CompletionStatus::Completed,
                      "red work did not complete");
        const auto reclaimed = Take(device.CreateSampledTextureView(cyan.texture.GetHandle()));
        const auto next = Take(device.CreateSampledTextureView(cyan.texture.GetHandle()));
        core::Require(Take(device.GetBindlessIndex(reclaimed.GetHandle())).GetValue() == redSlot ||
                          Take(device.GetBindlessIndex(next.GetHandle())).GetValue() == redSlot,
                      "red texture slot was not reclaimed after its final GPU use");
        core::Require(Take(queue.Wait(pointB, kWaitNs)) == CompletionStatus::Completed,
                      "cyan work did not complete");
        g.CheckReadback(device, readG, kRed, kRedPassMarker, "G red");
        if (submitOld)
        {
            a.CheckReadback(device, readA, kRed, kRedPassMarker, "A submitted red");
        }
        else
        {
            core::Require(
                std::holds_alternative<RhiError>(device.MapReadback(a.readback.GetHandle(), readA)),
                "cancelled red readback became visible after later work");
            std::cout << "A cancelled without readback\n";
        }
        b.CheckReadback(device, readB, kCyan, kCyanPassMarker, "B cyan");
        std::cout << "Reclaimed red texture slot " << redSlot << " after final red use\n";
    }
}
