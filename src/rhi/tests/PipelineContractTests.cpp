#include "BindlessContractSupport.h"

#include <origo/core/Require.h>

#include <format>

namespace origo::rhi::tests
{
    namespace
    {
        void RequireRejection(const RhiError& error, std::string_view operation,
                              std::string_view reason)
        {
            core::Require(
                error.kind == RhiErrorKind::InvalidUsage && error.operation == operation &&
                    error.message.find(reason) != std::string::npos,
                std::format("expected {} in {}, got {}", reason, operation, FormatError(error)));
        }

        void CheckMeshPipelines()
        {
            static_assert(!std::is_convertible_v<MeshPipelineHandle, GraphicsPipelineHandle>);
            static_assert(!std::is_copy_constructible_v<OwnedMeshPipeline>);
            fake::Gpu gpu;
            {
                auto instance = fake::CreateInstance(gpu);
                constexpr BindlessDesc request{2, 4, true};
                constexpr MeshShaderLimits limits{{8, 4, 2}, 16, 4, 2, 1024, 1024};
                const MeshPipelineDesc mesh{FakeShader(ShaderStage::Mesh),
                                            FakeShader(ShaderStage::Fragment),
                                            {4, 2, 2},
                                            4,
                                            2};
                auto unsupported =
                    SelectAdapters(Take(instance.EnumerateAdapters({.bindless = request})));
                core::Require(unsupported.attempts.empty() &&
                                  !unsupported.candidates.at(0).meshShader &&
                                  !unsupported.candidates.at(0).rejectionReasons.empty(),
                              "missing mesh feature qualified");
                auto ordinary = CreateBindlessDevice(instance);
                RequireKind(ordinary.CreateMeshPipeline(mesh), RhiErrorKind::InvalidUsage);
                Take(ordinary.CreateGraphicsPipeline(
                    {FakeShader(ShaderStage::Vertex), mesh.fragment}));
                MakeComputePipeline(ordinary);
                Check(std::move(ordinary).Shutdown());

                gpu.meshShader = limits;
                const auto plain = Take(instance.EnumerateAdapters({.bindless = kSmall}));
                core::Require(!plain.at(0).meshShader && plain.at(0).rejectionReasons.empty(),
                              "unrequested mesh limits reported");
                auto oversized = request;
                oversized.samplerCapacity = gpu.bindlessLimits.samplerCapacity + 1;
                const auto rejected =
                    SelectAdapters(Take(instance.EnumerateAdapters({.bindless = oversized})));
                const auto& over = rejected.candidates.at(0);
                core::Require(
                    rejected.attempts.empty() && over.rejectionReasons.size() == 1 &&
                        over.rejectionReasons.front().find("sampler") != std::string::npos &&
                        over.meshShader && over.meshShader->invocations == limits.invocations,
                    "sampler rejection lost the reason or confirmed mesh limits");
                const auto candidates = Take(instance.EnumerateAdapters({.bindless = request}));
                const auto& candidate = candidates.at(0);
                core::Require(candidate.rejectionReasons.empty() && candidate.meshShader &&
                                  candidate.meshShader->invocations == limits.invocations,
                              "missing mesh query limits");
                gpu.meshShader.reset();
                Take<AdapterRejection>(instance.CreateDevice(candidate.id, {.bindless = request}));
                gpu.meshShader = limits;
                auto disabled = Take(instance.CreateDevice(candidate.id, {.bindless = kSmall}));
                core::Require(!disabled.GetBindlessInfo()->meshShader,
                              "query enabled the mesh feature");
                RequireKind(disabled.CreateMeshPipeline(mesh), RhiErrorKind::InvalidUsage);
                Check(std::move(disabled).Shutdown());
                auto device = Take(instance.CreateDevice(candidate.id, {.bindless = request}));
                const auto calls = gpu.CountCalls(Operation::CreatePipeline);
                const auto reject = [&](auto change, std::string_view reason)
                {
                    auto desc = mesh;
                    change(desc);
                    RequireRejection(Take<RhiError>(device.CreateMeshPipeline(desc)),
                                     "create mesh pipeline", reason);
                };
                reject([](auto& d) { d.mesh.stage = ShaderStage::Vertex; },
                       "expected mesh stage, got vertex");
                reject([](auto& d) { d.fragment.stage = ShaderStage::Compute; },
                       "expected fragment stage, got compute");
                reject([](auto& d) { d.mesh.profile = ShaderProfile::D3d12Sm66; },
                       "mesh profile expected VulkanSpirv16, got D3d12Sm66");
                reject([](auto& d) { d.fragment.binding = BindlessStrategy::D3d12DirectV1; },
                       "fragment binding expected VulkanMutableV1, got D3d12DirectV1");
                reject([](auto& d) { d.mesh.entryPoint = {}; }, "mesh entry point is empty");
                reject([](auto& d) { d.fragment.entryPoint = std::string_view("a\0b", 3); },
                       "fragment entry point contains a null byte");
                reject([](auto& d) { d.fragment.bytecode = {}; }, "fragment bytecode is empty");
                reject([](auto& d) { d.mesh.bytecode = std::span(kBytes).first(3); },
                       "mesh SPIR-V bytecode expected a multiple of 4 bytes, got 3");
                reject([](auto& d) { d.mesh.passSizeBytes = 4; },
                       "mesh pass constants expected a multiple of 16 bytes up to 65536, got 4");
                reject([](auto& d) { d.fragment.passSizeBytes = 65536 + 16; },
                       "fragment pass constants expected a multiple of 16 bytes up to 65536, got "
                       "65552");
                reject([](auto& d) { d.fragment.pushSizeBytes = 3; },
                       "fragment push constants expected a multiple of 4 bytes up to 64, got 3");
                reject([](auto& d) { d.mesh.pushSizeBytes = 68; },
                       "mesh push constants expected a multiple of 4 bytes up to 64, got 68");
                reject(
                    [](auto& d)
                    {
                        d.mesh.passSizeBytes = 16;
                        d.fragment.passSizeBytes = 32;
                    },
                    "pass constants must match (mesh 16 bytes, fragment 32 bytes)");
                reject(
                    [](auto& d)
                    {
                        d.mesh.pushSizeBytes = 4;
                        d.fragment.pushSizeBytes = 8;
                    },
                    "push constants must match (mesh 4 bytes, fragment 8 bytes)");
                reject([](auto& d) { d.depthFormat = TextureFormat::Rgba8Unorm; },
                       "depth format expected D32Float, got Rgba8Unorm");
                reject([](auto& d) { d.colorFormat = TextureFormat::D32Float; },
                       "color format expected RGBA8 or BGRA8 (UNORM or sRGB), got D32Float");
                reject([](auto& d) { d.colorBlend = static_cast<ColorBlendMode>(255); },
                       "color blend expected Opaque or Alpha, got 255");
                reject([](auto& d) { d.threadGroupSize = {1, 0, 1}; }, "invalid mesh group 1x0x1");
                reject([](auto& d) { d.threadGroupSize = {9, 1, 1}; }, "invalid mesh group 9x1x1");
                reject([](auto& d) { d.threadGroupSize = {1, 5, 1}; }, "invalid mesh group 1x5x1");
                reject([](auto& d) { d.threadGroupSize = {1, 1, 3}; }, "invalid mesh group 1x1x3");
                reject([](auto& d) { d.threadGroupSize = {5, 2, 2}; }, "invalid mesh group 5x2x2");
                reject([](auto& d) { d.maxOutputVertices = 0; },
                       "invalid mesh output bounds: 0 vertices");
                reject([](auto& d) { ++d.maxOutputVertices; },
                       "invalid mesh output bounds: 5 vertices");
                reject([](auto& d) { d.maxOutputPrimitives = 0; }, "4 vertices, 0 primitives");
                reject([](auto& d) { ++d.maxOutputPrimitives; }, "4 vertices, 3 primitives");
                RequireRejection(
                    Take<RhiError>(device.CreateGraphicsPipeline({mesh.mesh, mesh.fragment})),
                    "create graphics pipeline", "expected vertex stage, got mesh");
                RequireKind(device.CreateComputePipeline({mesh.mesh, {1, 1, 1}}),
                            RhiErrorKind::InvalidUsage);
                core::Require(gpu.CountCalls(Operation::CreatePipeline) == calls,
                              "invalid mesh request reached native creation");
                const RhiError fault{"create mesh pipeline", "native allocation failed"};
                gpu.Plan(Operation::CreatePipeline, calls + 1, fault);
                RequireError(Take<RhiError>(device.CreateMeshPipeline(mesh)), fault);
                core::Require(gpu.live.pipelines == 0, "mesh creation leaked");
                auto owner = Take(device.CreateMeshPipeline(mesh));
                auto moved = std::move(owner);
                core::Require(owner.GetHandle() == MeshPipelineHandle{} &&
                                  moved.GetHandle() != MeshPipelineHandle{},
                              "mesh ownership");
                RequireKind(std::move(device).Shutdown(), RhiErrorKind::InvalidUsage);
                moved.Reset();
                core::Require(gpu.live.pipelines == 0, "mesh destroy");
                Check(std::move(device).Shutdown());
            }
            RequireClean(gpu);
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
                const auto rejectGraphics = [&](auto change, std::string_view reason)
                {
                    auto desc = graphics;
                    change(desc);
                    RequireRejection(Take<RhiError>(device.CreateGraphicsPipeline(desc)),
                                     "create graphics pipeline", reason);
                };
                rejectGraphics([](auto& d) { std::swap(d.vertex, d.fragment); },
                               "expected vertex stage, got fragment");
                rejectGraphics(
                    [](auto& d)
                    {
                        d.fragment.passSizeBytes = 16;
                        d.vertex.passSizeBytes = 32;
                    },
                    "pass constants must match (vertex 32 bytes, fragment 16 bytes)");
                rejectGraphics(
                    [](auto& d)
                    {
                        d.fragment.pushSizeBytes = 4;
                        d.vertex.pushSizeBytes = 8;
                    },
                    "push constants must match (vertex 8 bytes, fragment 4 bytes)");
                rejectGraphics([](auto& d) { d.colorFormat = static_cast<TextureFormat>(255); },
                               "color format expected RGBA8 or BGRA8 (UNORM or sRGB), got 255");
                rejectGraphics([](auto& d) { d.cullMode = static_cast<CullMode>(255); },
                               "cull mode expected None or Back, got 255");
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
            {"pipeline-mesh", CheckMeshPipelines},
            {"pipeline-submit-retry", [] { CheckPipelineRetirement(true); }},
            {"pipeline-cancel", [] { CheckPipelineRetirement(false); }},
        };
        return RunContractCase(name, cases);
    }
}
