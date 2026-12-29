#include "BindlessRhiProbe.h"
#include "BindlessProbeShared.h"
#include "DrawProbeSupport.h"
#include "RhiTestAccess.h"

#include <BindlessProbe/DrawMeshWork.h>
#include <BindlessProbe/GenerateMeshWork.h>
#include <origo/core/Bytes.h>
#include <origo/core/Require.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>

namespace origo::rhi::test
{
    namespace
    {
        using BindlessProbeAbi::MeshWorkPush;
        using tests::Check;
        using tests::Take;
        namespace generate = shader::ids::BindlessProbe::GenerateMeshWork;
        namespace draw = shader::ids::BindlessProbe::DrawMeshWork;
        static_assert(sizeof(MeshWorkPush) == generate::kDefaultComputePushSizeBytes &&
                      sizeof(MeshWorkPush) == draw::kDefaultMeshPushSizeBytes &&
                      sizeof(MeshWorkPush) == draw::kDefaultFragmentPushSizeBytes);

        constexpr uint32_t kFaces = 6;
        constexpr uint32_t kCapacity = 2 * kFaces;
        constexpr uint32_t kItemBytes = 4 * sizeof(uint32_t);
        constexpr uint32_t kListBytes = kCapacity * kItemBytes;
        constexpr uint32_t kArgumentOffset = 5 * sizeof(uint32_t);
        constexpr uint32_t kCommandBytes = kArgumentOffset + sizeof(MeshIndirectRecord);
        constexpr uint32_t kSize = 64;
        constexpr AccessScope kWrite{PipelineStage::ComputeShader, Access::ShaderReadWrite};
        constexpr AccessScope kRead{PipelineStage::MeshShader, Access::ShaderRead};
        constexpr AccessScope kIndirect{PipelineStage::DrawIndirect, Access::IndirectArgumentRead};
        constexpr AccessScope kCopy{PipelineStage::Copy, Access::CopyRead};
        constexpr AccessScope kColor{PipelineStage::ColorAttachmentOutput,
                                     Access::ColorAttachmentWrite};

        struct Input
        {
            const char* name;
            uint32_t mask;
            uint32_t capacity;
            uint32_t countWord;
            bool stale = false;
            uint32_t groupLimit = kCapacity;
        };

        constexpr Input kInputs[]{{"A", 1, kCapacity, 0},
                                  {"AOne", 1, kCapacity, 1},
                                  {"B", 2, kCapacity, 1},
                                  {"stale", 2, kCapacity, 1, true},
                                  {"B2", 2, kCapacity, 1},
                                  {"empty", 0, kCapacity, 1},
                                  {"full", 3, kCapacity, 1},
                                  {"overflow", 3, kFaces, 1},
                                  {"clamped", 3, kCapacity, 1, false, kFaces},
                                  {"restore", 3, kCapacity, 1}};

        void Save(const Input& input, const char* suffix, std::span<const std::byte> bytes)
        {
            const auto path =
                std::filesystem::path("mesh-results") / (std::string(input.name) + suffix);
            std::ofstream file(path, std::ios::binary);
            file.exceptions(std::ios::failbit | std::ios::badbit);
            file.write(reinterpret_cast<const char*>(bytes.data()),
                       static_cast<std::streamsize>(bytes.size()));
            file.close();
        }

        ReadbackRecord Copy(CommandList& list, BufferHandle source, BufferHandle destination,
                            AccessScope before, uint32_t size)
        {
            Check(list.Barrier(source, before, kCopy));
            const auto record = Take(list.CopyBufferToReadback(source, destination, {0, 0, size}));
            Check(list.Barrier(destination, {PipelineStage::Copy, Access::CopyWrite},
                               {PipelineStage::Host, Access::HostRead}));
            return record;
        }

        void ExpectInvalid(const std::optional<RhiError>& error)
        {
            core::Require(error && error->kind == RhiErrorKind::InvalidUsage,
                          "missing mesh rejection");
            std::cout << "Rejected " << FormatError(*error) << '\n';
        }

        void CheckDisabled(Device& device)
        {
            auto& queue = device.GetGraphicsQueue();
            auto list = Take(queue.Begin());
            const auto target = Take(device.CreateTexture({kSize, kSize}));
            const auto work = Take(
                device.CreateBuffer({kListBytes, MemoryUsage::GpuOnly, BufferUsage::ShaderRead}));
            ExpectInvalid(list.Barrier(work.GetHandle(), {}, kRead));
            ExpectInvalid(
                list.Barrier(work.GetHandle(), {},
                             {kRead.stage | PipelineStage::FragmentShader, Access::ShaderRead}));
            Check(list.Barrier(target.GetHandle(),
                               {ImageLayout::Undefined, ImageLayout::ColorAttachment, {}, kColor}));
            Check(list.BeginRendering(target.GetHandle(), {}));
            ExpectInvalid(list.DrawMeshIndirect({}, {}, {}));
            Check(list.EndRendering());
            Take(queue.Cancel(std::move(list)));
        }
    }

    void CheckMeshIndirect(Device& device, const MeshPipelineDesc& desc, const MeshWorkInput& input)
    {
        const auto info = *device.GetBindlessInfo();
        if (!info.meshShader)
        {
            CheckDisabled(device);
            return;
        }
        const auto& limits = *info.meshShader;
        const auto groupLimit = std::min(limits.groupCount[0], limits.totalGroupCount);
        core::Require(groupLimit >= kCapacity && limits.groupCount[1] && limits.groupCount[2],
                      "mesh grid too small");
        std::cout << "mesh grid=" << limits.groupCount[0] << ',' << limits.groupCount[1] << ','
                  << limits.groupCount[2] << " total=" << limits.totalGroupCount << '\n';
        const auto container = drawprobe::TakeShader(shader::ShaderContainer::Open(input.producer));
        const auto cs = drawprobe::FindStage(
            container, {generate::kProgramId, generate::kLayoutSignature},
            generate::kDefaultVariantId, shader::ShaderStage::Compute, info.strategy);
        const auto compute = Take(device.CreateComputePipeline(
            {drawprobe::DescribeStage(cs, ShaderStage::Compute, info.strategy, 0,
                                      sizeof(MeshWorkPush)),
             cs.threadGroupSize}));
        // Two uint4 identities, then four clip-space float4 vertices for each face.
        constexpr uint32_t sceneBytes = (2 + 4 * kCapacity) * kItemBytes;
        core::Require(input.scene.size() == sceneBytes, "invalid two-cube scene size");
        const auto scene =
            Take(device.CreateBuffer({sceneBytes, MemoryUsage::Dynamic, BufferUsage::ShaderRead}));
        Check(device.WriteBuffer(scene.GetHandle(), 0, input.scene));
        const auto sceneView = Take(device.CreateRawBufferSrv(scene.GetHandle(), {0, sceneBytes}));
        const auto index = [&](const auto& view)
        { return Take(device.GetBindlessIndex(view.GetHandle())).GetValue(); };
        const auto makeList = [&]
        {
            return Take(
                device.CreateBuffer({kListBytes, MemoryUsage::GpuOnly,
                                     BufferUsage::ShaderReadWrite | BufferUsage::ShaderRead |
                                         BufferUsage::CopySource}));
        };
        const auto first = makeList();
        const auto oldView = Take(device.CreateRawBufferSrv(first.GetHandle(), {0, kListBytes}));
        const TextureDesc target{kSize, kSize};
        const auto footprint = Take(device.GetCopyFootprint(target));
        const bool stats = input.readback != MeshReadback::ColorOnly;
        const bool markers = input.readback == MeshReadback::Identities;
        core::Require(std::filesystem::create_directory("mesh-results"),
                      "use a fresh mesh output directory");
        auto& queue = device.GetGraphicsQueue();
        for (const auto& sample : kInputs)
        {
            const bool keep = &sample == kInputs;
            auto pipeline = Take(device.CreateMeshPipeline(desc));
            const auto current = keep ? OwnedBuffer{} : makeList();
            const auto work = keep ? first.GetHandle() : current.GetHandle();
            const auto workUav =
                Take(device.CreateStructuredBufferUav(work, {0, kListBytes}, sizeof(uint32_t)));
            const auto workSrv = Take(device.CreateRawBufferSrv(work, {0, kListBytes}));
            const auto& source = sample.stale ? oldView : workSrv;
            auto args =
                Take(device.CreateBuffer({kCommandBytes, MemoryUsage::GpuOnly,
                                          BufferUsage::ShaderReadWrite | BufferUsage::CopySource |
                                              BufferUsage::IndirectArgument}));
            auto argsUav = Take(device.CreateStructuredBufferUav(
                args.GetHandle(), {0, kCommandBytes}, sizeof(uint32_t)));
            const drawprobe::OffscreenResult result(device, target, footprint);
            const std::array<DescriptorReference, 3> writes{
                sceneView.GetHandle(), workUav.GetHandle(), argsUav.GetHandle()};
            const std::array<DescriptorReference, 2> reads{sceneView.GetHandle(),
                                                           source.GetHandle()};
            const MeshWorkPush prepare{index(sceneView),
                                       index(workUav),
                                       index(argsUav),
                                       sample.mask,
                                       sample.capacity,
                                       std::min(groupLimit, sample.groupLimit),
                                       0,
                                       sample.countWord};
            const MeshWorkPush consume{
                .sceneIndex = index(sceneView), .listIndex = index(source), .marker = markers};
            auto list = Take(queue.Begin());
            Check(list.Dispatch(compute.GetHandle(),
                                {.push = core::Bytes(prepare), .descriptors = writes}, {1, 1, 1}));
            Check(list.Barrier(work, kWrite, kRead));
            Check(list.Barrier(args.GetHandle(), kWrite, kIndirect));
            const auto texture = result.texture.GetHandle();
            Check(list.Barrier(texture,
                               {ImageLayout::Undefined, ImageLayout::ColorAttachment, {}, kColor}));
            Check(list.BeginRendering(texture, {0, 0, 1, 1}));
            const BindingArguments bindings{.push = core::Bytes(consume), .descriptors = reads};
            const DrawMeshIndirectArguments command{
                args.GetHandle(), kArgumentOffset, {0, 0, kSize, kSize}, {0, 0, kSize, kSize}};
            if (keep && stats)
            {
                auto bad = command;
                ++bad.offsetBytes;
                ExpectInvalid(list.DrawMeshIndirect(pipeline.GetHandle(), bindings, bad));
                bad.offsetBytes = kArgumentOffset + sizeof(uint32_t);
                ExpectInvalid(list.DrawMeshIndirect(pipeline.GetHandle(), bindings, bad));
                bad = command;
                bad.buffer = work;
                ExpectInvalid(list.DrawMeshIndirect(pipeline.GetHandle(), bindings, bad));
            }
            Check(list.DrawMeshIndirect(pipeline.GetHandle(), bindings, command));
            Check(list.EndRendering());
            const auto image = result.Copy(list, {0, footprint.rowPitchBytes});
            OwnedBuffer items, words;
            std::optional<ReadbackRecord> listCopy, argumentCopy;
            if (stats)
            {
                items = Take(device.CreateReadbackBuffer(kListBytes));
                words = Take(device.CreateReadbackBuffer(kCommandBytes));
                listCopy = Copy(list, work, items.GetHandle(), kRead, kListBytes);
                argumentCopy =
                    Copy(list, args.GetHandle(), words.GetHandle(), kIndirect, kCommandBytes);
                if (keep)
                {
                    Check(list.Barrier(work, kCopy, kRead));
                }
            }
            auto gate = keep && stats ? BlockQueue(device, result.readback.GetHandle()) : nullptr;
            const auto point = Take(queue.Submit(std::move(list)));
            pipeline.Reset();
            argsUav.Reset();
            args.Reset();
            if (gate)
            {
                core::Require(Take(queue.Query(point)) == CompletionStatus::Pending &&
                                  detail::RhiTestAccess::PipelineCount<MeshPipelineHandle>(queue) ==
                                      1,
                              "lost pending mesh pipeline");
                std::cout << "mesh pipeline pending after owner release\n";
                gate->Release();
            }
            core::Require(Take(queue.Wait(point, detail::kGraphicsWaitTimeoutNs)) ==
                              CompletionStatus::Completed,
                          "mesh submission timed out");
            core::Require(!detail::RhiTestAccess::PipelineCount<MeshPipelineHandle>(queue),
                          "mesh pipeline not retired");
            std::cout << sample.name << " completed=" << point.GetValue()
                      << " workUav=" << prepare.listIndex << " workSrv=" << index(workSrv)
                      << " selected=" << consume.listIndex << " args=" << prepare.argumentIndex
                      << " stats=" << stats << " markers=" << markers << '\n';
            const auto pixels = Take(device.MapReadback(result.readback.GetHandle(), image));
            std::vector<std::byte> rgba;
            for (uint32_t y = 0; y < kSize; ++y)
            {
                const auto row = pixels.GetBytes().subspan(y * footprint.rowPitchBytes,
                                                           kSize * sizeof(drawprobe::Pixel));
                rgba.insert(rgba.end(), row.begin(), row.end());
            }
            Save(sample, ".rgba", rgba);
            if (stats)
            {
                Save(sample, ".work",
                     Take(device.MapReadback(items.GetHandle(), *listCopy)).GetBytes());
                Save(sample, ".args",
                     Take(device.MapReadback(words.GetHandle(), *argumentCopy)).GetBytes());
            }
        }
    }
}
