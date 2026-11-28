#include "BindingArguments.h"
#include "ContractTestSupport.h"
#include "DescriptorRegistry.h"
#include "RhiTestAccess.h"

#include <limits>
#include <tuple>

namespace origo::rhi::tests
{
    namespace
    {
        using detail::BindingAccess;

        constexpr rhi::BindlessDesc kSmall{2, 4};
        constexpr rhi::SamplerDesc kRepeat{.addressU = rhi::SamplerAddress::Repeat};
        constexpr rhi::BufferUsage kShaderData =
            rhi::BufferUsage::ShaderRead | rhi::BufferUsage::ConstantBuffer;
        constexpr std::array kBytes{std::byte{1}, std::byte{2}, std::byte{3}, std::byte{4}};
        constexpr rhi::BufferViewRange kView{64, 64};

        using RawHandle = rhi::DescriptorHandle<rhi::DescriptorKind::RawBufferSrv>;
        using RawIndex = rhi::BindlessIndex<rhi::DescriptorKind::RawBufferSrv>;
        using RawView = rhi::OwnedDescriptor<rhi::DescriptorKind::RawBufferSrv>;
        static_assert(sizeof(RawIndex) == sizeof(uint32_t) &&
                      std::is_trivially_copyable_v<RawIndex>);
        static_assert(std::is_nothrow_move_constructible_v<RawView> &&
                      !std::is_copy_constructible_v<RawView>);
        static_assert(std::is_nothrow_move_assignable_v<rhi::SamplerLease> &&
                      !std::is_copy_constructible_v<rhi::SamplerLease>);

        void RequireKind(const std::optional<rhi::RhiError>& error, RhiErrorKind kind)
        {
            Require(error && error->kind == kind, "unexpected optional RHI error for bindless");
        }

        template <typename... Results>
        void RequireKind(const std::variant<Results...>& result, RhiErrorKind kind)
        {
            const auto* error = std::get_if<rhi::RhiError>(&result);
            Require(error && error->kind == kind, "unexpected RHI result for bindless");
        }

        size_t CallIndex(const fake::Gpu& gpu, Operation operation, size_t after = 0)
        {
            for (size_t index = after; index < gpu.calls.size(); ++index)
            {
                if (gpu.calls[index].operation == operation)
                {
                    return index;
                }
            }
            throw std::runtime_error("expected operation missing from fake call log");
        }

        rhi::Device CreateBindlessDevice(rhi::Instance& instance, rhi::BindlessDesc desc = kSmall)
        {
            const auto candidates = Take(instance.EnumerateAdapters({.bindless = desc}));
            Require(candidates.size() == 1 && candidates.front().rejectionReasons.empty(),
                    "the fake adapter did not qualify for bindless");
            return Take(instance.CreateDevice(candidates.front().id, {.bindless = desc}));
        }

        rhi::OwnedBuffer MakeDynamic(rhi::Device& device, std::string_view name = {})
        {
            return Take(device.CreateBuffer(
                {1024, rhi::MemoryUsage::Dynamic, kShaderData, std::string(name)}));
        }

        void Record(rhi::CommandList& list, std::initializer_list<DescriptorReference> descriptors)
        {
            Check(BindingAccess::RecordCompute(list, {.descriptors = descriptors}));
        }

        PipelineShader FakeShader(ShaderStage stage)
        {
            return {stage, ShaderProfile::VulkanSpirv16, BindlessStrategy::VulkanMutableV1, "main",
                    kBytes};
        }

        void CheckPipelineDescriptions()
        {
            static_assert(!std::is_same_v<GraphicsPipelineHandle, ComputePipelineHandle>);
            static_assert(!std::is_copy_constructible_v<OwnedGraphicsPipeline> &&
                          !std::is_copy_constructible_v<OwnedComputePipeline>);
            fake::Gpu gpu;
            {
                auto instance = fake::CreateInstance(gpu);
                const ComputePipelineDesc compute{FakeShader(ShaderStage::Compute), {32, 32, 1}};
                const GraphicsPipelineDesc graphics{FakeShader(ShaderStage::Vertex),
                                                    FakeShader(ShaderStage::Fragment)};
                auto plain = CreateDevice(instance);
                RequireKind(plain.CreateGraphicsPipeline(graphics), RhiErrorKind::InvalidUsage);
                RequireKind(plain.CreateComputePipeline(compute), RhiErrorKind::InvalidUsage);
                Check(std::move(plain).Shutdown());
                auto device = CreateBindlessDevice(instance);
                const auto rejectCompute = [&](auto change)
                {
                    auto desc = compute;
                    change(desc);
                    RequireKind(device.CreateComputePipeline(desc), RhiErrorKind::InvalidUsage);
                };
                rejectCompute([](auto& d) { d.compute.stage = ShaderStage::Fragment; });
                rejectCompute([](auto& d) { d.compute.profile = ShaderProfile::D3d12Sm66; });
                rejectCompute([](auto& d) { d.compute.binding = BindlessStrategy::D3d12DirectV1; });
                rejectCompute([](auto& d) { d.compute.bytecode = {}; });
                rejectCompute([](auto& d) { d.compute.bytecode = std::span(kBytes).first(3); });
                rejectCompute([](auto& d) { d.compute.entryPoint = {}; });
                rejectCompute([](auto& d) { d.compute.entryPoint = std::string_view("a\0b", 3); });
                rejectCompute([](auto& d) { d.compute.passSizeBytes = 4; });
                rejectCompute([](auto& d) { d.compute.passSizeBytes = 65536 + 16; });
                rejectCompute([](auto& d) { d.compute.pushSizeBytes = 3; });
                rejectCompute([](auto& d) { d.compute.pushSizeBytes = 68; });
                for (const std::array<uint32_t, 3> group :
                     std::initializer_list<std::array<uint32_t, 3>>{
                         {0, 1, 1},
                         {1025, 1, 1},
                         {1, 1025, 1},
                         {1, 1, 65},
                         {32, 33, 1},
                         {UINT32_MAX, UINT32_MAX, UINT32_MAX}})
                {
                    rejectCompute([&](auto& d) { d.threadGroupSize = group; });
                }
                const auto rejectGraphics = [&](auto change)
                {
                    auto desc = graphics;
                    change(desc);
                    RequireKind(device.CreateGraphicsPipeline(desc), RhiErrorKind::InvalidUsage);
                };
                rejectGraphics([](auto& d) { std::swap(d.vertex, d.fragment); });
                rejectGraphics(
                    [](auto& d)
                    {
                        d.fragment.passSizeBytes = 16;
                        d.vertex.passSizeBytes = 32;
                    });
                rejectGraphics(
                    [](auto& d)
                    {
                        d.fragment.pushSizeBytes = 4;
                        d.vertex.pushSizeBytes = 8;
                    });
                rejectGraphics([](auto& d) { d.colorFormat = static_cast<TextureFormat>(255); });
                rejectGraphics([](auto& d) { d.cullMode = static_cast<CullMode>(255); });
                Require(gpu.CountCalls(Operation::CreatePipeline) == 0,
                        "invalid descriptions reached native creation");
                const RhiError fault{"fake pipeline creation", "native allocation failed"};
                gpu.Plan(Operation::CreatePipeline, 1, fault);
                RequireError(Take<RhiError>(device.CreateGraphicsPipeline(graphics)), fault);
                Require(gpu.live.pipelines == 0, "failed creation published a pipeline");
                auto compatible = graphics;
                compatible.vertex.passSizeBytes = 16;
                compatible.fragment.pushSizeBytes = 64;
                auto owner = Take(device.CreateGraphicsPipeline(compatible));
                OwnedGraphicsPipeline moved = std::move(owner);
                Require(owner.GetHandle() == GraphicsPipelineHandle{},
                        "moved owner kept its handle");
                RequireKind(std::move(device).Shutdown(), RhiErrorKind::InvalidUsage);
                moved.Reset();
                for (const std::array<uint32_t, 3> group :
                     std::initializer_list<std::array<uint32_t, 3>>{
                         {1024, 1, 1}, {1, 1024, 1}, {1, 1, 64}, {32, 32, 1}})
                {
                    auto boundary = compute;
                    boundary.threadGroupSize = group;
                    Take(device.CreateComputePipeline(boundary));
                }
                Check(std::move(device).Shutdown());
            }
            RequireClean(gpu);
        }

        void CheckPipelineRetirement(bool retry)
        {
            fake::Gpu gpu;
            const RhiError rejection{"fake submit", "not enqueued"};
            gpu.Plan(Operation::Submit, 1, detail::NativeNotEnqueued{rejection});
            {
                auto instance = fake::CreateInstance(gpu);
                auto device = CreateBindlessDevice(instance);
                fake::Gpu otherGpu;
                auto otherInstance = fake::CreateInstance(otherGpu);
                auto foreign = CreateBindlessDevice(otherInstance);
                const ComputePipelineDesc desc{FakeShader(ShaderStage::Compute), {1, 1, 1}};
                auto pipeline = Take(device.CreateComputePipeline(desc));
                auto handle = pipeline.GetHandle();
                auto& other = foreign.GetGraphicsQueue();
                auto otherList = Take(other.Begin());
                RequireKind(otherList.Dispatch(handle, {}, {1, 1, 1}), RhiErrorKind::InvalidUsage);
                Take(other.Cancel(std::move(otherList)));
                Check(std::move(foreign).Shutdown());
                auto& queue = device.GetGraphicsQueue();
                auto list = Take(queue.Begin());
                auto buffer = MakeDynamic(device);
                auto view = Take(device.CreateRawBufferSrv(buffer.GetHandle(), kView));
                const auto oldView = view.GetHandle();
                const std::array<DescriptorReference, 1> reachable{oldView};
                Check(list.Dispatch(handle, {.descriptors = reachable}, {1, 1, 1}));
                buffer.Reset();
                view.Reset();
                pipeline.Reset();
                RequireKind(list.Dispatch(handle, {}, {1, 1, 1}), RhiErrorKind::InvalidUsage);
                Require(gpu.live.pipelines == 1 && gpu.live.buffers == 1 &&
                            gpu.live.descriptors == 3,
                        "recording lost a retired reference");
                auto rejected = Take<NotEnqueued>(queue.Submit(std::move(list)));
                RequireError(rejected.error, rejection);
                Require(gpu.live.pipelines == 1,
                        "submission rejection released a recorded pipeline");
                if (retry)
                {
                    const auto point = Take(queue.Submit(std::move(rejected.list)));
                    Require(Take(queue.Query(point)) == CompletionStatus::Pending &&
                                gpu.live.pipelines == 1 && gpu.live.buffers == 1 &&
                                gpu.live.descriptors == 3 && gpu.dispatches.size() == 1,
                            "submission retry lost a pending reference or recorded twice");
                    const auto before = gpu.calls.size();
                    Check(std::move(device).Shutdown());
                    Require(
                        CallIndex(gpu, Operation::DestroyStorage, before) <
                                CallIndex(gpu, Operation::DestroyResource, before) &&
                            CallIndex(gpu, Operation::DestroyResource, before) <
                                CallIndex(gpu, Operation::DestroyBindless, before),
                        "shutdown released the pipeline outside its command and layout lifetimes");
                }
                else
                {
                    Take(queue.Cancel(std::move(rejected.list)));
                    Require(gpu.live.pipelines == 0 && gpu.live.buffers == 0 &&
                                gpu.live.descriptors == 2,
                            "cancellation kept retired dispatch references");
                    auto fresh = Take(device.CreateComputePipeline(desc));
                    Require(fresh.GetHandle() != handle, "recycled pipeline reused a generation");
                    auto next = Take(queue.Begin());
                    RequireKind(next.Dispatch(handle, {}, {1, 1, 1}), RhiErrorKind::InvalidUsage);
                    RequireKind(
                        next.Dispatch(fresh.GetHandle(), {.descriptors = reachable}, {1, 1, 1}),
                        RhiErrorKind::InvalidUsage);
                    Check(next.Dispatch(fresh.GetHandle(), {}, {1, 1, 1}));
                    Take(queue.Cancel(std::move(next)));
                    fresh.Reset();
                    Check(std::move(device).Shutdown());
                }
            }
            RequireClean(gpu);
        }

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
                    Require(gpu.calls.size() == before && gpu.dispatches.empty(),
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
                Require(gpu.live.descriptors == 3, "failed dispatch retained its unused view");
                Check(list.Dispatch(handle, good, boundary));
                Require(gpu.dispatches == std::vector{boundary} && gpu.bindings.size() == 1 &&
                            CallIndex(gpu, Operation::RecordBindings) <
                                CallIndex(gpu, Operation::Dispatch),
                        "dispatch changed group counts or did not bind parameters first");
                pipeline.Reset();
                const auto point = Take(queue.Submit(std::move(list)));
                Require(Take(queue.Query(point)) == CompletionStatus::Pending &&
                            gpu.live.pipelines == 1,
                        "in-flight dispatch lost its pipeline");
                gpu.Complete(point.GetValue());
                Require(Take(queue.Query(point)) == CompletionStatus::Completed &&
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
                auto pipeline = Take(device.CreateGraphicsPipeline(
                    {FakeShader(ShaderStage::Vertex), FakeShader(ShaderStage::Fragment)}));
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
                    Require(gpu.calls.size() == before && gpu.draws.empty(),
                            "rejected Draw reached native recording");
                };
                reject(handle, {}, draw);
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
                Require(recorded.firstVertex == UINT32_MAX && recorded.vertexCount == 1 &&
                            recorded.firstInstance == UINT32_MAX && recorded.instanceCount == 1,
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
                Require(gpu.live.textures == 1 && gpu.live.pipelines == 3,
                        "active color attachment or pipeline was released before completion");
                gpu.Complete(point.GetValue());
                Take(queue.Query(point));
                Require(gpu.live.textures == 0 && gpu.live.pipelines == 2,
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
                constexpr TextureDesc desc{4, 4, TextureFormat::Rgba8Unorm,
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
                    Require(Take(queue.Query(submitted)) == CompletionStatus::Completed,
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
                    Require(state() == before, std::format("{} changed the recording", label));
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
                    Require(gpu.bindings.size() == bindings + 1 &&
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
                Require(!slot(target).pendingLayout && !slot(target).pending,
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
                Require(slot(target).pendingLayout == color, "EndRendering lost the color layout");
                sample(render,
                       [&](const auto& use)
                       {
                           reject("sampling a color target",
                                  [&] { return use({.descriptors = missingBarrier}); });
                       });
                Require(!slot(extra.GetHandle()).pendingLayout && !slot(extra.GetHandle()).pending,
                        "failed binding left a layout or reference on a validated prefix view");
                const auto liveBeforeRelease = gpu.live;
                extraView.Reset();
                extra.Reset();
                Require(gpu.live.descriptors + 1 == liveBeforeRelease.descriptors &&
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
                Require(!slot(target).pendingLayout && !slot(target).pending &&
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
                    Require(slot(target).pendingLayout == copyLayout,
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
                    Require(gpu.CountCalls(Operation::RecordResource) ==
                                uses + (nextLayout == color ? 1 : 2),
                            "converted texture did not reach native clear or copy recording");
                    Take(queue.Cancel(std::move(sampleFirst)));
                }
            }
            RequireClean(gpu);
        }

        void CheckRequests()
        {
            fake::Gpu gpu;
            {
                auto instance = fake::CreateInstance(gpu);
                auto device = CreateDevice(instance);
                Require(!device.GetBindlessInfo(), "bindless was enabled by default");
                Require(gpu.CountCalls(Operation::CheckBindless) == 0 &&
                            gpu.CountCalls(Operation::CreateBindless) == 0 && gpu.bindings.empty(),
                        "an ordinary device performed bindless work");
                auto buffer = Take(device.CreateBuffer(
                    {256, rhi::MemoryUsage::Dynamic, rhi::BufferUsage::CopySource}));
                Check(device.WriteBuffer(buffer.GetHandle(), 0, kBytes));
                RequireKind(device.CreateRawBufferSrv(buffer.GetHandle(), kView),
                            RhiErrorKind::InvalidUsage);
                RequireKind(device.CreateSampledTextureView({}), RhiErrorKind::InvalidUsage);
                RequireKind(device.CreateBuffer({256, rhi::MemoryUsage::Dynamic, kShaderData}),
                            RhiErrorKind::InvalidUsage);
                RequireKind(device.AcquireSampler({}), RhiErrorKind::InvalidUsage);
                RequireKind(device.GetBuiltinSampler(rhi::BuiltinSampler::PointClamp),
                            RhiErrorKind::InvalidUsage);
                RequireKind(device.GetBindlessIndex(RawHandle{}), RhiErrorKind::InvalidUsage);
                auto& queue = device.GetGraphicsQueue();
                auto list = Take(queue.Begin());
                RequireKind(BindingAccess::RecordCompute(list, {}), RhiErrorKind::InvalidUsage);
                RequireKind(list.Barrier(buffer.GetHandle(),
                                         {rhi::PipelineStage::ComputeShader, rhi::Access::None},
                                         {rhi::PipelineStage::Copy, rhi::Access::CopyRead}),
                            RhiErrorKind::InvalidUsage);
                const auto point = Take(queue.Submit(std::move(list)));
                Require(point.GetValue() == 1 && gpu.bindings.empty(),
                        "bindless rejection disturbed ordinary submission");
                buffer.Reset();
                Check(std::move(device).Shutdown());

                constexpr rhi::BindlessDesc invalid{1, 2};
                RequireKind(instance.EnumerateAdapters({.bindless = invalid}),
                            RhiErrorKind::InvalidUsage);
                const auto candidates = Take(instance.EnumerateAdapters({.bindless = kSmall}));
                Require(candidates.front().rejectionReasons.empty() && gpu.live.bindless == 0,
                        "query allocated bindless storage");
                RequireKind(instance.CreateDevice(candidates.front().id, {.bindless = invalid}),
                            RhiErrorKind::InvalidUsage);
                const rhi::BindlessDesc excessive{gpu.bindlessLimits.resourceCapacity + 1,
                                                  gpu.bindlessLimits.samplerCapacity + 1};
                const auto rejected = Take<rhi::AdapterRejection>(
                    instance.CreateDevice(candidates.front().id, {.bindless = excessive}));
                Require(rejected.reasons.size() == 2 &&
                            gpu.CountCalls(Operation::CreateBindless) == 0,
                        "creation did not recheck both capacity limits");
                gpu.supportsBindless = false;
                const auto unsupported = Take(instance.EnumerateAdapters({.bindless = kSmall}));
                Require(unsupported.front().rejectionReasons.size() == 1,
                        "missing feature was not reported");
                Take<rhi::AdapterRejection>(
                    instance.CreateDevice(unsupported.front().id, {.bindless = kSmall}));
                gpu.supportsBindless = true;

                const rhi::RhiError noStorage{"fake bindless allocation", "out of memory",
                                              rhi::BackendCode{"fake", -2, "allocation failure"}};
                gpu.Plan(Operation::CreateBindless, 1, noStorage);
                RequireError(Take<rhi::RhiError>(instance.CreateDevice(unsupported.front().id,
                                                                       {.bindless = kSmall})),
                             noStorage);
                const rhi::RhiError noSampler{"fake descriptor write", "sampler failed"};
                gpu.Plan(Operation::WriteDescriptor, 2, noSampler);
                RequireError(Take<rhi::RhiError>(instance.CreateDevice(unsupported.front().id,
                                                                       {.bindless = kSmall})),
                             noSampler);
                Require(gpu.live.devices == 0 && gpu.live.descriptors == 0 &&
                            gpu.live.bindless == 0 && gpu.descriptorUses.empty(),
                        "device creation published partial storage or samplers");
                auto ready = CreateBindlessDevice(instance, {});
                const auto info = ready.GetBindlessInfo();
                Require(info && info->strategy == rhi::BindlessStrategy::VulkanMutableV1 &&
                            info->resourceCapacity == 65'536 && info->samplerCapacity == 2'048 &&
                            info->storageOffsetAlignmentBytes == 64 &&
                            info->maxStorageRangeBytes == 64 * 1024 &&
                            info->constantOffsetAlignmentBytes == 512 &&
                            info->maxConstantRangeBytes == 65'536,
                        "device did not report the enabled strategy, capacity and effective view "
                        "limits");
                Check(std::move(ready).Shutdown());
            }
            RequireClean(gpu);
        }

        void CheckShaderBarriers()
        {
            constexpr auto stages = PipelineStage::VertexShader | PipelineStage::FragmentShader;
            constexpr AccessScope sampled{stages, Access::ShaderRead};
            constexpr AccessScope constant{stages, Access::ConstantRead};
            constexpr AccessScope copy{PipelineStage::Copy, Access::CopyWrite};
            constexpr auto writable = ImageLayout::CopyDestination;
            constexpr auto readable = ImageLayout::ShaderReadOnly;
            fake::Gpu gpu;
            {
                auto instance = fake::CreateInstance(gpu);
                auto device = CreateBindlessDevice(instance);
                auto texture = Take(
                    device.CreateTexture({2, 2, TextureFormat::Rgba8Unorm,
                                          TextureUsage::Sampled | TextureUsage::CopyDestination}));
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
                Check(valid.Barrier(image, {ImageLayout::Undefined, writable, {}, copy}));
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
                Require(recorded == 7, "expected one native command per barrier");
                Take(queue.Cancel(std::move(valid)));

                auto list = Take(queue.Begin());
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
                Require(gpu.CountCalls(Operation::RecordResource) == recorded,
                        "a rejected barrier reached native recording");

                // Releasing the owners during recording exposes any leaked batch references.
                copyTexture.Reset();
                copyBuffer.Reset();
                texture.Reset();
                buffer.Reset();
                Require(gpu.live.textures == 0 && gpu.live.buffers == 0,
                        "a rejected barrier retained a resource");
                Take(queue.Cancel(std::move(list)));
            }
            RequireClean(gpu);
        }

        void CheckViews()
        {
            Require(RawIndex{}.GetValue() == 0, "the invalid shader index is not zero");
            fake::Gpu gpu;
            {
                auto instance = fake::CreateInstance(gpu);
                auto original = CreateBindlessDevice(instance, {3, 3});
                std::optional<rhi::Device> movedDevice;
                auto buffer = MakeDynamic(original, "table");
                const auto handle = buffer.GetHandle();
                auto a = Take(original.CreateRawBufferSrv(handle, kView));
                auto b = Take(original.CreateStructuredBufferSrv(handle, {128, 64}, 16, "records"));
                const auto borrowed = a.GetHandle();
                movedDevice.emplace(std::move(original));
                auto& device = *movedDevice;
                const auto aIndex = Take(device.GetBindlessIndex(borrowed)).GetValue();
                const auto bIndex = Take(device.GetBindlessIndex(b.GetHandle())).GetValue();
                Require(aIndex == 1 && bIndex == 2,
                        "fixed pool did not allocate independent nonzero slots");
                Check(device.WriteBuffer(handle, 0, kBytes));
                const auto written = gpu.CountCalls(Operation::WriteDescriptor);
                RequireKind(device.CreateRawBufferSrv(handle, {16, 4}), RhiErrorKind::InvalidUsage);
                RequireKind(device.CreateRawBufferSrv(handle, {64, 0}), RhiErrorKind::InvalidUsage);
                RequireKind(
                    device.CreateRawBufferSrv(handle, {1024, std::numeric_limits<uint64_t>::max()}),
                    RhiErrorKind::InvalidUsage);
                RequireKind(device.CreateStructuredBufferSrv(handle, kView, 12),
                            RhiErrorKind::InvalidUsage);
                RequireKind(device.CreateStructuredBufferSrv(handle, kView, 2),
                            RhiErrorKind::InvalidUsage);
                RequireKind(device.CreateStructuredBufferUav(handle, kView, 4),
                            RhiErrorKind::InvalidUsage);
                RequireKind(device.CreateRawBufferSrv(handle, kView),
                            RhiErrorKind::OutOfDescriptors);
                Require(gpu.CountCalls(Operation::WriteDescriptor) == written,
                        "invalid/exhausted allocation wrote a native slot");
                {
                    fake::Gpu otherGpu;
                    auto otherInstance = fake::CreateInstance(otherGpu);
                    auto other = CreateBindlessDevice(otherInstance);
                    RequireKind(other.GetBindlessIndex(borrowed), RhiErrorKind::InvalidUsage);
                    RequireKind(other.CreateRawBufferSrv(handle, kView),
                                RhiErrorKind::InvalidUsage);
                    Check(std::move(other).Shutdown());
                }

                buffer.Reset();
                RequireKind(device.GetBindlessIndex(borrowed), RhiErrorKind::InvalidUsage);
                Require(gpu.live.buffers == 1 && gpu.live.descriptors == 4,
                        "an unrecorded view did not pin its logically retired resource");
#if ORIGO_DEVELOPMENT_BUILD
                const auto* registry = BindingAccess::GetRegistry(device);
                const auto stats = registry->GetStats(false);
                const auto snapshot = registry->Inspect(false, bIndex);
                Require(stats.capacity == 3 && stats.reserved == 1 && stats.free == 0 &&
                            stats.active == 2 && stats.retiring == 0 && stats.peak == 2 &&
                            stats.exhaustions == 1 && snapshot &&
                            snapshot->kind == rhi::DescriptorKind::StructuredBufferSrv &&
                            snapshot->debugName == "records" && snapshot->resourceName == "table" &&
                            snapshot->resourceRetiring && snapshot->resourcePins == 2,
                        "bindless diagnostic snapshot did not identify the pinned resource");
#endif
                RawView moved = std::move(a);
                a.Reset();
                moved.Reset();
                moved.Reset();
                Require(gpu.live.buffers == 1 && gpu.live.descriptors == 3,
                        "releasing one view cleared the other pin");
                const size_t before = gpu.calls.size();
                b.Reset();
                Require(CallIndex(gpu, Operation::DestroyDescriptor, before) <
                            CallIndex(gpu, Operation::DestroyResource, before),
                        "resource destruction preceded its final view");
                auto replacement = MakeDynamic(device);
                const auto beforeFailure = gpu.CountCalls(Operation::WriteDescriptor);
                const rhi::RhiError fail{"fake write descriptor", "view encoding failed"};
                gpu.Plan(Operation::WriteDescriptor, beforeFailure + 1, fail);
                RequireError(
                    Take<rhi::RhiError>(device.CreateRawBufferSrv(replacement.GetHandle(), kView)),
                    fail);
                const auto afterFailure = gpu.calls.size();
                replacement.Reset();
                Require(gpu.live.buffers == 0 && CallIndex(gpu, Operation::DestroyResource,
                                                           afterFailure) == afterFailure,
                        "a failed view left a pin on its resource");
                auto sampled = Take(device.CreateTexture(
                    {4, 4, rhi::TextureFormat::Rgba8Unorm, rhi::TextureUsage::Sampled}));
                auto view = Take(device.CreateSampledTextureView(sampled.GetHandle()));
                Require(
                    Take(device.GetBindlessIndex(view.GetHandle())).GetValue() == bIndex &&
                        gpu.CountCalls(Operation::WriteDescriptor) == beforeFailure + 2,
                    "failed creation did not return its physical slot for a different view kind");
                RequireKind(device.GetBindlessIndex(borrowed), RhiErrorKind::InvalidUsage);
                view.Reset();
                sampled.Reset();
                Check(std::move(device).Shutdown());
            }
            RequireClean(gpu);
        }

        void CheckSamplerLeases()
        {
            fake::Gpu gpu;
            {
                auto instance = fake::CreateInstance(gpu);
                auto device = CreateBindlessDevice(instance);
                const auto point = Take(device.GetBuiltinSampler(rhi::BuiltinSampler::PointClamp));
                const auto linear =
                    Take(device.GetBuiltinSampler(rhi::BuiltinSampler::LinearClamp));
                Require(Take(device.GetBindlessIndex(point)).GetValue() == 1 &&
                            Take(device.GetBindlessIndex(linear)).GetValue() == 2,
                        "wrong built-in sampler slots");
                auto builtin = Take(device.AcquireSampler({}));
                Require(builtin.GetHandle() == point,
                        "explicit acquisition did not share the built-in sampler");
                RequireKind(std::move(device).Shutdown(), RhiErrorKind::InvalidUsage);
                builtin.Reset();
                Require(Take(device.GetBindlessIndex(point)).GetValue() == 1,
                        "reset retired a built-in sampler");

                auto first = Take(device.AcquireSampler(kRepeat));
                auto second = Take(device.AcquireSampler(kRepeat));
                const auto shared = first.GetHandle();
                Require(shared == second.GetHandle() &&
                            gpu.CountCalls(Operation::WriteDescriptor) == 3,
                        "deduplication changed identity or rewrote a published sampler");
                RequireKind(device.AcquireSampler({.addressV = rhi::SamplerAddress::Repeat}),
                            RhiErrorKind::OutOfDescriptors);
                auto owner = std::move(first);
                first.Reset();
                owner.Reset();
                owner.Reset();
                auto& queue = device.GetGraphicsQueue();
                auto list = Take(queue.Begin());
                Record(list, {shared, point});
                second.Reset();
                RequireKind(device.GetBindlessIndex(shared), RhiErrorKind::InvalidUsage);
                RequireKind(device.AcquireSampler(kRepeat), RhiErrorKind::OutOfDescriptors);
                const auto used = Take(queue.Submit(std::move(list)));
                RequireKind(device.AcquireSampler(kRepeat), RhiErrorKind::OutOfDescriptors);
                gpu.Complete(used.GetValue());
                Require(Take(queue.Query(used)) == CompletionStatus::Completed,
                        "sampler use did not settle");
                auto fresh = Take(device.AcquireSampler(kRepeat));
                Require(fresh.GetHandle() != shared &&
                            Take(device.GetBindlessIndex(fresh.GetHandle())).GetValue() == 3,
                        "reacquisition resurrected the retired sampler identity");
                fresh.Reset();
                Check(std::move(device).Shutdown());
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
                Require(gpu.bindings.size() == 1, "invalid arguments added native commands");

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
                Require(recordedA.constants && recordedB.constants &&
                            recordedA.constants->resource != recordedB.constants->resource &&
                            recordedA.constants->range.sizeBytes == 256 &&
                            recordedB.constants->range.offsetBytes == 512 &&
                            recordedA.descriptors.size() == 1 &&
                            recordedB.descriptors.size() == 3 &&
                            recordedA.descriptors[0].index != recordedB.descriptors[0].index &&
                            std::ranges::all_of(recordedA.push, [](auto value)
                                                { return value == std::byte{0xAA}; }) &&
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

        void CheckRejectedSubmit(bool retry)
        {
            fake::Gpu gpu;
            const rhi::RhiError rejected{"fake submit", "not enqueued"};
            gpu.Plan(Operation::Submit, 2, detail::NativeNotEnqueued{rejected});
            {
                auto instance = fake::CreateInstance(gpu);
                auto device = CreateBindlessDevice(instance);
                auto& queue = device.GetGraphicsQueue();
                auto old = MakeDynamic(device);
                auto replacement = MakeDynamic(device);
                auto view = Take(device.CreateRawBufferSrv(old.GetHandle(), kView));
                auto lease = Take(device.AcquireSampler(kRepeat));
                const auto borrowed = view.GetHandle();
                const auto sampler = lease.GetHandle();
                auto earlier = Take(queue.Begin());
                Record(earlier, {borrowed, sampler});
                const auto first = Take(queue.Submit(std::move(earlier)));
                auto list = Take(queue.Begin());
                Record(list, {borrowed, sampler});
                old.Reset();
                view.Reset();
                lease.Reset();
                const std::array<DescriptorReference, 1> retired{borrowed};
                RequireKind(BindingAccess::RecordCompute(list, {.descriptors = retired}),
                            RhiErrorKind::InvalidUsage);
                auto notEnqueued = Take<rhi::NotEnqueued>(queue.Submit(std::move(list)));
                RequireError(notEnqueued.error, rejected);
                RequireKind(std::move(device).Shutdown(), RhiErrorKind::InvalidUsage);
                auto exhausted = [&]
                {
                    const auto calls = gpu.calls.size();
                    RequireKind(device.CreateRawBufferSrv(replacement.GetHandle(), kView),
                                RhiErrorKind::OutOfDescriptors);
                    RequireKind(device.AcquireSampler(kRepeat), RhiErrorKind::OutOfDescriptors);
                    Require(gpu.calls.size() == calls && gpu.live.descriptors == 4 &&
                                gpu.live.buffers == 2,
                            "exhaustion queried completion or reused a protected slot");
                };
                exhausted();
                if (retry)
                {
                    gpu.Complete(first.GetValue());
                    Require(Take(queue.Query(first)) == CompletionStatus::Completed,
                            "earlier completion was not observed");
                    exhausted();
                    const auto retried = Take(queue.Submit(std::move(notEnqueued.list)));
                    Require(retried.GetValue() == first.GetValue() + 1,
                            "retry changed the reservation");
                    RequireCalls(gpu, Operation::Submit, {1, 2, 2},
                                 "retry did not use the original native batch and value");
                    RequireCalls(gpu, Operation::End, {0, 0}, "retry finalized commands again");
                    exhausted();
                    gpu.Complete(retried.GetValue());
                    Take(queue.Query(retried));
                }
                else
                {
                    const size_t before = gpu.calls.size();
                    Require(!Take(queue.Cancel(std::move(notEnqueued.list))),
                            "cancelling bindless work returned a point");
                    const auto reset = CallIndex(gpu, Operation::Reset, before);
                    exhausted();
                    gpu.Complete(first.GetValue());
                    Require(Take(queue.Query(first)) == CompletionStatus::Completed,
                            "cancelled work hid the earlier completion");
                    const auto descriptor = CallIndex(gpu, Operation::DestroyDescriptor, before);
                    const auto resource = CallIndex(gpu, Operation::DestroyResource, before);
                    Require(reset < descriptor && descriptor < resource &&
                                gpu.submitted == first.GetValue(),
                            "cancelling did not reset commands before freeing descriptors and "
                            "resources");
                }
                Require(gpu.bindings.size() == 2 && gpu.live.descriptors == 2 &&
                            gpu.live.buffers == 1,
                        "settlement rerecorded bindings or retained completed view borrows");
                auto fresh = Take(device.CreateRawBufferSrv(replacement.GetHandle(), kView));
                Require(fresh.GetHandle() != borrowed &&
                            Take(device.GetBindlessIndex(fresh.GetHandle())).GetValue() == 1,
                        "completed physical slot was not returned with a fresh CPU identity");
                fresh.Reset();
                replacement.Reset();
                Check(std::move(device).Shutdown());
            }
            RequireClean(gpu);
        }

        void CheckCloseFailure()
        {
            fake::Gpu gpu;
            const rhi::RhiError close{"fake end", "close failed"};
            gpu.Plan(Operation::End, 1, close);
            gpu.Plan(Operation::Reset, 1, rhi::RhiError{"fake reset", "reset failed"});
            {
                auto instance = fake::CreateInstance(gpu);
                auto device = CreateBindlessDevice(instance);
                auto buffer = MakeDynamic(device);
                auto view = Take(device.CreateRawBufferSrv(buffer.GetHandle(), kView));
                auto& queue = device.GetGraphicsQueue();
                auto list = Take(queue.Begin());
                Record(list, {view.GetHandle()});
                buffer.Reset();
                view.Reset();
                RequireError(Take<rhi::RhiError>(queue.Submit(std::move(list))), close);
                RequireKind(queue.Submit(std::move(list)), RhiErrorKind::InvalidUsage);
                Require(gpu.live.descriptors == 3 && gpu.live.buffers == 1 && gpu.submitted == 0,
                        "command close failure settled its unsubmitted bindings");
                const auto before = gpu.calls.size();
                Require(!Take(queue.Cancel(std::move(list))),
                        "cancelling a failed close published a point");
                Require(CallIndex(gpu, Operation::DestroyStorage, before) <
                                CallIndex(gpu, Operation::DestroyDescriptor, before) &&
                            CallIndex(gpu, Operation::DestroyDescriptor, before) <
                                CallIndex(gpu, Operation::DestroyResource, before),
                        "failed reset did not destroy the recording before its descriptor and "
                        "resource");
                Check(std::move(device).Shutdown());
            }
            RequireClean(gpu);
        }

        void CheckGrowth(bool submit)
        {
            fake::Gpu gpu;
            {
                auto instance = fake::CreateInstance(gpu);
                auto device = CreateBindlessDevice(instance, {81, 3});
                auto& queue = device.GetGraphicsQueue();
                auto first = MakeDynamic(device);
                auto view = Take(device.CreateRawBufferSrv(first.GetHandle(), kView));
                const auto old = view.GetHandle();
                auto list = Take(queue.Begin());
                Record(list, {old, old});
                first.Reset();
                view.Reset();
                std::vector<rhi::OwnedBuffer> buffers;
                std::vector<RawView> views;
                for (size_t index = 0; index < 79; ++index)
                {
                    buffers.push_back(MakeDynamic(device));
                    views.push_back(
                        Take(device.CreateRawBufferSrv(buffers.back().GetHandle(), kView)));
                }
                RequireKind(device.CreateRawBufferSrv(buffers.back().GetHandle(), kView),
                            RhiErrorKind::OutOfDescriptors);
                Require(gpu.live.buffers == 80 && gpu.live.descriptors == 82,
                        "resource or descriptor storage did not survive registry growth");
                if (submit)
                {
                    const auto point = Take(queue.Submit(std::move(list)));
                    Require(Take(queue.Query(point)) == CompletionStatus::Pending &&
                                gpu.live.buffers == 80,
                            "growth invalidated the submitted references");
                    gpu.Complete(point.GetValue());
                    Require(Take(queue.Query(point)) == CompletionStatus::Completed,
                            "growth batch did not complete");
                }
                else
                {
                    Require(!Take(queue.Cancel(std::move(list))),
                            "cancelling growth batch published a point");
                }
                auto reused = Take(device.CreateRawBufferSrv(buffers.front().GetHandle(), kView));
                Require(Take(device.GetBindlessIndex(reused.GetHandle())).GetValue() == 1 &&
                            reused.GetHandle() != old && gpu.live.buffers == 79 &&
                            gpu.live.descriptors == 82 &&
                            gpu.CountCalls(Operation::DestroyDescriptor) == 1 &&
                            gpu.CountCalls(Operation::DestroyResource) == 1,
                        "settlement after growth did not recycle exactly the original retired slot "
                        "and resource");
                RequireKind(device.GetBindlessIndex(old), RhiErrorKind::InvalidUsage);
            }
            RequireClean(gpu);
        }

        void CheckSubmitFault(RhiErrorKind kind)
        {
            fake::Gpu gpu;
            const rhi::RhiError fault{"fake submit", "bindless submission fault", {}, kind};
            gpu.Plan(Operation::Submit, 1, fault);
            {
                auto instance = fake::CreateInstance(gpu);
                auto device = CreateBindlessDevice(instance);
                auto& queue = device.GetGraphicsQueue();
                auto data = MakeDynamic(device);
                auto view = Take(device.CreateRawBufferSrv(data.GetHandle(), kView));
                auto sampler = Take(device.AcquireSampler(kRepeat));
                auto list = Take(queue.Begin());
                auto pipeline = Take(
                    device.CreateComputePipeline({FakeShader(ShaderStage::Compute), {1, 1, 1}}));
                const std::array<DescriptorReference, 2> reachable{view.GetHandle(),
                                                                   sampler.GetHandle()};
                Check(list.Dispatch(pipeline.GetHandle(), {.descriptors = reachable}, {1, 1, 1}));
                pipeline.Reset();
                data.Reset();
                view.Reset();
                sampler.Reset();
                const auto before = gpu.calls.size();
                RequireError(Take<rhi::RhiError>(queue.Submit(std::move(list))), fault);
                if (kind == RhiErrorKind::DeviceLost)
                {
                    const auto storage = CallIndex(gpu, Operation::DestroyStorage, before);
                    const auto destroyedPipeline =
                        CallIndex(gpu, Operation::DestroyResource, before);
                    const auto descriptor = CallIndex(gpu, Operation::DestroyDescriptor, before);
                    const auto buffer =
                        CallIndex(gpu, Operation::DestroyResource, destroyedPipeline + 1);
                    Require(storage < destroyedPipeline && destroyedPipeline < descriptor &&
                                descriptor < buffer,
                            "device loss did not unwind commands, pipeline, views and buffers in "
                            "order");
                }
                RequireShutdownError(device, fault, 0, 0);
            }
            if (kind == RhiErrorKind::ExecutionUnknown)
            {
                Require(gpu.retainDevice && gpu.live.bindless == 1 && gpu.live.descriptors == 4 &&
                            gpu.live.buffers == 1 && gpu.live.storages == 1 &&
                            gpu.live.pipelines == 1 && gpu.live.devices == 1 &&
                            gpu.live.instances == 1 &&
                            gpu.CountCalls(Operation::RetainBindless) == 1 &&
                            gpu.CountCalls(Operation::DestroyDescriptor) == 0 &&
                            gpu.CountCalls(Operation::DestroyResource) == 0,
                        "unknown execution destroyed or reused part of the protected native chain");
                RequireNoViolations(gpu);
            }
            else
            {
                RequireClean(gpu);
            }
        }

        void CheckShutdown(bool timeout)
        {
            fake::Gpu gpu;
            if (timeout)
            {
                gpu.Plan(Operation::ShutdownWait, 1, CompletionStatus::Timeout);
            }
            {
                auto instance = fake::CreateInstance(gpu);
                auto device = CreateBindlessDevice(instance);
                auto& queue = device.GetGraphicsQueue();
                auto data = MakeDynamic(device);
                auto view = Take(device.CreateRawBufferSrv(data.GetHandle(), kView));
                auto list = Take(queue.Begin());
                Record(list, {view.GetHandle()});
                const auto point = Take(queue.Submit(std::move(list)));
                data.Reset();
                view.Reset();
                if (timeout)
                {
                    RequireShutdownError(
                        device, {"fake timeline wait", "device shutdown: graphics timeline"},
                        point.GetValue(), 0);
                }
                else
                {
                    Check(std::move(device).Shutdown());
                    const auto destroyedStorage = CallIndex(gpu, Operation::DestroyStorage);
                    const auto destroyedView = CallIndex(gpu, Operation::DestroyDescriptor);
                    const auto destroyedResource = CallIndex(gpu, Operation::DestroyResource);
                    Require(CallIndex(gpu, Operation::ShutdownWait) < destroyedStorage &&
                                destroyedStorage < destroyedView &&
                                destroyedView < destroyedResource &&
                                destroyedResource < CallIndex(gpu, Operation::DestroyBindless),
                            "shutdown did not settle the timeline and destroy the native chain in "
                            "order");
                }
            }
            if (timeout)
            {
                Require(CallIndex(gpu, Operation::ShutdownWait) <
                                CallIndex(gpu, Operation::RetainBindless) &&
                            gpu.live.bindless == 1 && gpu.live.descriptors == 3 &&
                            gpu.live.buffers == 1 && gpu.live.storages == 1 &&
                            gpu.CountCalls(Operation::DestroyDescriptor) == 0 &&
                            gpu.CountCalls(Operation::DestroyResource) == 0,
                        "unconfirmed shutdown destroyed part of the protected native chain");
                RequireNoViolations(gpu);
            }
            else
            {
                RequireClean(gpu);
            }
        }
    }

    bool RunBindlessContract(std::string_view name)
    {
        struct Case
        {
            std::string_view name;
            void (*check)();
        };
        constexpr Case cases[]{
            {"pipeline-descriptions", CheckPipelineDescriptions},
            {"dispatch-arguments", CheckDispatchArguments},
            {"dispatch-layouts", [] { CheckTextureLayouts(false); }},
            {"draw-layouts", [] { CheckTextureLayouts(true); }},
            {"draw-arguments", CheckDrawArguments},
            {"pipeline-submit-retry", [] { CheckPipelineRetirement(true); }},
            {"pipeline-cancel", [] { CheckPipelineRetirement(false); }},
            {"bindless-requests", CheckRequests},
            {"shader-barriers", CheckShaderBarriers},
            {"bindless-views", CheckViews},
            {"bindless-sampler-leases", CheckSamplerLeases},
            {"bindless-arguments", CheckBindingArguments},
            {"bindless-submit-retry", [] { CheckRejectedSubmit(true); }},
            {"bindless-cancel-rejected", [] { CheckRejectedSubmit(false); }},
            {"bindless-close-failure", CheckCloseFailure},
            {"bindless-growth-submit", [] { CheckGrowth(true); }},
            {"bindless-growth-cancel", [] { CheckGrowth(false); }},
            {"bindless-device-lost", [] { CheckSubmitFault(RhiErrorKind::DeviceLost); }},
            {"bindless-execution-unknown",
             [] { CheckSubmitFault(RhiErrorKind::ExecutionUnknown); }},
            {"bindless-shutdown", [] { CheckShutdown(false); }},
            {"bindless-shutdown-timeout", [] { CheckShutdown(true); }},
        };
        for (const auto& test : cases)
        {
            if (test.name == name)
            {
                test.check();
                return true;
            }
        }
        return false;
    }
}
