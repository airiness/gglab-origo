#if defined(ORIGO_CONSUMER_APP)
#include <origo/app/Window.h>

int main()
{
    return origo::app::Window::ConsumeThreadQuit() ? 1 : 0;
}
#elif defined(ORIGO_CONSUMER_WINDOW_SUBMISSION)
#include "WindowClear.h"

int main()
{
    auto volatile acquire = &origo::app::WindowSubmission::Acquire;
    auto volatile submit = &origo::app::WindowSubmission::Submit;
    auto volatile settle = &origo::app::WindowSubmission::Settle;
    const auto clear = consumer::WindowClear(
        {.extent = {64, 64}, .format = origo::rhi::TextureFormat::Rgba8Unorm}, {0, 0, 1, 1});
    return acquire && submit && settle && clear.first.GetPasses().size() == 1 &&
                   clear.first.GetExports().size() == 1
               ? 0
               : 1;
}
#elif defined(ORIGO_CONSUMER_APP_ENTRY)
#include <origo/app/ExecutionRun.h>
#include <origo/app/Run.h>

int main()
{
    const auto first = origo::app::NewExecutionRun();
    return first && first != origo::app::NewExecutionRun() ? 0 : 1;
}
#elif defined(ORIGO_CONSUMER_GRAPH_PROFILE)
#include <origo/app/GraphProfile.h>

int main()
{
    const auto mode = origo::app::GraphTimingMode(origo::profiling::TimingDetail::Graph);
    return mode == origo::rendergraph::TimingMode::Graph ? 0 : 1;
}
#elif defined(ORIGO_CONSUMER_MEASUREMENT_REPORT)
#include <origo/app/MeasurementReport.h>

int main()
{
    return origo::app::MeasurementMode(origo::profiling::TimingDetail::Off) == "cpu" ? 0 : 1;
}
#elif defined(ORIGO_CONSUMER_GRAPH_CAPTURE)
#include <origo/app/GraphCapture.h>

int main()
{
    constexpr origo::capture::GraphId kExpected{1, 2, 3, 4, 5};
    return origo::app::GraphIdentity({1, 2, 3, 4}, 5) == kExpected ? 0 : 1;
}
#elif defined(ORIGO_CONSUMER_PROFILE_PROJECTION)
#include <origo/app/ProfileProjection.h>

int main()
{
    auto volatile sync = &origo::app::ProfileProjection::Sync;
    return sync ? 0 : 1;
}
#endif
