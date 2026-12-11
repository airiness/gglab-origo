#include "BindlessContractSupport.h"

#include <origo/core/Require.h>

namespace origo::rhi::tests
{
    namespace
    {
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
                core::Require(gpu.CountCalls(Operation::CreatePipeline) == 0,
                              "invalid descriptions reached native creation");
                const RhiError fault{"fake pipeline creation", "native allocation failed"};
                gpu.Plan(Operation::CreatePipeline, 1, fault);
                RequireError(Take<RhiError>(device.CreateGraphicsPipeline(graphics)), fault);
                core::Require(gpu.live.pipelines == 0, "failed creation published a pipeline");
                auto compatible = graphics;
                compatible.vertex.passSizeBytes = 16;
                compatible.fragment.pushSizeBytes = 64;
                auto owner = Take(device.CreateGraphicsPipeline(compatible));
                OwnedGraphicsPipeline moved = std::move(owner);
                core::Require(owner.GetHandle() == GraphicsPipelineHandle{},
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
                core::Require(gpu.live.pipelines == 1 && gpu.live.buffers == 1 &&
                                  gpu.live.descriptors == 3,
                              "recording lost a retired reference");
                auto rejected = Take<NotEnqueued>(queue.Submit(std::move(list)));
                RequireError(rejected.error, rejection);
                core::Require(gpu.live.pipelines == 1,
                              "submission rejection released a recorded pipeline");
                if (retry)
                {
                    const auto point = Take(queue.Submit(std::move(rejected.list)));
                    core::Require(Take(queue.Query(point)) == CompletionStatus::Pending &&
                                      gpu.live.pipelines == 1 && gpu.live.buffers == 1 &&
                                      gpu.live.descriptors == 3 && gpu.dispatches.size() == 1,
                                  "submission retry lost a pending reference or recorded twice");
                    const auto before = gpu.calls.size();
                    Check(std::move(device).Shutdown());
                    core::Require(
                        CallIndex(gpu, Operation::DestroyStorage, before) <
                                CallIndex(gpu, Operation::DestroyResource, before) &&
                            CallIndex(gpu, Operation::DestroyResource, before) <
                                CallIndex(gpu, Operation::DestroyBindless, before),
                        "shutdown released the pipeline outside its command and layout lifetimes");
                }
                else
                {
                    Take(queue.Cancel(std::move(rejected.list)));
                    core::Require(gpu.live.pipelines == 0 && gpu.live.buffers == 0 &&
                                      gpu.live.descriptors == 2,
                                  "cancellation kept retired dispatch references");
                    auto fresh = Take(device.CreateComputePipeline(desc));
                    core::Require(fresh.GetHandle() != handle,
                                  "recycled pipeline reused a generation");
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
    }

    bool RunPipelineContract(std::string_view name)
    {
        constexpr ContractCase cases[]{
            {"pipeline-descriptions", CheckPipelineDescriptions},
            {"pipeline-submit-retry", [] { CheckPipelineRetirement(true); }},
            {"pipeline-cancel", [] { CheckPipelineRetirement(false); }},
        };
        return RunContractCase(name, cases);
    }
}
