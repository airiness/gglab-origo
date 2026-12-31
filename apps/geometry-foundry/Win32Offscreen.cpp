#include "Win32Offscreen.h"

#include <charconv>

namespace origo::foundry
{
    namespace
    {
        template <typename T> T Number(std::string_view text)
        {
            T value{};
            const auto end = text.data() + text.size();
            const auto result = std::from_chars(text.data(), end, value);
            Require(result.ec == std::errc{} && result.ptr == end, "Expected an unsigned integer");
            return value;
        }
    }
}

int main(int argc, char** argv)
try
{
    using namespace origo;
    using namespace foundry;
    Require(argc >= 7, "Expected vulkan|d3d12 adapter case recipe destination mode [options]");
    const std::string_view mode = argv[6];
    Plan plan{argv[3], argv[4], argv[5], mode != "plain", mode == "limited" ? 1u : 8u, true};
    if (plan.IsPressure())
    {
        plan.workGroups = 2;
        Require((mode == "plain" && argc == 7) || (mode == "statistics" && argc == 8) ||
                    (mode == "capture" && (argc == 8 || argc == 9)),
                "Expected plain, statistics C or capture C [pair-budget-bytes]");
        if (plan.observe)
        {
            plan.workCapacity = Number<uint32_t>(argv[7]);
            Require(*plan.workCapacity <= plan.PressureMaps(), "Capacity exceeds the material map");
        }
        if (mode == "statistics")
        {
            plan.inspection = render::GeometryWorkInspection::Statistics;
        }
        if (argc == 9)
        {
            plan.pairBudget = Number<uint64_t>(argv[8]);
        }
    }
    else
    {
        Require(mode == "plain" || mode == "capture" ||
                    (mode == "limited" && plan.name == "bindings"),
                "Expected plain, capture or limited (bindings only)");
        Require(argc == 7 || (argc == 8 && std::string_view(argv[7]) == "--no-output"),
                "Unexpected options");
        plan.output = argc == 7;
    }
    WithDevice(argv[1], argv[2], plan.observe,
               [&](rhi::Device& device, const render::SceneShaderArtifacts& shaders)
               { ReplayOffscreen(plan, device, shaders); });
    return 0;
}
catch (const std::exception& error)
{
    std::cerr << error.what() << '\n';
    return 1;
}
