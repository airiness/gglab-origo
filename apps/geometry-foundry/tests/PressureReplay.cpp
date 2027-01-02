#include "window/Storm.h"

#include <origo/core/BinaryFile.h>
#include <origo/rhi/test/TestDevice.h>

namespace
{
    using namespace origo;
    using namespace foundry;
    using rhi::test::TestDevice;

    // The fake executes no shaders. Supply only the ranges that the real host maps.
    TestDevice* backend;
    std::vector<std::vector<std::byte>> readbacks;
    size_t supplied = 0;

    void SupplyReadbacks()
    {
        const auto ids = backend->GetReadbackIds();
        while (supplied < ids.size() && supplied < readbacks.size())
        {
            backend->SetReadbackBytes(ids[supplied], readbacks[supplied]);
            ++supplied;
        }
    }

    void Window(Storm& storm, TestDevice& fixture, render::SceneSession& session,
                const std::vector<WorkPlan>& plans, std::string_view mode)
    {
        auto& device = fixture.GetDevice();
        auto chain = fixture.MakeSwapchain({64, 64});
        app::WindowSubmission output(device, chain, "Scripted pressure");
        fixture.SkipNextAcquire(rhi::AcquireStatus::Timeout);
        fixture.RejectNextPresent();
        auto draw = [&] { storm.WindowFrame(device, session, output, chain.GetInfo(), nullptr); };
        draw();
        Require(!storm.sequence && !output.IsPending(), "Skipped acquire advanced the scene");
        if (mode == "reject")
            fixture.RejectSubmitAfter(1);
        const auto count = mode == "cancel" ? size_t{1} : plans.size();
        for (size_t i = 0; i < count; ++i)
        {
            if (storm.live)
                storm.pressure->plan = plans.at(i);
            try
            {
                draw();
            }
            catch (const std::runtime_error& error)
            {
                if (mode != "reject" || !storm.sequence || output.IsPending() ||
                    !std::string_view(error.what()).starts_with("submit output submission:"))
                    throw;
                break;
            }
            Require(storm.sequence == i + 1 && fixture.GetPresentAttempts() == i + 2 &&
                        !output.IsPending(),
                    "Present retry consumed another frame");
            if (mode == "reject")
                throw std::runtime_error("Output rejection was ignored");
        }
        if (storm.outputPoint)
            fixture.Complete(*storm.outputPoint);
        Require(!std::move(chain).Shutdown(), "Swapchain close");
    }

    int Record(int argc, char** argv)
    {
        Require(argc == 8,
                "Expected deployment, recording, output, inputs, mode, path and inspection");
        const std::string_view mode = argv[5];
        const bool offscreen = mode == "offscreen";
        const bool live = mode == "live";
        const bool mesh = std::string_view(argv[6]) == "mesh";
        const bool observe = std::string_view(argv[7]) == "observe";
        Storm storm({.replay = live ? fs::path{} : fs::path{argv[2]},
                     .output = argv[3],
                     .observe = observe,
                     .exitAtEnd = true,
                     .hideControls = true,
                     .pressure = live,
                     .mesh = mesh,
                     .offscreen = offscreen});
        Pressure schedule;
        const auto data = Json::parse(std::ifstream(std::string(argv[2]) + ".views"));
        schedule.LoadPlan(data.at("pressure"), data.at("ticks").size());
        constexpr rhi::MeshShaderLimits limits{
            {128, 128, 128}, 128, 256, 256, 32768, 16384, {65535, 65535, 65535}, 1u << 22};

        TestDevice fixture(rhi::BindlessDesc{1024, 16, mesh}, !offscreen, 8 * 1024 * 1024, limits);
        auto& device = fixture.GetDevice();
        const fs::path inputs = argv[4];
        for (size_t i = 0;; ++i)
        {
            const auto path = inputs / std::to_string(i);
            if (!fs::exists(path))
            {
                break;
            }
            readbacks.push_back(Check(core::ReadBinaryFile(path)));
        }
        backend = &fixture;
        fixture.SetAfterSubmit(SupplyReadbacks);

        app::RunResult result;
        RunSession(storm, device, argv[1], result,
                   [&](auto& session)
                   {
                       if (offscreen)
                           storm.ReplayPressure(device, session);
                       else
                           Window(storm, fixture, session, schedule.frames, mode);
                   });
        size_t draws = 0;
        for (size_t i = 0; i < storm.sequence; ++i)
            draws += mesh && schedule.frames[i].capacity > 0;
        Require(fixture.GetRecordedMeshDraws().size() == draws, "Unexpected indirect draw count");
        Require(supplied == readbacks.size() && supplied == fixture.GetReadbackIds().size(),
                "Readback inventory");
        Require(!std::move(device).Shutdown() && !fixture.HasBackendViolations(), "Dirty shutdown");
        storm.Seal(!live && !storm.end);
        return 0;
    }
}

int main(int argc, char** argv)
try
{
    return Record(argc, argv);
}
catch (const std::exception& error)
{
    std::cerr << error.what() << '\n';
    return 1;
}
