#pragma once

#include "Device.h"

#include <origo/app/ExecutionRun.h>
#include <origo/render/SceneSession.h>

#if ORIGO_MEASURE
#include <origo/app/GraphProfile.h>
#endif

namespace consumer
{
    namespace render = origo::render;
    namespace app = origo::app;

    struct Observations
    {
        Observations(rhi::Device& device, bool pressure, uint64_t captureBytes);
        void Collect(rhi::Device& device, const render::SceneViewReceipt& frame,
                     rg::SubmittedGraph& submitted, const render::SceneViewDesc& view,
                     uint64_t producerPoint, uint64_t importedColor);

        rg::ExecutionIds ids{app::NewExecutionRun()};
        rg::CommandCounts sceneCounts{}, outputCounts{};
        render::SceneExecution scene{{ids, 1, {}, &sceneCounts}};
        rg::ExecutionObservation output{ids, 1, {}, &outputCounts};
        rg::RecordingOptions options{};
#if ORIGO_MEASURE
        origo::profiling::Session cpu{ids.Run(), 1, 1, 1, 0};
        std::optional<origo::profiling::Scope> scope;
        rg::GpuTimings timings;
        rg::TimingRequest primary{timings, rg::TimingMode::Graph, {}, rg::TimingFallback::Skip};
        rg::TimingRequest composite{timings, rg::TimingMode::Graph, {}, rg::TimingFallback::Skip};
#endif
#if ORIGO_CAPTURE
        rg::CapturePool pool;
        std::optional<rg::CaptureDiagnostic> skipped;
#endif
        bool pressure;
    };
}
