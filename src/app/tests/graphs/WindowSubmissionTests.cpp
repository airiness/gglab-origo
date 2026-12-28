#include "../consumer/WindowClear.h"

#include <origo/core/Require.h>
#include <origo/rhi/test/ResultTestSupport.h>
#include <origo/rhi/test/TestWindow.h>

#include <chrono>
#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <thread>

namespace
{
    using namespace origo;
    using core::Require;
    using rhi::tests::Take;
    namespace rg = rendergraph;
    using Clock = std::chrono::steady_clock;
    constexpr auto kTimeout = std::chrono::seconds(5);

    void Acquire(app::WindowSubmission& output)
    {
        const auto deadline = Clock::now() + kTimeout;
        while (const auto skip = output.Acquire())
        {
            Require(*skip != rhi::AcquireStatus::OutOfDate && Clock::now() < deadline,
                    "Unable to acquire a current window image");
            std::this_thread::yield();
        }
    }

    std::optional<rhi::PresentStatus> Settle(app::WindowSubmission& output)
    {
        const auto deadline = Clock::now() + kTimeout;
        while (output.IsPending())
        {
            if (const auto status = output.Settle())
            {
                return status;
            }
            Require(Clock::now() < deadline, "Timed out settling a window image");
            std::this_thread::yield();
        }
        return {};
    }

    void CheckOutput(platform::Win32Window&, rhi::Device& device, rhi::Swapchain& chain)
    {
        app::WindowSubmission output(device, chain, "Clear");
        try
        {
            Acquire(output);
            Require(!output.HasPendingBatch() && !Settle(output),
                    "Returning a raw acquisition reported an output");

            const auto [blue, clear] = consumer::WindowClear(chain.GetInfo(), {0, 0, 1, 1});
            const std::array reject{rg::PassCallback{
                clear,
                rg::GraphicsCallback{[](rg::GraphicsContext&)
                                     { throw std::runtime_error("cancel recorded clear"); }}}};
            rg::GraphRunRecord cancelled;
            Acquire(output);
            try
            {
                static_cast<void>(output.Submit(blue, {}, reject, &cancelled));
                throw std::runtime_error("Expected recording failure");
            }
            catch (const std::runtime_error& error)
            {
                Require(std::string_view(error.what()).ends_with("cancel recorded clear") &&
                            output.HasPendingBatch(),
                        "Did not retain the recorded clear for cancellation");
            }
            Require(!Settle(output) && !output.HasPendingBatch() && !cancelled.point,
                    "Cancelled recording published an output");
            std::cout << "Returned raw and recorded images without business output\n";

            const auto present = [&](const rg::ExecutionPlan& plan)
            {
                Acquire(output);
                rg::GraphRunRecord run;
                const auto point = output.Submit(plan, {}, {}, &run);
                Require(!output.HasPendingBatch() && output.IsPending() && run.point &&
                            run.point->GetValue() == point.GetValue() && run.passes.size() == 1,
                        "Clear was not submitted exactly once");
                const auto status = Settle(output);
                Require(status && *status != rhi::PresentStatus::OutOfDate && !output.IsPending(),
                        "Missing clear presentation");
                auto& queue = device.GetGraphicsQueue();
                constexpr auto timeoutNs =
                    std::chrono::duration_cast<std::chrono::nanoseconds>(kTimeout).count();
                Require(queue.Owns(point) &&
                            Take(queue.Wait(point, timeoutNs)) ==
                                rhi::CompletionStatus::Completed &&
                            Take(queue.Query(point)) == rhi::CompletionStatus::Completed,
                        "Incomplete clear");
                return point.GetValue();
            };
            const auto first = present(blue);
            const auto second = present(consumer::WindowClear(chain.GetInfo(), {1, 0, 0, 1}).first);
            Require(second == first + 1, "Unexpected submission between clears");
            std::cout << "Presented and completed blue=" << first << " red=" << second << '\n';
        }
        catch (const std::exception& error)
        {
            if (output.IsPending())
            {
                // A failing assertion must not destroy an outstanding list or image.
                std::cerr << error.what() << std::endl;
                std::_Exit(EXIT_FAILURE);
            }
            throw;
        }
    }
}

int main(int argc, char** argv)
try
{
    using namespace origo;
    core::Require(argc == 2 || argc == 3, "Expected vulkan|d3d12 [adapter]");
    const std::string_view name = argv[1];
    core::Require(name == "vulkan" || name == "d3d12", "Unknown backend");
    const auto backend = name == "vulkan" ? rhi::BackendKind::Vulkan : rhi::BackendKind::D3D12;
    const auto adapter = argc == 3 ? rhi::ParseAdapterRequest(argv[2]) : std::nullopt;
    core::Require(argc == 2 || adapter.has_value(), "Invalid adapter");
    return rhi::tests::WithTestWindow(backend, adapter, {}, {}, CheckOutput);
}
catch (const std::exception& error)
{
    std::cerr << error.what() << '\n';
    return 1;
}
