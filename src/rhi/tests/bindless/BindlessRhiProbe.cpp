#include "BindlessRhiProbe.h"

#ifdef ORIGO_BINDLESS_WRITE_BUFFER_PROBE
#include "WriteBufferReadback.h"
#endif

#include "BindingArguments.h"
#include "ContractTestSupport.h"
#include "RhiTestAccess.h"

#include <origo/rhi/Surface.h>
#include <origo/rhi/Swapchain.h>
#include <origo/shader/ShaderContainer.h>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <cstring>
#include <iostream>
#include <limits>

namespace origo::rhi::test
{
    namespace
    {
        using tests::Check;
        using tests::Require;
        using tests::Take;

        constexpr uint64_t kWaitNs = 5'000'000'000;
        constexpr AccessScope kCopyRead{PipelineStage::Copy, Access::CopyRead};
        constexpr AccessScope kCopyWrite{PipelineStage::Copy, Access::CopyWrite};
        constexpr AccessScope kShaderRead{PipelineStage::ComputeShader, Access::ShaderRead};
        constexpr AccessScope kShaderWrite{PipelineStage::ComputeShader, Access::ShaderReadWrite};
        constexpr AccessScope kConstantRead{PipelineStage::ComputeShader, Access::ConstantRead};
        constexpr AccessScope kHostRead{PipelineStage::Host, Access::HostRead};

        std::unique_ptr<ComputeDispatch> OpenCompute(Device& device,
                                                     const shader::ShaderContainer& container)
        {
            const auto strategy = device.GetBindlessInfo()->strategy;
            const bool vulkan = strategy == BindlessStrategy::VulkanMutableV1;
            const shader::ShaderKey key{
                vulkan ? shader::TargetProfile::VulkanSpirv16 : shader::TargetProfile::D3d12Sm66,
                vulkan ? shader::BindingStrategy::VulkanMutableV1
                       : shader::BindingStrategy::D3d12DirectV1,
                probeShader::kDefaultVariantId, shader::ShaderStage::Compute};
            const shader::ShaderIdentity expected{probeShader::kProgramId,
                                                  probeShader::kLayoutSignature};
            auto defaultKey = key;
            defaultKey.binding = shader::BindingStrategy::Default;
            const auto defaultResult = container.FindEntry(expected, defaultKey);
            const auto* defaultError = std::get_if<shader::ContainerError>(&defaultResult);
            Require(defaultError && *defaultError == shader::ContainerError::EntryNotFound,
                    "bindless container accepted a default binding key");
            const auto wrongLayout =
                container.FindEntry({expected.programId, expected.layoutSignature ^ 1}, key);
            const auto* layoutError = std::get_if<shader::ContainerError>(&wrongLayout);
            Require(layoutError && *layoutError == shader::ContainerError::LayoutMismatch,
                    "bindless container accepted a different shared layout");
            const auto result = container.FindEntry(expected, key);
            if (const auto* error = std::get_if<shader::ContainerError>(&result))
            {
                throw std::runtime_error(std::string(shader::DescribeContainerError(*error)));
            }
            const auto& entry = std::get<shader::ShaderEntry>(result);
            Require(entry.threadGroupSize == std::array<uint32_t, 3>{kLaneCount, 1, 1} &&
                        entry.bytecode.size() % sizeof(uint32_t) == 0,
                    "unexpected compute artifact metadata");
            const PipelineShader shader{ShaderStage::Compute,
                                        vulkan ? ShaderProfile::VulkanSpirv16
                                               : ShaderProfile::D3d12Sm66,
                                        strategy,
                                        entry.entryPoint,
                                        entry.bytecode,
                                        probeShader::kDefaultComputePassSizeBytes,
                                        probeShader::kDefaultComputePushSizeBytes};
            return CreateComputeDispatch(
                Take(device.CreateComputePipeline({shader, entry.threadGroupSize})));
        }

        Device CreateDevice(Instance& instance, BindlessDesc request, std::string_view filter,
                            bool checkCapacity, AdapterId* selected = nullptr,
                            const Surface* surface = nullptr)
        {
            auto candidates =
                Take(instance.EnumerateAdapters({.surface = surface, .bindless = request}));
            for (const auto& candidate : candidates)
            {
                if (std::string_view(candidate.adapter.name).find(filter) == std::string_view::npos)
                {
                    continue;
                }
                for (const auto& reason : candidate.rejectionReasons)
                {
                    std::cout << candidate.adapter.name << " rejected: " << reason << '\n';
                }
                if (!candidate.rejectionReasons.empty())
                {
                    continue;
                }
                if (checkCapacity)
                {
                    constexpr auto excessive = std::numeric_limits<uint32_t>::max();
                    const auto rejected = Take<AdapterRejection>(instance.CreateDevice(
                        candidate.id, {.bindless = BindlessDesc{excessive, excessive}}));
                    Require(!rejected.reasons.empty(),
                            "device creation failed to recheck bindless limits");
                }
                auto device = Take(instance.CreateDevice(
                    candidate.id, {.presentation = surface, .bindless = request}));
                if (selected)
                {
                    *selected = candidate.id;
                }
                const auto info = device.GetBindlessInfo();
                const auto strategy = instance.GetBackendKind() == BackendKind::Vulkan
                                          ? BindlessStrategy::VulkanMutableV1
                                          : BindlessStrategy::D3d12DirectV1;
                Require(info && info->strategy == strategy &&
                            info->resourceCapacity == request.resourceCapacity &&
                            info->samplerCapacity == request.samplerCapacity,
                        "enabled device did not report the requested bindless storage");
                std::cout << "Adapter " << candidate.adapter.name << ", resource slots "
                          << info->resourceCapacity << ", sampler slots " << info->samplerCapacity
                          << ", storage alignment " << info->storageOffsetAlignmentBytes
                          << ", constant alignment " << info->constantOffsetAlignmentBytes << '\n';
                const auto& adapter = device.GetAdapterInfo();
                if (adapter.deviceUuid)
                {
                    std::cout << "uuid=" << FormatAdapterUuid(*adapter.deviceUuid) << '\n';
                }
                if (adapter.deviceLuid)
                {
                    std::cout << "luid=" << FormatAdapterLuid(*adapter.deviceLuid) << '\n';
                }
                if (adapter.driver)
                {
                    std::cout << "driver=" << adapter.driver->name << ' ' << adapter.driver->info
                              << '\n';
                }
                for (const auto& detail : adapter.backendDetails)
                {
                    std::cout << detail.key << '=' << detail.value << '\n';
                }
                return device;
            }
            throw AdapterUnavailable("No matching adapter satisfies the RHI bindless request");
        }

        struct Scene
        {
            Scene(Device& device, const Fixture& fixture)
                : input(
                      Take(device.CreateBuffer({kUploadSize, MemoryUsage::Dynamic,
                                                BufferUsage::CopySource | BufferUsage::ShaderRead |
                                                    BufferUsage::ConstantBuffer,
                                                "probe inputs"}))),
                  output(Take(
                      device.CreateBuffer({kOutputSize, MemoryUsage::GpuOnly,
                                           BufferUsage::CopySource | BufferUsage::CopyDestination |
                                               BufferUsage::ShaderReadWrite,
                                           "probe output"}))),
                  readback(Take(device.CreateReadbackBuffer(kOutputSize))),
                  samplerA(Take(device.GetBuiltinSampler(BuiltinSampler::PointClamp))),
                  samplerB(Take(device.GetBuiltinSampler(BuiltinSampler::LinearClamp)))
            {
                Check(device.WriteBuffer(input.GetHandle(), 0, fixture.upload));
                Require(Take(device.GetBindlessIndex(samplerA)).GetValue() == 1 &&
                            Take(device.GetBindlessIndex(samplerB)).GetValue() == 2,
                        "incorrect built-in sampler slots");
                for (size_t index = 0; index < kTableViews.size(); ++index)
                {
                    const auto& view = kTableViews[index];
                    tables[index] = Take(device.CreateStructuredBufferSrv(
                        input.GetHandle(), {view.offset, view.size}, view.stride));
                    Require(Take(device.GetBindlessIndex(tables[index].GetHandle())).GetValue() ==
                                view.slot,
                            "incorrect table slot");
                }
                for (uint32_t index = 0; index < textures.size(); ++index)
                {
                    textures[index] = Take(device.CreateTexture(
                        {kTextureWidth, 1, TextureFormat::Rgba8Unorm,
                         TextureUsage::Sampled | TextureUsage::CopyDestination, "probe texture"}));
                    sampled[index] =
                        Take(device.CreateSampledTextureView(textures[index].GetHandle()));
                    Require(Take(device.GetBindlessIndex(sampled[index].GetHandle())).GetValue() ==
                                kFirstTextureSlot + index,
                            "incorrect sampled texture slot");
                }
                for (size_t index = 0; index < kRawInputViews.size(); ++index)
                {
                    const auto& view = kRawInputViews[index];
                    raw[index] = Take(
                        device.CreateRawBufferSrv(input.GetHandle(), {view.offset, view.size}));
                    Require(Take(device.GetBindlessIndex(raw[index].GetHandle())).GetValue() ==
                                view.slot,
                            "incorrect raw buffer slot");
                }
                for (size_t index = 0; index < kStructuredInputViews.size(); ++index)
                {
                    const auto& view = kStructuredInputViews[index];
                    structured[index] = Take(device.CreateStructuredBufferSrv(
                        input.GetHandle(), {view.offset, view.size}, view.stride));
                    Require(
                        Take(device.GetBindlessIndex(structured[index].GetHandle())).GetValue() ==
                            view.slot,
                        "incorrect structured buffer slot");
                }
                uav = Take(device.CreateStructuredBufferUav(
                    output.GetHandle(), {kOutputOffset, kLaneCount * sizeof(Record)},
                    sizeof(Record)));
                Require(Take(device.GetBindlessIndex(uav.GetHandle())).GetValue() == kOutputSlot,
                        "incorrect output slot");
            }

            void RewriteSlots(Device& device, Capacity capacity)
            {
                const auto retiredTexture = sampled[0].GetHandle();
                const auto textureIndex = Take(device.GetBindlessIndex(retiredTexture)).GetValue();
                const auto rawIndex = Take(device.GetBindlessIndex(raw[0].GetHandle())).GetValue();
                const auto inputView = kRawInputViews.front();
                sampled[0].Reset();
                auto replacement = Take(device.CreateRawBufferSrv(
                    input.GetHandle(), {inputView.offset, inputView.size}));
                Require(
                    Take(device.GetBindlessIndex(replacement.GetHandle())).GetValue() ==
                            textureIndex &&
                        std::holds_alternative<RhiError>(device.GetBindlessIndex(retiredTexture)),
                    "sampled texture slot was not reused by a fresh buffer view");
                // Assigning the replacement retires the original raw slot so the sampled view can use it.
                raw[0] = std::move(replacement);
                sampled[0] = Take(device.CreateSampledTextureView(textures[0].GetHandle()));
                Require(Take(device.GetBindlessIndex(sampled[0].GetHandle())).GetValue() ==
                            rawIndex,
                        "raw slot was not reused by the sampled view");
                if (capacity.samplers > 3)
                {
                    repeat = Take(device.AcquireSampler({.addressU = SamplerAddress::Repeat}));
                    samplerA = repeat.GetHandle();
                }
                const std::array material{rawIndex,
                                          Take(device.GetBindlessIndex(samplerA)).GetValue(),
                                          textureIndex, kStructuredInputViews.front().slot};
                Check(device.WriteBuffer(input.GetHandle(), kMaterialTableView.offset,
                                         std::as_bytes(std::span(material))));
                std::cout << "Reused sampled texture slot " << textureIndex
                          << " as a raw buffer view\n";
            }

            ReadbackRecord RecordDispatch(Queue& queue, CommandList& list, ComputeDispatch& compute,
                                          const Fixture& fixture)
            {
                for (uint32_t index = 0; index < textures.size(); ++index)
                {
                    const auto image = textures[index].GetHandle();
                    Check(list.Barrier(image, {ImageLayout::Undefined,
                                               ImageLayout::CopyDestination,
                                               {PipelineStage::None, Access::None},
                                               kCopyWrite}));
                    Check(list.CopyBufferToTexture(
                        input.GetHandle(), image,
                        {kTextureOffset + index * kViewAlignment, kTextureRowPitch}));
                    const AccessScope sample{index == 0 ? PipelineStage::VertexShader
                                                        : PipelineStage::FragmentShader,
                                             Access::ShaderRead};
                    Check(list.Barrier(image, {ImageLayout::CopyDestination,
                                               ImageLayout::ShaderReadOnly, kCopyWrite, sample}));
                    Check(list.Barrier(image, {ImageLayout::ShaderReadOnly,
                                               ImageLayout::ShaderReadOnly, sample, kShaderRead}));
                }
                Check(list.CopyBuffer(input.GetHandle(), output.GetHandle(),
                                      {kOutputInitializer, 0, kOutputSize}));
                Check(list.Barrier(input.GetHandle(), kCopyRead, kShaderRead));
                Check(list.Barrier(input.GetHandle(), kShaderRead, kConstantRead));
                Check(list.Barrier(output.GetHandle(), kCopyWrite, kShaderWrite));
                const std::array<DescriptorReference, 11> descriptors{tables[0].GetHandle(),
                                                                      tables[1].GetHandle(),
                                                                      sampled[0].GetHandle(),
                                                                      sampled[1].GetHandle(),
                                                                      raw[0].GetHandle(),
                                                                      raw[1].GetHandle(),
                                                                      structured[0].GetHandle(),
                                                                      structured[1].GetHandle(),
                                                                      uav.GetHandle(),
                                                                      samplerA,
                                                                      samplerB};
                const auto push = std::as_bytes(std::span(fixture.push))
                                      .first(probeShader::kDefaultComputePushSizeBytes);
                const BindingArguments arguments{
                    PassConstants{input.GetHandle(), kPassOffset, kPassSize}, push, descriptors};
                Check(detail::BindingAccess::RecordCompute(list, arguments, kProbeLayout));
                compute.Dispatch(queue);
                Check(list.Barrier(output.GetHandle(), kShaderWrite, kShaderWrite));
                Check(detail::BindingAccess::RecordCompute(list, arguments, kProbeLayout));
                compute.Dispatch(queue);
                Check(list.Barrier(output.GetHandle(), kShaderWrite, kCopyRead));
                auto copied = Take(list.CopyBufferToReadback(
                    output.GetHandle(), readback.GetHandle(), {0, 0, kOutputSize}));
                Check(list.Barrier(readback.GetHandle(), kCopyWrite, kHostRead));
                return copied;
            }

            OwnedBuffer input;
            OwnedBuffer output;
            OwnedBuffer readback;
            std::array<OwnedTexture, 2> textures;
            std::array<OwnedDescriptor<DescriptorKind::SampledTexture>, 2> sampled;
            std::array<OwnedDescriptor<DescriptorKind::StructuredBufferSrv>, 2> tables;
            std::array<OwnedDescriptor<DescriptorKind::RawBufferSrv>, 2> raw;
            std::array<OwnedDescriptor<DescriptorKind::StructuredBufferSrv>, 2> structured;
            OwnedDescriptor<DescriptorKind::StructuredBufferUav> uav;
            SamplerLease repeat;
            SamplerHandle samplerA;
            SamplerHandle samplerB;
        };

        std::vector<std::byte> Readback(Device& device, Scene& scene, ComputeDispatch& compute,
                                        const Fixture& fixture)
        {
            auto& queue = device.GetGraphicsQueue();
            auto list = Take(queue.Begin());
            const auto record = scene.RecordDispatch(queue, list, compute, fixture);
            const auto point = Take(queue.Submit(std::move(list)));
            Require(Take(queue.Wait(point, kWaitNs)) == CompletionStatus::Completed,
                    "readback did not complete");
            const auto mapped = Take(device.MapReadback(scene.readback.GetHandle(), record));
            return {mapped.GetBytes().begin(), mapped.GetBytes().end()};
        }
    }

    void ComputeDispatch::Dispatch(Queue& queue)
    {
        tests::Require(detail::RhiTestAccess::BindPipeline(queue, m_Pipeline.GetHandle()),
                       "compute pipeline failed to resolve");
        RecordTestDispatch(queue);
    }

#ifdef ORIGO_BINDLESS_WRITE_BUFFER_PROBE
    void RunGatedWriteBuffer(const std::filesystem::path& artifact)
    {
        auto instance = Take(Instance::Create({GetProbeBackend()}));
        auto device = CreateDevice(instance, {8, 3}, {}, false);
        shader::tests::CheckWriteBuffer(
            device, artifact,
            [](Device& owner, CommandList list, BufferHandle readback,
               OwnedComputePipeline& pipeline, const BindingArguments& bindings)
            {
                auto& queue = owner.GetGraphicsQueue();
                const auto existing =
                    detail::RhiTestAccess::PipelineCount<ComputePipelineHandle>(queue);
                const auto handle = pipeline.GetHandle();
                ObservePipelineDestruction(queue, {}, handle);
                auto gate = BlockQueue(owner, readback);
                const auto submitted = Take(queue.Submit(std::move(list)));
                Require(Take(queue.Query(submitted)) == CompletionStatus::Pending,
                        "WriteBuffer submission bypassed the queue gate");
                pipeline.Reset();
                auto next = Take(queue.Begin());
                const auto rejected = next.Dispatch(handle, bindings, {1, 1, 1});
                Require(rejected && rejected->kind == RhiErrorKind::InvalidUsage,
                        "retired WriteBuffer pipeline accepted new work");
                Take(queue.Cancel(std::move(next)));
                Require(detail::RhiTestAccess::PipelineCount<ComputePipelineHandle>(queue) ==
                                existing &&
                            NativePipelineDestructions() == std::array{0u, 0u},
                        "destroyed a pending WriteBuffer pipeline");
                gate->Release();
                Require(Take(queue.Wait(submitted, kWaitNs)) == CompletionStatus::Completed,
                        "gated WriteBuffer submission timed out");
                Require(detail::RhiTestAccess::PipelineCount<ComputePipelineHandle>(queue) ==
                                existing - 1 &&
                            NativePipelineDestructions() == std::array{0u, 1u},
                        "expected one completed WriteBuffer pipeline destruction");
                std::cout << "WriteBuffer Boosted: pending after Reset, native destructions 0 -> 1 "
                             "after completion\n";
            });
        Check(std::move(device).Shutdown());
    }
#endif

    void RunPipelineBindingsProbe(std::span<const std::byte> bytes, std::string_view adapterFilter)
    {
        constexpr BindlessDesc bindings{12, 3};
        auto instance = Take(Instance::Create({GetProbeBackend()}));
        auto device = CreateDevice(instance, bindings, adapterFilter, false);
        CheckPipelineBindings(device, bytes);
        Check(std::move(device).Shutdown());
    }

    void RunDrawBindingReplacementProbe(std::span<const std::byte> bytes,
                                        std::string_view adapterFilter)
    {
        constexpr Extent2D extent{320, 180};
        const auto module = GetModuleHandleW(nullptr);
        const auto window =
            CreateWindowExW(0, L"STATIC", L"Origo Draw binding replacement", WS_POPUP, 0, 0,
                            extent.width, extent.height, nullptr, nullptr, module, nullptr);
        Require(window, std::format("CreateWindowExW failed: {}", GetLastError()));
        const std::unique_ptr<std::remove_pointer_t<HWND>, decltype(&DestroyWindow)> owner(
            window, DestroyWindow);
        auto instance =
            Take(Instance::Create({.backend = GetProbeBackend(), .presentation = true}));
        auto surface = Take(Surface::Create(instance, {window, module}));
        auto device = CreateDevice(instance, {4, 3}, adapterFilter, false, nullptr, &surface);
        auto swapchain =
            Take(Swapchain::Create(device, device.GetGraphicsQueue(), surface, {.extent = extent}));
        CheckDrawBindingReplacement(device, swapchain, bytes);
        Check(std::move(swapchain).Shutdown());
        Check(std::move(device).Shutdown());
    }

    void RunDrawProbe(std::span<const std::byte> bytes, std::string_view adapterFilter,
                      DrawProbeCase probe)
    {
        constexpr BindlessDesc bindings{2, 3};
        auto instance = Take(Instance::Create({GetProbeBackend()}));
        AdapterId selected;
        auto device = CreateDevice(instance, bindings, adapterFilter, false, &selected);
        switch (probe)
        {
        case DrawProbeCase::VertexCounts:
            CheckDrawVertexCounts(device, bytes);
            break;
        case DrawProbeCase::ColorAttachmentLifetime:
            CheckColorAttachmentLifetime(device, bytes);
            break;
        case DrawProbeCase::SystemValues:
            CheckDrawSystemValues(device, bytes);
            break;
        case DrawProbeCase::VertexPulling:
            CheckVertexPulling(device, bytes);
            break;
        case DrawProbeCase::ReverseZ:
            CheckReverseZ(device, bytes);
            break;
        case DrawProbeCase::DualStageSampling:
            CheckDualStageSampling(device, bytes);
            break;
        case DrawProbeCase::DepthAttachments:
        {
            CheckDepthDraw(device, bytes);
            auto plain = Take(instance.CreateDevice(selected, {}));
            CheckDepthClear(plain);
            Check(std::move(plain).Shutdown());
            break;
        }
        case DrawProbeCase::DepthAttachmentRollback:
            CheckDepthAttachmentRollback(device);
            break;
        }
        Check(std::move(device).Shutdown());
    }

    void RunGeneratedVerticesProbe(std::span<const std::byte> producer,
                                   std::span<const std::byte> consumer,
                                   std::string_view adapterFilter)
    {
        constexpr BindlessDesc bindings{3, 3};
        auto instance = Take(Instance::Create({GetProbeBackend()}));
        auto device = CreateDevice(instance, bindings, adapterFilter, false);
        CheckGeneratedVertices(device, producer, consumer);
        Check(std::move(device).Shutdown());
    }

    std::vector<std::byte> RunBindlessContainerProbe(std::span<const std::byte> bytes,
                                                     const Fixture& fixture, Capacity capacity,
                                                     std::string_view adapterFilter,
                                                     const std::filesystem::path& pipelineArtifact)
    {
        const auto opened = shader::ShaderContainer::Open(bytes);
        if (const auto* error = std::get_if<shader::ContainerError>(&opened))
        {
            throw std::runtime_error(std::string(shader::DescribeContainerError(*error)));
        }
        const auto& container = std::get<shader::ShaderContainer>(opened);
        auto instance = Take(Instance::Create({GetProbeBackend()}));
        for (const auto& detail : instance.GetBackendDetails())
        {
            std::cout << detail.key << '=' << detail.value << '\n';
        }
        const BindlessDesc request{capacity.resources, capacity.samplers};
        std::vector<std::byte> expected;
        {
            auto device = CreateDevice(instance, request, adapterFilter, true);
            auto compute = OpenCompute(device, container);
            CheckPipelineCreation(device, pipelineArtifact);
            {
                Scene scene(device, fixture);
                expected = Readback(device, scene, *compute, fixture);
                scene.RewriteSlots(device, capacity);
                Require(Readback(device, scene, *compute, fixture) == expected,
                        "readback changed after cross-type reuse and command storage reset");
            }
            compute.reset();
            Check(std::move(device).Shutdown());
        }
        for (const bool submitOld : {true, false})
        {
            auto device = CreateDevice(instance, {11, 3}, adapterFilter, false);
            auto compute = OpenCompute(device, container);
            if (submitOld)
            {
                CheckIndependentBindings(device, *compute, fixture);
            }
            CheckVersionReplacement(device, *compute, fixture, submitOld);
            compute.reset();
            Check(std::move(device).Shutdown());
        }

        auto device = CreateDevice(instance, request, adapterFilter, false);
        auto compute = OpenCompute(device, container);
        auto scene = std::make_unique<Scene>(device, fixture);
        auto gate = BlockQueue(device, scene->readback.GetHandle());
        auto& queue = device.GetGraphicsQueue();
        auto list = Take(queue.Begin());
        static_cast<void>(scene->RecordDispatch(queue, list, *compute, fixture));
        const auto point = Take(queue.Submit(std::move(list)));
        Require(Take(queue.Query(point)) == CompletionStatus::Pending,
                "queue gate did not keep the dispatch in flight");
        const auto fault = detail::RhiTestAccess::MarkCompletionUnknown(device);
        scene.reset();
        compute.reset();
        tests::RequireShutdownError(device, fault, point.GetValue(), 0);
        Require(gate->Finish(point.GetValue()) == expected,
                "retained native work returned different bytes after shutdown");
        std::cout << "Gated dispatch completed after quarantine with identical readback\n";
        return expected;
    }
}
