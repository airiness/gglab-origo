#include "BindlessRhiProbe.h"
#include "DrawProbeSupport.h"
#include "ReverseZShared.h"

#include <BindlessProbe/ReverseZ.h>
#include <origo/core/Require.h>
#include <origo/math/Math.h>

#include <bit>
#include <numbers>
#include <vector>

namespace origo::rhi::test
{
    namespace
    {
        using BindlessProbeAbi::ReverseZDraw;
        using BindlessProbeAbi::ReverseZPass;
        using BindlessProbeAbi::ReverseZVertex;
        using drawprobe::CheckPixel;
        using drawprobe::DescribeStage;
        using drawprobe::FindStage;
        using drawprobe::OffscreenResult;
        using drawprobe::Pixel;
        using drawprobe::TakeShader;
        using tests::Check;
        using tests::Take;
        namespace ids = shader::ids::BindlessProbe::ReverseZ;

        static_assert(sizeof(ReverseZVertex) == 16);
        static_assert(ids::kDefaultVertexPassSizeBytes == sizeof(ReverseZPass) &&
                      ids::kDefaultFragmentPassSizeBytes == sizeof(ReverseZPass));
        static_assert(ids::kDefaultVertexPushSizeBytes == sizeof(ReverseZDraw) &&
                      ids::kDefaultFragmentPushSizeBytes == sizeof(ReverseZDraw));
        static_assert(sizeof(ReverseZPass) <= kPassSize);

        constexpr uint32_t kExtent = 32;
        constexpr uint32_t kVertexCount = 3;
        const TextureDesc kColorTarget{kExtent, kExtent};
        const TextureDesc kDepthTarget{kExtent, kExtent, TextureFormat::D32Float,
                                       TextureUsage::DepthAttachment};
        constexpr Scissor kFullScissor{0, 0, kExtent, kExtent};
        constexpr Scissor kLocalScissor{0, 0, 25, 24};
        constexpr float kNear = 0.5f;
        constexpr float kFar = 4 * kNear;
        constexpr Pixel kRed{255, 0, 0, 255};
        constexpr Pixel kBlue{0, 0, 255, 255};
        constexpr Pixel kGreen{0, 255, 0, 255};
        constexpr Pixel kBlack{0, 0, 0, 255};

        enum class Triangle : uint32_t
        {
            Near,
            Far,
            Coplanar
        };

        OwnedGraphicsPipeline CreateDepthPipeline(Device& device, std::span<const std::byte> bytes)
        {
            const auto container = TakeShader(shader::ShaderContainer::Open(bytes));
            const auto strategy = device.GetBindlessInfo()->strategy;
            constexpr shader::ShaderIdentity identity{ids::kProgramId, ids::kLayoutSignature};
            const auto vertex = FindStage(container, identity, ids::kDefaultVariantId,
                                          shader::ShaderStage::Vertex, strategy);
            const auto fragment = FindStage(container, identity, ids::kDefaultVariantId,
                                            shader::ShaderStage::Fragment, strategy);
            return Take(device.CreateGraphicsPipeline({
                .vertex = DescribeStage(vertex, ShaderStage::Vertex, strategy,
                                        ids::kDefaultVertexPassSizeBytes,
                                        ids::kDefaultVertexPushSizeBytes),
                .fragment = DescribeStage(fragment, ShaderStage::Fragment, strategy,
                                          ids::kDefaultFragmentPassSizeBytes,
                                          ids::kDefaultFragmentPushSizeBytes),
                .depthFormat = TextureFormat::D32Float,
            }));
        }

        std::array<ReverseZVertex, kVertexCount> MakeTriangle(const glm::mat4& projection,
                                                              float distance, float left, float top,
                                                              float right, float bottom)
        {
            const auto vertex = [&](float x, float y)
            {
                const glm::vec2 ndc{x * (2.0f / kExtent) - 1.0f, 1.0f - y * (2.0f / kExtent)};
                return ReverseZVertex{{{ndc.x * distance / projection[0][0],
                                        ndc.y * distance / projection[1][1], -distance, 1}}};
            };
            return {vertex(left, top), vertex(left, bottom), vertex(right, top)};
        }

        constexpr uint32_t PackColor(const Pixel& color)
        {
            return uint32_t{color[0]} | uint32_t{color[1]} << 8 | uint32_t{color[2]} << 16 |
                   uint32_t{color[3]} << 24;
        }

        void CheckDepth(const ReadbackBufferMapping& pixels, std::string_view label, uint32_t x,
                        uint32_t y, float expected)
        {
            Pixel encoded{};
            std::ranges::transform(drawprobe::ReadPixel(pixels, x, y), encoded.begin(),
                                   [](std::byte byte) { return std::to_integer<uint8_t>(byte); });
            const auto bits = PackColor(encoded);
            const auto depth = std::bit_cast<float>(bits);
            const auto result =
                std::format("GPU {} depth ({},{}) = {} (0x{:08x})", label, x, y, depth, bits);
            core::Require(depth == expected, result + " did not match the expected depth");
            std::cout << result << '\n';
        }
    }

    void CheckReverseZ(Device& device, std::span<const std::byte> bytes)
    {
        const auto projection =
            math::PerspectiveReverseZInfinite(std::numbers::pi_v<float> / 2, 1.0f, kNear);
        const auto nearClip = projection * glm::vec4{0, 0, -kNear, 1};
        const auto farClip = projection * glm::vec4{0, 0, -kFar, 1};
        const float nearDepth = nearClip.z / nearClip.w;
        const float farDepth = farClip.z / farClip.w;
        core::Require(nearClip.w == kNear && farClip.w == kFar && nearDepth == 1.0f &&
                          farDepth == 0.25f,
                      "reverse-Z projection did not map the near and far samples");
        std::cout << "CPU reverse-Z depths: near " << nearDepth << ", far " << farDepth << '\n';
        const ReverseZPass pass{
            std::bit_cast<shader::ColumnMajorFloat4x4>(math::ToColumnMajorArray(projection))};
        const auto constants = Take(
            device.CreateBuffer({kPassSize, MemoryUsage::Dynamic, BufferUsage::ConstantBuffer}));
        Check(device.WriteBuffer(constants.GetHandle(), 0, std::as_bytes(std::span{&pass, 1})));

        // The third triangle is coplanar with the first and extends to its right.
        const std::array vertices{MakeTriangle(projection, kNear, 7, 5, 27, 22),
                                  MakeTriangle(projection, kFar, 2, 2, 26, 26),
                                  MakeTriangle(projection, kNear, 10, 5, 30, 22)};
        constexpr std::array colors{kRed, kBlue, kGreen};
        const auto staging = Take(
            device.CreateBuffer({sizeof(vertices), MemoryUsage::Upload, BufferUsage::CopySource}));
        Check(device.WriteBuffer(staging.GetHandle(), 0, std::as_bytes(std::span{vertices})));
        const auto vertexBuffer =
            Take(device.CreateBuffer({sizeof(vertices), MemoryUsage::GpuOnly,
                                      BufferUsage::CopyDestination | BufferUsage::ShaderRead}));
        const auto buffer = vertexBuffer.GetHandle();
        const auto srv = Take(device.CreateStructuredBufferSrv(buffer, {0, sizeof(vertices)},
                                                               sizeof(ReverseZVertex)));
        const auto srvIndex = Take(device.GetBindlessIndex(srv.GetHandle())).GetValue();
        const std::array<DescriptorReference, 1> descriptors{srv.GetHandle()};
        const auto pipeline = CreateDepthPipeline(device, bytes);

        constexpr std::array nearFirst{Triangle::Near, Triangle::Far};
        constexpr std::array nearLast{Triangle::Far, Triangle::Near};
        constexpr std::array equalDepth{Triangle::Far, Triangle::Near, Triangle::Coplanar};
        struct Scenario
        {
            std::string_view name;
            std::span<const Triangle> order;
            Scissor clip;
            bool encodeDepth = false;
        };
        const std::array cases{Scenario{"Near first", nearFirst, kLocalScissor},
                               Scenario{"Near last", nearLast, kLocalScissor},
                               Scenario{"Equal depth", equalDepth, kLocalScissor},
                               Scenario{"Depth diagnostic", nearLast, kFullScissor, true}};
        const auto footprint = Take(device.GetCopyFootprint(kColorTarget));
        const BufferImageLayout layout{0, footprint.rowPitchBytes};
        std::vector<OffscreenResult> results;
        std::vector<OwnedTexture> depths;
        std::vector<ReadbackRecord> records;
        results.reserve(cases.size());
        depths.reserve(cases.size());
        records.reserve(cases.size());

        constexpr AccessScope kCopyWrite{PipelineStage::Copy, Access::CopyWrite};
        constexpr AccessScope kVertexRead{PipelineStage::VertexShader, Access::ShaderRead};
        constexpr AccessScope kColorWrite{PipelineStage::ColorAttachmentOutput,
                                          Access::ColorAttachmentWrite};
        constexpr AccessScope kDepthWrite{PipelineStage::DepthTests,
                                          Access::DepthAttachmentReadWrite};
        auto& queue = device.GetGraphicsQueue();
        auto list = Take(queue.Begin());
        Check(list.CopyBuffer(staging.GetHandle(), buffer, {0, 0, sizeof(vertices)}));
        Check(list.Barrier(buffer, kCopyWrite, kVertexRead));
        for (const auto& scenario : cases)
        {
            const auto& result = results.emplace_back(device, kColorTarget, footprint);
            const auto depth =
                depths.emplace_back(Take(device.CreateTexture(kDepthTarget))).GetHandle();
            const auto image = result.texture.GetHandle();
            Check(list.Barrier(
                image, {ImageLayout::Undefined, ImageLayout::ColorAttachment, {}, kColorWrite}));
            Check(list.Barrier(
                depth, {ImageLayout::Undefined, ImageLayout::DepthAttachment, {}, kDepthWrite}));
            Check(list.BeginRendering(image, {0, 0, 0, 1}, depth));
            for (const auto triangle : scenario.order)
            {
                const auto index = static_cast<uint32_t>(triangle);
                const ReverseZDraw push{srvIndex, index * kVertexCount, PackColor(colors[index]),
                                        uint32_t{scenario.encodeDepth}};
                Check(list.Draw(pipeline.GetHandle(),
                                {PassConstants{constants.GetHandle(), 0, kPassSize},
                                 std::as_bytes(std::span{&push, 1}), descriptors},
                                {.vertexCount = kVertexCount,
                                 .viewport = {0, 0, kExtent, kExtent},
                                 .scissor = scenario.clip}));
            }
            Check(list.EndRendering());
            records.push_back(result.Copy(list, layout));
        }
        const auto point = Take(queue.Submit(std::move(list)));
        core::Require(Take(queue.Wait(point, detail::kGraphicsWaitTimeoutNs)) ==
                          CompletionStatus::Completed,
                      "reverse-Z probe timed out");

        for (size_t index = 0; index < cases.size(); ++index)
        {
            const auto& scenario = cases[index];
            const auto pixels =
                Take(device.MapReadback(results[index].readback.GetHandle(), records[index]));
            if (scenario.encodeDepth)
            {
                CheckDepth(pixels, "near", 10, 10, 1.0f);
                CheckDepth(pixels, "far", 4, 12, 0.25f);
                CheckDepth(pixels, "near beyond local scissor", 25, 5, 1.0f);
                CheckDepth(pixels, "far beyond local scissor", 2, 24, 0.25f);
                CheckPixel(pixels, scenario.name, 18, 20, kBlack);
                continue;
            }
            CheckPixel(pixels, scenario.name, 10, 10, kRed);
            CheckPixel(pixels, scenario.name, 4, 12, kBlue);
            CheckPixel(pixels, scenario.name, 24, 5, kRed);
            CheckPixel(pixels, scenario.name, 24, 7,
                       scenario.order.back() == Triangle::Coplanar ? kGreen : kBlack);
            CheckPixel(pixels, scenario.name, 25, 5, kBlack);
            CheckPixel(pixels, scenario.name, 2, 24, kBlack);
            CheckPixel(pixels, scenario.name, 18, 20, kBlack);
        }
    }
}
