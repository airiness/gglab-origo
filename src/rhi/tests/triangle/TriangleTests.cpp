#include <origo/core/Platform.h>
#include <origo/rhi/test/ResultTestSupport.h>
#include <origo/rhi/test/TriangleCapture.h>

#if ORIGO_PLATFORM(WINDOWS)
#include "../WindowLifecycle.h"
#endif

namespace
{
    using namespace origo::rhi;
    using namespace origo::rhi::tests;

    void DrawTriangle(const TriangleCapture& capture, std::string_view)
    {
        constexpr AccessScope colorWrite{PipelineStage::ColorAttachmentOutput,
                                         Access::ColorAttachmentWrite};
        auto target = Take(capture.device.CreateTexture(kTriangleColor));
        auto& queue = capture.device.GetGraphicsQueue();
        auto list = Take(queue.Begin());
        const auto color = target.GetHandle();
        Check(list.Barrier(color, {ImageLayout::Undefined,
                                   ImageLayout::ColorAttachment,
                                   {PipelineStage::None, Access::None},
                                   colorWrite}));
        Check(list.BeginRendering(color, kTriangleClear));
        Check(list.Draw(capture.pipeline, {},
                        {.vertexCount = 3,
                         .viewport = {0, 0, static_cast<float>(kTriangleExtent.width),
                                      static_cast<float>(kTriangleExtent.height)},
                         .scissor = {0, 0, kTriangleExtent.width, kTriangleExtent.height}}));
        Check(list.EndRendering());
        Check(list.Barrier(color, {ImageLayout::ColorAttachment,
                                   ImageLayout::CopySource,
                                   colorWrite,
                                   {PipelineStage::Copy, Access::CopyRead}}));
        const auto record = Take(list.CopyTextureToBuffer(color, capture.readback, capture.layout));
        Check(list.Barrier(capture.readback, {PipelineStage::Copy, Access::CopyWrite},
                           {PipelineStage::Host, Access::HostRead}));
        auto result = queue.Submit(std::move(list));
        if (auto* rejected = std::get_if<NotEnqueued>(&result))
        {
            CheckError(rejected->error);
        }
        capture.Read(Take(std::move(result)), record);
    }
}

int main(int argc, char** argv)
{
#if ORIGO_PLATFORM(WINDOWS)
    return RunTriangle(argc, argv, TrianglePath::Manual, DrawTriangle, RunWindow);
#else
    return RunTriangle(argc, argv, TrianglePath::Manual, DrawTriangle);
#endif
}
