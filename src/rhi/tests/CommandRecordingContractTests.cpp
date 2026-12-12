#include "BindlessContractSupport.h"
#include "BindingArguments.h"
#include "RhiTestAccess.h"

#include <origo/core/Require.h>

#include <limits>
#include <tuple>

namespace origo::rhi::tests
{
    namespace
    {
        using detail::BindingAccess;

        void CheckDispatchArguments()
        {
            fake::Gpu gpu;
            gpu.computeLimits.groupCount = {17, 11, 3};
            {
                auto instance = fake::CreateInstance(gpu);
                auto device = CreateBindlessDevice(instance, {5, 3});
                auto shader = FakeShader(ShaderStage::Compute);
                shader.passSizeBytes = 16;
                shader.pushSizeBytes = 4;
                auto pipeline = Take(device.CreateComputePipeline({shader, {1, 1, 1}}));
                auto constants = MakeDynamic(device);
                auto data = Take(
                    device.CreateBuffer({256, MemoryUsage::GpuOnly,
                                         BufferUsage::ShaderRead | BufferUsage::ShaderReadWrite}));
                auto srv = Take(device.CreateStructuredBufferSrv(data.GetHandle(), {0, 256}, 4));
                auto uav = Take(device.CreateStructuredBufferUav(data.GetHandle(), {0, 256}, 4));
                const std::array<DescriptorReference, 1> output{uav.GetHandle()};
                const std::array<DescriptorReference, 2> alias{uav.GetHandle(), srv.GetHandle()};
                const BindingArguments good{PassConstants{constants.GetHandle(), 0, 256}, kBytes,
                                            output};
                auto target = Take(device.CreateTexture({4, 4}));
                auto& queue = device.GetGraphicsQueue();
                auto list = Take(queue.Begin());
                const auto handle = pipeline.GetHandle();
                const auto reject =
                    [&](const BindingArguments& bindings, std::array<uint32_t, 3> size)
                {
                    const auto before = gpu.calls.size();
                    RequireKind(list.Dispatch(handle, bindings, size), RhiErrorKind::InvalidUsage);
                    core::Require(gpu.calls.size() == before && gpu.dispatches.empty(),
                                  "rejected dispatch reached native recording");
                };
                constexpr std::array<uint32_t, 3> boundary{17, 11, 3};
                for (size_t axis = 0; axis < boundary.size(); ++axis)
                {
                    auto invalid = boundary;
                    invalid[axis] = 0;
                    reject(good, invalid);
                    invalid[axis] = boundary[axis] + 1;
                    reject(good, invalid);
                }
                auto bad = good;
                bad.constants.reset();
                reject(bad, boundary);
                bad = good;
                bad.constants->sizeBytes = 128;
                reject(bad, boundary);
                bad = good;
                bad.push = {};
                reject(bad, boundary);
                bad = good;
                bad.descriptors = alias;
                reject(bad, boundary);
                Check(list.BeginRendering(target.GetHandle(), {}));
                reject(good, boundary);
                Check(list.EndRendering());
                srv.Reset();
                core::Require(gpu.live.descriptors == 3,
                              "failed dispatch retained its unused view");
                Check(list.Dispatch(handle, good, boundary));
                core::Require(gpu.dispatches == std::vector{boundary} && gpu.bindings.size() == 1 &&
                                  CallIndex(gpu, Operation::RecordBindings) <
                                      CallIndex(gpu, Operation::Dispatch),
                              "dispatch changed group counts or did not bind parameters first");
                pipeline.Reset();
                const auto point = Take(queue.Submit(std::move(list)));
                core::Require(Take(queue.Query(point)) == CompletionStatus::Pending &&
                                  gpu.live.pipelines == 1,
                              "in-flight dispatch lost its pipeline");
                gpu.Complete(point.GetValue());
                core::Require(Take(queue.Query(point)) == CompletionStatus::Completed &&
                                  gpu.live.pipelines == 0,
                              "completion did not collect the retired pipeline");
            }
            RequireClean(gpu);
        }

        void CheckDrawArguments()
        {
            fake::Gpu gpu;
            {
                constexpr uint32_t kSize = 4;
                constexpr auto invalid = RhiErrorKind::InvalidUsage;
                constexpr DrawArguments draw{.firstVertex = UINT32_MAX,
                                             .vertexCount = 1,
                                             .firstInstance = UINT32_MAX,
                                             .viewport = {0, 0, kSize, kSize},
                                             .scissor = {0, 0, kSize, kSize}};
                auto instance = fake::CreateInstance(gpu);
                auto device = CreateBindlessDevice(instance, {4, 4});
                auto pipeline = Take(
                    device.CreateGraphicsPipeline({.vertex = FakeShader(ShaderStage::Vertex),
                                                   .fragment = FakeShader(ShaderStage::Fragment),
                                                   .colorBlend = ColorBlendMode::Alpha}));
                auto mismatched = Take(device.CreateGraphicsPipeline(
                    {FakeShader(ShaderStage::Vertex), FakeShader(ShaderStage::Fragment),
                     TextureFormat::Bgra8Unorm}));
                auto compute = Take(
                    device.CreateComputePipeline({FakeShader(ShaderStage::Compute), {1, 1, 1}}));
                auto target = Take(
                    device.CreateTexture({kSize, kSize, TextureFormat::Rgba8Unorm,
                                          TextureUsage::ColorAttachment | TextureUsage::Sampled}));
                auto output = Take(
                    device.CreateBuffer({4, MemoryUsage::GpuOnly, BufferUsage::ShaderReadWrite}));
                auto sampled = Take(device.CreateSampledTextureView(target.GetHandle()));
                auto uav = Take(device.CreateStructuredBufferUav(output.GetHandle(), {0, 4}, 4));
                const std::array<DescriptorReference, 1> sampleBindings{sampled.GetHandle()};
                const std::array<DescriptorReference, 1> uavBindings{uav.GetHandle()};
                const auto color = target.GetHandle();
                auto& queue = device.GetGraphicsQueue();
                auto list = Take(queue.Begin());
                const auto handle = pipeline.GetHandle();
                const auto reject = [&](GraphicsPipelineHandle requested,
                                        const BindingArguments& bindings,
                                        const DrawArguments& arguments)
                {
                    const auto before = gpu.calls.size();
                    RequireKind(list.Draw(requested, bindings, arguments), invalid);
                    core::Require(gpu.calls.size() == before && gpu.draws.empty(),
                                  "rejected Draw reached native recording");
                };
                reject(handle, {}, draw);
                Check(list.BeginRendering(RenderingDesc{TextureAttachment{color, {}},
                                                        {.load = AttachmentLoadOp::Discard}}));
                reject(handle, {}, draw);
                Check(list.EndRendering());
                Check(list.BeginRendering(color, {}));
                reject({}, {}, draw);
                reject(mismatched.GetHandle(), {}, draw);
                reject(handle, {.descriptors = sampleBindings}, draw);
                reject(handle, {.descriptors = uavBindings}, draw);
                const auto rejectArguments = [&](auto change)
                {
                    auto arguments = draw;
                    change(arguments);
                    reject(handle, {}, arguments);
                };
                rejectArguments([](auto& args) { args.vertexCount = 0; });
                rejectArguments([](auto& args) { args.vertexCount = 2; });
                rejectArguments([](auto& args) { args.instanceCount = 0; });
                rejectArguments([](auto& args) { args.instanceCount = 2; });
                rejectArguments([](auto& args) { args.viewport.height = 0; });
                rejectArguments([](auto& args) { args.viewport.x = -1; });
                rejectArguments([](auto& args)
                                { args.viewport.width = std::numeric_limits<float>::infinity(); });
                rejectArguments([](auto& args)
                                { args.viewport.y = std::numeric_limits<float>::quiet_NaN(); });
                rejectArguments(
                    [](auto& args)
                    {
                        args.viewport.x = kSize;
                        args.viewport.width = std::numeric_limits<float>::epsilon();
                    });
                rejectArguments([](auto& args) { args.scissor = {1, 0, UINT32_MAX, kSize}; });
                rejectArguments([](auto& args) { args.scissor.width = 0; });
                RequireKind(list.Dispatch(compute.GetHandle(), {}, {1, 1, 1}), invalid);

                target.Reset();
                sampled.Reset();
                Check(list.Draw(handle, {}, draw));
                const auto& recorded = gpu.draws.back();
                core::Require(recorded.firstVertex == UINT32_MAX && recorded.vertexCount == 1 &&
                                  recorded.firstInstance == UINT32_MAX &&
                                  recorded.instanceCount == 1,
                              "the native draw did not receive the original range");
                Check(list.EndRendering());
                RequireKind(list.BeginRendering(color, {}), invalid);
                RequireKind(
                    list.Barrier(color, {ImageLayout::ColorAttachment,
                                         ImageLayout::ShaderReadOnly,
                                         {PipelineStage::ColorAttachmentOutput,
                                          Access::ColorAttachmentWrite},
                                         {PipelineStage::FragmentShader, Access::ShaderRead}}),
                    invalid);
                pipeline.Reset();
                const auto point = Take(queue.Submit(std::move(list)));
                core::Require(gpu.live.textures == 1 && gpu.live.pipelines == 3,
                              "active color attachment or pipeline was released before completion");
                gpu.Complete(point.GetValue());
                Take(queue.Query(point));
                core::Require(gpu.live.textures == 0 && gpu.live.pipelines == 2,
                              "retired color attachment or pipeline survived completion");
            }
            RequireClean(gpu);
        }

        void CheckTextureLayouts(bool graphics)
        {
            fake::Gpu gpu;
            {
                constexpr auto color = ImageLayout::ColorAttachment;
                constexpr auto sampled = ImageLayout::ShaderReadOnly;
                constexpr AccessScope colorWrite{PipelineStage::ColorAttachmentOutput,
                                                 Access::ColorAttachmentWrite};
                const AccessScope shaderRead{graphics ? PipelineStage::FragmentShader
                                                      : PipelineStage::ComputeShader,
                                             Access::ShaderRead};
                constexpr AccessScope copyWrite{PipelineStage::Copy, Access::CopyWrite};
                constexpr AccessScope copyRead{PipelineStage::Copy, Access::CopyRead};
                const TextureDesc desc{4, 4, TextureFormat::Rgba8Unorm,
                                       TextureUsage::ColorAttachment | TextureUsage::Sampled |
                                           TextureUsage::CopySource |
                                           TextureUsage::CopyDestination};
                auto instance = fake::CreateInstance(gpu);
                auto device = CreateBindlessDevice(instance, {4, 4});
                auto compute = Take(
                    device.CreateComputePipeline({FakeShader(ShaderStage::Compute), {1, 1, 1}}));
                auto raster = Take(device.CreateGraphicsPipeline(
                    {FakeShader(ShaderStage::Vertex), FakeShader(ShaderStage::Fragment)}));
                auto texture = Take(device.CreateTexture(desc));
                auto view = Take(device.CreateSampledTextureView(texture.GetHandle()));
                auto alias = Take(device.CreateSampledTextureView(texture.GetHandle()));
                auto other = Take(device.CreateTexture({desc.width, desc.height}));
                auto extra = Take(device.CreateTexture(desc));
                auto extraView = Take(device.CreateSampledTextureView(extra.GetHandle()));
                const auto footprint = Take(device.GetCopyFootprint(desc));
                auto upload = Take(device.CreateBuffer(
                    {footprint.sizeBytes, MemoryUsage::Upload, BufferUsage::CopySource}));
                auto readback = Take(device.CreateReadbackBuffer(footprint.sizeBytes));
                const BufferImageLayout layout{0, footprint.rowPitchBytes};
                const std::array<DescriptorReference, 1> reachable{view.GetHandle()};
                const BindingArguments arguments{.descriptors = reachable};
                const std::array<DescriptorReference, 2> invalid{view.GetHandle(), RawHandle{}};
                const std::array<DescriptorReference, 2> missingBarrier{extraView.GetHandle(),
                                                                        view.GetHandle()};
                const std::array<DescriptorReference, 2> aliased{extraView.GetHandle(),
                                                                 alias.GetHandle()};
                const auto target = texture.GetHandle();
                auto& queue = device.GetGraphicsQueue();
                const auto slot = [&](TextureHandle handle) -> const detail::TextureSlot&
                { return detail::RhiTestAccess::GetTextureSlot(device, handle); };
                const auto finish = [&](CommandList&& list)
                {
                    const auto submitted = Take(queue.Submit(std::move(list)));
                    gpu.Complete(submitted.GetValue());
                    core::Require(Take(queue.Query(submitted)) == CompletionStatus::Completed,
                                  "initial layout submission did not complete");
                };
                const auto establish = [&](const TextureTransition& transition)
                {
                    auto setup = Take(queue.Begin());
                    Check(setup.Barrier(target, transition));
                    finish(std::move(setup));
                };
                const auto state = [&]
                {
                    return std::tuple{detail::RhiTestAccess::GetRecordingState(queue),
                                      gpu.calls.size(), gpu.draws.size(), gpu.dispatches.size(),
                                      gpu.bindings.size()};
                };
                const auto reject = [&](std::string_view label, const auto& record)
                {
                    const auto before = state();
                    RequireKind(record(), RhiErrorKind::InvalidUsage);
                    core::Require(state() == before,
                                  std::format("{} changed the recording", label));
                };

                const DrawArguments draw{.vertexCount = 3,
                                         .viewport = {0, 0, static_cast<float>(desc.width),
                                                      static_cast<float>(desc.height)},
                                         .scissor = {0, 0, desc.width, desc.height}};
                const auto sample = [&](CommandList& list, const auto& exercise)
                {
                    if (graphics)
                    {
                        Check(list.Barrier(other.GetHandle(),
                                           {color, color, colorWrite, colorWrite}));
                        Check(list.BeginRendering(other.GetHandle(), {}));
                        exercise([&](const BindingArguments& bindings)
                                 { return list.Draw(raster.GetHandle(), bindings, draw); });
                        Check(list.EndRendering());
                    }
                    else
                    {
                        exercise(
                            [&](const BindingArguments& bindings)
                            { return list.Dispatch(compute.GetHandle(), bindings, {1, 1, 1}); });
                    }
                };
                const auto acceptSample = [&](const auto& use)
                {
                    const auto bindings = gpu.bindings.size();
                    const auto draws = gpu.draws.size();
                    const auto dispatches = gpu.dispatches.size();
                    Check(use(arguments));
                    core::Require(gpu.bindings.size() == bindings + 1 &&
                                      gpu.draws.size() == draws + static_cast<size_t>(graphics) &&
                                      gpu.dispatches.size() ==
                                          dispatches + static_cast<size_t>(!graphics) &&
                                      slot(target).pendingLayout == sampled,
                                  "sampling did not record the shader binding and command");
                };

                auto first = Take(queue.Begin());
                Check(first.Barrier(target, {ImageLayout::Undefined, color, {}, colorWrite}));
                Check(first.Barrier(extra.GetHandle(),
                                    {ImageLayout::Undefined, sampled, {}, shaderRead}));
                if (graphics)
                {
                    Check(first.Barrier(other.GetHandle(),
                                        {ImageLayout::Undefined, color, {}, colorWrite}));
                }
                finish(std::move(first));

                auto render = Take(queue.Begin());
                core::Require(!slot(target).pendingLayout && !slot(target).pending,
                              "a submitted layout remained in the next batch");
                sample(
                    render, [&](const auto& use)
                    { reject("invalid binding", [&] { return use({.descriptors = invalid}); }); });
                Check(render.BeginRendering(target, {}));
                if (graphics)
                {
                    reject("another view of the open attachment",
                           [&]
                           {
                               return render.Draw(raster.GetHandle(), {.descriptors = aliased},
                                                  draw);
                           });
                }
                Check(render.EndRendering());
                core::Require(slot(target).pendingLayout == color,
                              "EndRendering lost the color layout");
                sample(render,
                       [&](const auto& use)
                       {
                           reject("sampling a color target",
                                  [&] { return use({.descriptors = missingBarrier}); });
                       });
                core::Require(
                    !slot(extra.GetHandle()).pendingLayout && !slot(extra.GetHandle()).pending,
                    "failed binding left a layout or reference on a validated prefix view");
                const auto liveBeforeRelease = gpu.live;
                extraView.Reset();
                extra.Reset();
                core::Require(gpu.live.descriptors + 1 == liveBeforeRelease.descriptors &&
                                  gpu.live.textures + 1 == liveBeforeRelease.textures,
                              "failed binding kept a prefix view alive");
                reject(
                    "barrier from the wrong layout", [&]
                    { return render.Barrier(target, {sampled, color, shaderRead, colorWrite}); });
                Check(render.Barrier(target, {color, sampled, colorWrite, shaderRead}));
                sample(render, acceptSample);
                Take(queue.Cancel(std::move(render)));

                auto afterCancel = Take(queue.Begin());
                const auto reset = detail::RhiTestAccess::GetRecordingState(queue);
                core::Require(!slot(target).pendingLayout && !slot(target).pending &&
                                  reset.layouts.empty() && reset.references.empty(),
                              "cancel preserved layout or reference facts in a fresh list");
                Check(afterCancel.BeginRendering(target, {}));
                Check(afterCancel.EndRendering());
                Take(queue.Cancel(std::move(afterCancel)));

                const auto recordUse = [&](CommandList& list,
                                           ImageLayout use) -> std::optional<RhiError>
                {
                    if (use == color)
                    {
                        if (auto error = list.BeginRendering(target, {}))
                        {
                            return error;
                        }
                        return list.EndRendering();
                    }
                    if (use == ImageLayout::CopyDestination)
                    {
                        return list.CopyBufferToTexture(upload.GetHandle(), target, layout);
                    }
                    auto copied = list.CopyTextureToBuffer(target, readback.GetHandle(), layout);
                    if (const auto* error = std::get_if<RhiError>(&copied))
                    {
                        return *error;
                    }
                    return {};
                };
                constexpr std::array copies{std::pair{ImageLayout::CopyDestination, copyWrite},
                                            std::pair{ImageLayout::CopySource, copyRead}};
                auto lastLayout = color;
                auto lastAccess = colorWrite;
                for (const auto& [copyLayout, copyAccess] : copies)
                {
                    establish({lastLayout, copyLayout, lastAccess, copyAccess});
                    lastLayout = copyLayout;
                    lastAccess = copyAccess;
                    auto copy = Take(queue.Begin());
                    Check(recordUse(copy, copyLayout));
                    core::Require(slot(target).pendingLayout == copyLayout,
                                  "copy did not record the required layout");
                    sample(copy, [&](const auto& use)
                           { reject("sampling a copy resource", [&] { return use(arguments); }); });
                    Check(copy.Barrier(target, {copyLayout, sampled, copyAccess, shaderRead}));
                    sample(copy, acceptSample);
                    Take(queue.Cancel(std::move(copy)));
                }

                establish({lastLayout, sampled, lastAccess, shaderRead});
                for (const auto& [nextLayout, nextAccess] :
                     {std::pair{color, colorWrite}, copies[0], copies[1]})
                {
                    auto sampleFirst = Take(queue.Begin());
                    sample(sampleFirst, acceptSample);
                    reject("writing or copying a sampled texture",
                           [&] { return recordUse(sampleFirst, nextLayout); });
                    Check(
                        sampleFirst.Barrier(target, {sampled, nextLayout, shaderRead, nextAccess}));
                    const auto uses = gpu.CountCalls(Operation::RecordResource);
                    Check(recordUse(sampleFirst, nextLayout));
                    core::Require(gpu.CountCalls(Operation::RecordResource) ==
                                      uses + (nextLayout == color ? 1 : 2),
                                  "converted texture did not reach native clear or copy recording");
                    Take(queue.Cancel(std::move(sampleFirst)));
                }
            }
            RequireClean(gpu);
        }

        void CheckTextureSubresourceLayouts()
        {
            fake::Gpu gpu;
            {
                constexpr auto color = ImageLayout::ColorAttachment;
                constexpr auto copySource = ImageLayout::CopySource;
                constexpr auto copyDestination = ImageLayout::CopyDestination;
                constexpr AccessScope colorWrite{PipelineStage::ColorAttachmentOutput,
                                                 Access::ColorAttachmentWrite};
                constexpr AccessScope copyRead{PipelineStage::Copy, Access::CopyRead};
                constexpr AccessScope copyWrite{PipelineStage::Copy, Access::CopyWrite};
                constexpr TextureSubresourceRange firstLayer{0, 2, 0, 1};
                constexpr TextureSubresourceRange lastMip{1, 1, 1, 1};
                constexpr TextureSubresource selected{1, 1};
                auto instance = fake::CreateInstance(gpu);
                auto device = CreateDevice(instance);
                auto texture = Take(device.CreateTexture({.width = 4,
                                                          .height = 4,
                                                          .usage = TextureUsage::ColorAttachment |
                                                                   TextureUsage::CopySource |
                                                                   TextureUsage::CopyDestination,
                                                          .mipCount = 2,
                                                          .layerCount = 2}));
                const auto target = texture.GetHandle();
                const auto& slot = detail::RhiTestAccess::GetTextureSlot(device, target);
                auto& queue = device.GetGraphicsQueue();
                auto list = Take(queue.Begin());
                Check(list.Barrier(target, firstLayer,
                                   {ImageLayout::Undefined, color, {}, colorWrite}));
                Check(list.Barrier(target, lastMip,
                                   {ImageLayout::Undefined, copyDestination, {}, copyWrite}));

                const auto before = detail::RhiTestAccess::GetRecordingState(queue);
                const auto calls = gpu.calls.size();
                RequireKind(list.Barrier(target, {color, copySource, colorWrite, copyRead}),
                            RhiErrorKind::InvalidUsage);
                core::Require(detail::RhiTestAccess::GetRecordingState(queue) == before &&
                                  gpu.calls.size() == calls && gpu.textureBarriers.size() == 2 &&
                                  slot.PendingLayout({0, 0}) == color &&
                                  slot.PendingLayout({1, 0}) == color &&
                                  !slot.PendingLayout({0, 1}) &&
                                  slot.PendingLayout(selected) == copyDestination,
                              "a conflicting range must leave every mip and layer unchanged");

                const auto& recordedRange = gpu.textureBarriers.back().range;
                core::Require(
                    recordedRange.firstMip == selected.mip && recordedRange.mipCount == 1 &&
                        recordedRange.firstLayer == selected.layer && recordedRange.layerCount == 1,
                    "the nonzero mip and layer range did not reach the backend");
                Check(list.Barrier(target, firstLayer, {color, copySource, colorWrite, copyRead}));
                const TextureAttachment attachment{target, selected};
                RequireKind(list.BeginRendering(attachment, {}), RhiErrorKind::InvalidUsage);
                core::Require(gpu.renderings.empty(),
                              "the wrong attachment layout reached the backend");
                Check(
                    list.Barrier(target, lastMip, {copyDestination, color, copyWrite, colorWrite}));
                Check(list.BeginRendering(attachment, {}));
                Check(list.EndRendering());
                core::Require(
                    gpu.renderings.size() == 1 && gpu.renderings[0].colorSubresource == selected &&
                        slot.PendingLayout({0, 0}) == copySource &&
                        slot.PendingLayout({1, 0}) == copySource && !slot.PendingLayout({0, 1}) &&
                        slot.PendingLayout(selected) == color,
                    "rendering one mip and layer must leave the sibling layouts alone");
                Take(queue.Cancel(std::move(list)));
                core::Require(!slot.pending && !slot.PendingLayout({0, 0}) &&
                                  !slot.PendingLayout({1, 0}) && !slot.PendingLayout({0, 1}) &&
                                  !slot.PendingLayout(selected),
                              "cancelling the batch must release all pending subresource layouts");
            }
            RequireClean(gpu);
        }

        constexpr DrawArguments kDraw4x4{
            .vertexCount = 3, .viewport = {0, 0, 4, 4}, .scissor = {0, 0, 4, 4}};

        void CheckTextureSubresourceViews()
        {
            fake::Gpu gpu;
            {
                constexpr auto color = ImageLayout::ColorAttachment;
                constexpr auto sampled = ImageLayout::ShaderReadOnly;
                constexpr AccessScope colorWrite{PipelineStage::ColorAttachmentOutput,
                                                 Access::ColorAttachmentWrite};
                constexpr AccessScope shaderRead{PipelineStage::FragmentShader, Access::ShaderRead};
                TextureDesc desc{.width = 4,
                                 .height = 4,
                                 .usage = TextureUsage::ColorAttachment | TextureUsage::Sampled,
                                 .mipCount = 2};
                auto instance = fake::CreateInstance(gpu);
                auto device = CreateBindlessDevice(instance, {4, 4});
                auto pipeline = Take(device.CreateGraphicsPipeline(
                    {FakeShader(ShaderStage::Vertex), FakeShader(ShaderStage::Fragment)}));
                auto texture = Take(device.CreateTexture(desc));
                const auto target = texture.GetHandle();
                auto mip0 = Take(device.CreateSampledTextureView(target, 0, {}));
                auto mip1 = Take(device.CreateSampledTextureView(target, 1, {}));
                RequireKind(device.CreateSampledTextureView(target, desc.mipCount, {}),
                            RhiErrorKind::InvalidUsage);
                desc.layerCount = 2;
                auto layered = Take(device.CreateTexture(desc));
                RequireKind(device.CreateSampledTextureView(layered.GetHandle(), 1, {}),
                            RhiErrorKind::InvalidUsage);

                auto& queue = device.GetGraphicsQueue();
                auto list = Take(queue.Begin());
                Check(list.Barrier(target, {0, 1, 0, 1},
                                   {ImageLayout::Undefined, color, {}, colorWrite}));
                Check(list.Barrier(target, {1, 1, 0, 1},
                                   {ImageLayout::Undefined, sampled, {}, shaderRead}));
                Check(list.BeginRendering(TextureAttachment{target, {0, 0}}, {}));
                const auto state = detail::RhiTestAccess::GetRecordingState(queue);
                const auto calls = gpu.calls.size();
                const std::array<DescriptorReference, 1> alias{mip0.GetHandle()};
                const auto error =
                    list.Draw(pipeline.GetHandle(), {.descriptors = alias}, kDraw4x4);
                core::Require(
                    error && error->kind == RhiErrorKind::InvalidUsage &&
                        error->message ==
                            "graphics bindings cannot use the active attachment or a UAV" &&
                        detail::RhiTestAccess::GetRecordingState(queue) == state &&
                        gpu.calls.size() == calls && gpu.draws.empty(),
                    "sampling the active attachment mip must reject the alias before recording");
                const std::array<DescriptorReference, 1> disjoint{mip1.GetHandle()};
                Check(list.Draw(pipeline.GetHandle(), {.descriptors = disjoint}, kDraw4x4));
                const auto index = Take(device.GetBindlessIndex(mip1.GetHandle())).GetValue();
                const auto& slot = detail::RhiTestAccess::GetTextureSlot(device, target);
                core::Require(
                    gpu.draws.size() == 1 && gpu.bindings.size() == 1 &&
                        gpu.bindings[0].descriptors.size() == 1 &&
                        gpu.bindings[0].descriptors[0].index == index &&
                        slot.PendingLayout({0, 0}) == color &&
                        slot.PendingLayout({1, 0}) == sampled,
                    "sampling a different mip must preserve both layouts and bind the chosen view");
                Check(list.EndRendering());
                Take(queue.Cancel(std::move(list)));
            }
            RequireClean(gpu);
        }

        void CheckAttachmentOperations()
        {
            fake::Gpu gpu;
            {
                constexpr auto color = ImageLayout::ColorAttachment;
                constexpr auto depth = ImageLayout::DepthAttachment;
                constexpr AccessScope colorWrite{PipelineStage::ColorAttachmentOutput,
                                                 Access::ColorAttachmentWrite};
                constexpr AccessScope colorReadWrite{PipelineStage::ColorAttachmentOutput,
                                                     Access::ColorAttachmentReadWrite};
                constexpr AccessScope depthReadWrite{PipelineStage::DepthTests,
                                                     Access::DepthAttachmentReadWrite};
                constexpr std::array<float, 4> clearColor{0.25f, 0.5f, 0.0f, 1.0f};
                constexpr float clearDepth = 0.75f;
                auto instance = fake::CreateInstance(gpu);
                auto device = CreateBindlessDevice(instance);
                const auto pipeline = [&](ColorBlendMode blend)
                {
                    return Take(device.CreateGraphicsPipeline(
                        {.vertex = FakeShader(ShaderStage::Vertex),
                         .fragment = FakeShader(ShaderStage::Fragment),
                         .depthFormat = TextureFormat::D32Float,
                         .colorBlend = blend}));
                };
                const auto alpha = pipeline(ColorBlendMode::Alpha);
                const auto opaque = pipeline(ColorBlendMode::Opaque);
                auto texture = Take(device.CreateTexture({4, 4}));
                auto depthTexture =
                    Take(device.CreateTexture({.width = 8,
                                               .height = 8,
                                               .format = TextureFormat::D32Float,
                                               .usage = TextureUsage::DepthAttachment,
                                               .mipCount = 2,
                                               .layerCount = 2}));
                auto buffer = Take(
                    device.CreateBuffer({16, MemoryUsage::GpuOnly, BufferUsage::CopyDestination}));
                const TextureAttachment target{texture.GetHandle(), {}};
                const TextureAttachment depthTarget{depthTexture.GetHandle(), {1, 1}};
                constexpr TextureSubresourceRange depthRange{1, 1, 1, 1};
                auto& queue = device.GetGraphicsQueue();
                auto list = Take(queue.Begin());
                RequireKind(list.Barrier(buffer.GetHandle(), {}, colorReadWrite),
                            RhiErrorKind::InvalidUsage);
                RequireKind(list.Barrier(target.texture,
                                         {ImageLayout::Undefined,
                                          color,
                                          {},
                                          {PipelineStage::Copy, Access::ColorAttachmentReadWrite}}),
                            RhiErrorKind::InvalidUsage);
                RequireKind(
                    list.Barrier(
                        target.texture,
                        {ImageLayout::Undefined, ImageLayout::CopySource, {}, colorReadWrite}),
                    RhiErrorKind::InvalidUsage);
                core::Require(gpu.textureBarriers.empty() &&
                                  gpu.CountCalls(Operation::RecordResource) == 0,
                              "invalid color read/write scopes reached the backend");

                Check(
                    list.Barrier(target.texture, {ImageLayout::Undefined, color, {}, colorWrite}));
                Check(list.Barrier(depthTarget.texture, depthRange,
                                   {ImageLayout::Undefined, depth, {}, depthReadWrite}));
                Check(list.BeginRendering(
                    {target,
                     {.clearColor = clearColor},
                     DepthAttachment{.target = depthTarget, .clearDepth = clearDepth}}));
                Check(list.Draw(alpha.GetHandle(), {}, kDraw4x4));
                Check(list.EndRendering());

                Check(list.Barrier(target.texture, {color, color, colorWrite, colorReadWrite}));
                Check(list.Barrier(depthTarget.texture, depthRange,
                                   {depth, depth, depthReadWrite, depthReadWrite}));
                Check(list.BeginRendering(
                    {target,
                     {.load = AttachmentLoadOp::Load, .store = AttachmentStoreOp::Discard},
                     DepthAttachment{depthTarget, AttachmentLoadOp::Load}}));
                Check(list.Draw(alpha.GetHandle(), {}, kDraw4x4));
                Check(list.EndRendering());

                Check(list.Barrier(target.texture, {color, color, colorReadWrite, colorWrite}));
                Check(list.Barrier(depthTarget.texture, depthRange,
                                   {depth, depth, depthReadWrite, depthReadWrite}));
                Check(list.BeginRendering({target,
                                           {.load = AttachmentLoadOp::Discard},
                                           DepthAttachment{depthTarget, AttachmentLoadOp::Discard,
                                                           AttachmentStoreOp::Discard}}));
                const auto calls = gpu.calls.size();
                RequireKind(list.Draw(alpha.GetHandle(), {}, kDraw4x4), RhiErrorKind::InvalidUsage);
                core::Require(gpu.calls.size() == calls && gpu.draws.size() == 2,
                              "alpha blending on a discarded target reached the backend");
                Check(list.Draw(opaque.GetHandle(), {}, kDraw4x4));
                Check(list.EndRendering());

                const auto& transition = gpu.textureBarriers.at(2).transition;
                core::Require(
                    transition.before == color && transition.after == color &&
                        transition.source == colorWrite && transition.destination == colorReadWrite,
                    "the same-layout color read/write barrier changed before native recording");
                core::Require(
                    gpu.renderings.size() == 3 && gpu.draws.size() == 3 &&
                        gpu.boundColorBlends == std::vector{ColorBlendMode::Alpha,
                                                            ColorBlendMode::Alpha,
                                                            ColorBlendMode::Opaque},
                    "Clear, Load and Discard did not bind the expected graphics pipelines");
                const auto checkOps = [&](size_t index, AttachmentLoadOp load,
                                          AttachmentStoreOp colorStore,
                                          AttachmentStoreOp depthStore)
                {
                    const auto& rendering = gpu.renderings[index];
                    core::Require(
                        rendering.color.load == load && rendering.color.store == colorStore &&
                            rendering.depth &&
                            rendering.depth->subresource == depthTarget.subresource &&
                            rendering.depth->load == load && rendering.depth->store == depthStore,
                        "the backend did not receive the declared color and depth operations");
                };
                checkOps(0, AttachmentLoadOp::Clear, AttachmentStoreOp::Store,
                         AttachmentStoreOp::Store);
                checkOps(1, AttachmentLoadOp::Load, AttachmentStoreOp::Discard,
                         AttachmentStoreOp::Store);
                checkOps(2, AttachmentLoadOp::Discard, AttachmentStoreOp::Store,
                         AttachmentStoreOp::Discard);
                core::Require(gpu.renderings[0].color.clearColor == clearColor &&
                                  gpu.renderings[0].depth->clearDepth == clearDepth,
                              "the backend did not receive the declared clear values");
                Take(queue.Cancel(std::move(list)));
            }
            RequireClean(gpu);
        }

        void CheckShaderBarriers()
        {
            constexpr auto stages = PipelineStage::VertexShader | PipelineStage::FragmentShader;
            constexpr AccessScope sampled{stages, Access::ShaderRead};
            constexpr AccessScope constant{stages, Access::ConstantRead};
            constexpr AccessScope ordered{PipelineStage::ColorAttachmentOutput, Access::None};
            constexpr AccessScope colorWrite{PipelineStage::ColorAttachmentOutput,
                                             Access::ColorAttachmentWrite};
            constexpr AccessScope colorReadWrite{PipelineStage::ColorAttachmentOutput,
                                                 Access::ColorAttachmentReadWrite};
            constexpr AccessScope copyRead{PipelineStage::Copy, Access::CopyRead};
            constexpr AccessScope copy{PipelineStage::Copy, Access::CopyWrite};
            constexpr auto writable = ImageLayout::CopyDestination;
            constexpr auto readable = ImageLayout::ShaderReadOnly;
            fake::Gpu gpu;
            {
                auto instance = fake::CreateInstance(gpu);
                auto device = CreateBindlessDevice(instance);
                auto texture = Take(device.CreateTexture(
                    {2, 2, TextureFormat::Rgba8Unorm,
                     TextureUsage::Sampled | TextureUsage::CopyDestination |
                         TextureUsage::CopySource | TextureUsage::ColorAttachment}));
                auto buffer = Take(device.CreateBuffer(
                    {256, MemoryUsage::GpuOnly,
                     kShaderData | BufferUsage::ShaderReadWrite | BufferUsage::CopyDestination}));
                auto copyTexture = Take(device.CreateTexture(
                    {2, 2, TextureFormat::Rgba8Unorm, TextureUsage::CopyDestination}));
                auto copyBuffer = Take(
                    device.CreateBuffer({256, MemoryUsage::GpuOnly, BufferUsage::CopyDestination}));
                auto& queue = device.GetGraphicsQueue();
                const auto image = texture.GetHandle();
                const auto data = buffer.GetHandle();
                auto valid = Take(queue.Begin());
                Check(valid.Barrier(image, {ImageLayout::Undefined, writable, ordered, copy}));
                Check(valid.Barrier(image, {writable, readable, copy, sampled}));
                RequireKind(
                    valid.Barrier(image, {readable, writable, {stages, Access::None}, copy}),
                    RhiErrorKind::InvalidUsage);
                Check(valid.Barrier(image, {readable, readable, sampled, sampled}));
                Check(valid.Barrier(image, {readable, writable, sampled, copy}));
                Check(valid.Barrier(data, copy, sampled));
                Check(valid.Barrier(data, sampled, constant));
                Check(valid.Barrier(data, constant, copy));
                const auto recorded = gpu.CountCalls(Operation::RecordResource);
                core::Require(recorded == 7, "expected one native command per barrier");
                Take(queue.Cancel(std::move(valid)));

                auto list = Take(queue.Begin());
                for (const auto source : {colorWrite, colorReadWrite, copyRead, copy, sampled})
                {
                    RequireKind(
                        list.Barrier(image, {ImageLayout::Undefined, writable, source, copy}),
                        RhiErrorKind::InvalidUsage);
                }
                constexpr AccessScope invalid[] = {
                    {static_cast<PipelineStage>(1u << 31) | stages, Access::ShaderRead},
                    {PipelineStage::Copy | PipelineStage::FragmentShader, Access::ShaderRead},
                    {stages, Access::ShaderReadWrite},
                    {stages, Access::None},
                };
                for (const auto scope : invalid)
                {
                    RequireKind(list.Barrier(data, copy, scope), RhiErrorKind::InvalidUsage);
                    RequireKind(list.Barrier(data, scope, copy), RhiErrorKind::InvalidUsage);
                    RequireKind(list.Barrier(image, {writable, readable, copy, scope}),
                                RhiErrorKind::InvalidUsage);
                    RequireKind(
                        list.Barrier(image, {ImageLayout::Undefined, writable, scope, copy}),
                        RhiErrorKind::InvalidUsage);
                }
                RequireKind(list.Barrier(image, {writable, readable, copy, constant}),
                            RhiErrorKind::InvalidUsage);
                RequireKind(list.Barrier(image, {writable, writable, copy, sampled}),
                            RhiErrorKind::InvalidUsage);
                RequireKind(
                    list.Barrier(copyTexture.GetHandle(), {writable, readable, copy, sampled}),
                    RhiErrorKind::InvalidUsage);
                for (const auto scope : {sampled, constant})
                {
                    RequireKind(list.Barrier(copyBuffer.GetHandle(), copy, scope),
                                RhiErrorKind::InvalidUsage);
                }
                core::Require(gpu.CountCalls(Operation::RecordResource) == recorded,
                              "a rejected barrier reached native recording");

                // Releasing the owners during recording exposes any leaked batch references.
                copyTexture.Reset();
                copyBuffer.Reset();
                texture.Reset();
                buffer.Reset();
                core::Require(gpu.live.textures == 0 && gpu.live.buffers == 0,
                              "a rejected barrier retained a resource");
                Take(queue.Cancel(std::move(list)));
            }
            RequireClean(gpu);
        }

        void CheckBindingArguments()
        {
            fake::Gpu gpu;
            {
                auto instance = fake::CreateInstance(gpu);
                auto device = CreateBindlessDevice(instance, {7, 5});
                auto dataA = MakeDynamic(device);
                auto dataB = MakeDynamic(device);
                auto passA = MakeDynamic(device);
                auto passB = MakeDynamic(device);
                auto viewA = Take(device.CreateRawBufferSrv(dataA.GetHandle(), kView));
                auto viewB = Take(device.CreateRawBufferSrv(dataB.GetHandle(), kView));
                auto sink =
                    Take(device.CreateBuffer({1024, rhi::MemoryUsage::GpuOnly,
                                              kShaderData | rhi::BufferUsage::ShaderReadWrite}));
                auto uav = Take(device.CreateStructuredBufferUav(sink.GetHandle(), kView, 16));
                auto srv = Take(device.CreateStructuredBufferSrv(sink.GetHandle(), kView, 16));
                auto texture = Take(device.CreateTexture(
                    {4, 4, rhi::TextureFormat::Rgba8Unorm,
                     rhi::TextureUsage::Sampled | rhi::TextureUsage::CopyDestination}));
                auto sampled = Take(device.CreateSampledTextureView(texture.GetHandle()));
                auto& queue = device.GetGraphicsQueue();
                auto list = Take(queue.Begin());

                std::array<std::byte, shader::bindless::kPushDataSizeBytes> pushA;
                pushA.fill(std::byte{0xAA});
                std::array<DescriptorReference, 2> first{viewA.GetHandle(), viewA.GetHandle()};
                constexpr detail::BindingRequirements requirements{8, 4};
                Check(BindingAccess::RecordCompute(
                    list, {PassConstants{passA.GetHandle(), 0, 256}, pushA, first}, requirements));
                pushA.fill(std::byte{0xFF});
                first[0] = viewB.GetHandle();

                const std::array<DescriptorReference, 2> invalid{viewB.GetHandle(), RawHandle{}};
                RequireKind(BindingAccess::RecordCompute(
                                list, {PassConstants{passB.GetHandle(), 512, 512}, kBytes, invalid},
                                requirements),
                            RhiErrorKind::InvalidUsage);
                const std::array<DescriptorReference, 1> second{viewB.GetHandle()};
                RequireKind(BindingAccess::RecordCompute(
                                list, {PassConstants{passB.GetHandle(), 256, 256}, kBytes, second},
                                requirements),
                            RhiErrorKind::InvalidUsage);
                RequireKind(BindingAccess::RecordCompute(
                                list, {PassConstants{passB.GetHandle(), 512, 512}, {}, second},
                                requirements),
                            RhiErrorKind::InvalidUsage);
                const std::array<DescriptorReference, 2> alias{uav.GetHandle(), srv.GetHandle()};
                const std::array<DescriptorReference, 1> output{uav.GetHandle()};
                RequireKind(BindingAccess::RecordCompute(list, {.descriptors = alias}),
                            RhiErrorKind::InvalidUsage);
                RequireKind(BindingAccess::RecordCompute(
                                list, {PassConstants{sink.GetHandle(), 0, 256}, kBytes, output},
                                requirements),
                            RhiErrorKind::InvalidUsage);
                Check(device.WriteBuffer(dataB.GetHandle(), 0, kBytes));
                Check(device.WriteBuffer(passB.GetHandle(), 0, kBytes));
                core::Require(gpu.bindings.size() == 1, "invalid arguments added native commands");

                const rhi::AccessScope copy{rhi::PipelineStage::Copy, rhi::Access::CopyWrite};
                const rhi::AccessScope shader{rhi::PipelineStage::ComputeShader,
                                              rhi::Access::ShaderRead};
                Check(list.Barrier(texture.GetHandle(),
                                   {rhi::ImageLayout::Undefined,
                                    rhi::ImageLayout::CopyDestination,
                                    {rhi::PipelineStage::None, rhi::Access::None},
                                    copy}));
                const std::array<DescriptorReference, 3> bindings{
                    viewB.GetHandle(), sampled.GetHandle(), uav.GetHandle()};
                RequireKind(BindingAccess::RecordCompute(
                                list,
                                {PassConstants{passB.GetHandle(), 512, 512}, kBytes, bindings},
                                requirements),
                            RhiErrorKind::InvalidUsage);
                Check(list.Barrier(texture.GetHandle(),
                                   {rhi::ImageLayout::CopyDestination,
                                    rhi::ImageLayout::ShaderReadOnly, copy, shader}));
                Check(BindingAccess::RecordCompute(
                    list, {PassConstants{passB.GetHandle(), 512, 512}, kBytes, bindings},
                    requirements));

                const auto& recordedA = gpu.bindings[0];
                const auto& recordedB = gpu.bindings[1];
                core::Require(
                    recordedA.constants && recordedB.constants &&
                        recordedA.constants->resource != recordedB.constants->resource &&
                        recordedA.constants->range.sizeBytes == 256 &&
                        recordedB.constants->range.offsetBytes == 512 &&
                        recordedA.descriptors.size() == 1 && recordedB.descriptors.size() == 3 &&
                        recordedA.descriptors[0].index != recordedB.descriptors[0].index &&
                        std::ranges::all_of(recordedA.push,
                                            [](auto value) { return value == std::byte{0xAA}; }) &&
                        std::ranges::equal(std::span(recordedB.push).first(kBytes.size()),
                                           kBytes) &&
                        std::ranges::all_of(std::span(recordedB.push).subspan(kBytes.size()),
                                            [](auto value) { return value == std::byte{}; }),
                    "successive native commands shared or inherited binding argument storage");

                const std::array writable{dataA.GetHandle(), dataB.GetHandle(), passA.GetHandle(),
                                          passB.GetHandle()};
                for (auto handle : writable)
                {
                    RequireKind(device.WriteBuffer(handle, 0, kBytes), RhiErrorKind::InvalidUsage);
                }
                const auto submitted = Take(queue.Submit(std::move(list)));
                for (auto handle : writable)
                {
                    RequireKind(device.WriteBuffer(handle, 0, kBytes), RhiErrorKind::InvalidUsage);
                }
                gpu.Complete(submitted.GetValue());
                for (auto handle : writable)
                {
                    Check(device.WriteBuffer(handle, 0, kBytes));
                }
            }
            RequireClean(gpu);
        }
    }

    bool RunCommandRecordingContract(std::string_view name)
    {
        constexpr ContractCase cases[]{
            {"dispatch-arguments", CheckDispatchArguments},
            {"dispatch-layouts", [] { CheckTextureLayouts(false); }},
            {"draw-layouts", [] { CheckTextureLayouts(true); }},
            {"draw-arguments", CheckDrawArguments},
            {"texture-subresource-layouts", CheckTextureSubresourceLayouts},
            {"texture-subresource-views", CheckTextureSubresourceViews},
            {"attachment-operations", CheckAttachmentOperations},
            {"shader-barriers", CheckShaderBarriers},
            {"bindless-arguments", CheckBindingArguments},
        };
        return RunContractCase(name, cases);
    }
}
