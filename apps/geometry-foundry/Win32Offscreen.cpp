#include "Win32Offscreen.h"

int main(int argc, char** argv)
try
{
    using namespace origo;
    using namespace foundry;
    const auto plan = ParsePlan(argc, argv);
#if !ORIGO_FOUNDRY_CAPTURE
    Require(!plan.observe, "Capture components were disabled");
#endif
    WithDevice(
        argv[1], argv[2], plan.NeedsDetailedShaders(),
        [&](rhi::Device& device, const render::SceneShaderArtifacts& shaders)
        { ReplayOffscreen(plan, device, shaders); }, plan.mesh.has_value());
    return 0;
}
catch (const std::exception& error)
{
    std::cerr << error.what() << '\n';
    return 1;
}
