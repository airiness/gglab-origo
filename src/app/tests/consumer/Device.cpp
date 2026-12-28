#include "Device.h"

#include <thread>

namespace consumer
{
    void Complete(rhi::Queue& queue, rhi::SyncPoint point)
    {
        constexpr auto kTimeoutNs =
            std::chrono::duration_cast<std::chrono::nanoseconds>(kTimeout).count();
        Require(queue.Owns(point) &&
                    Take(queue.Wait(point, kTimeoutNs)) == rhi::CompletionStatus::Completed &&
                    Take(queue.Query(point)) == rhi::CompletionStatus::Completed,
                "Incomplete graphics work");
        std::cout << "completed=" << point.GetValue() << '\n';
    }

    void Cancel(rg::ExecutionBatch& batch)
    {
        const auto deadline = std::chrono::steady_clock::now() + kTimeout;
        while (const auto error = batch.Cancel())
        {
            if (!batch.HasPendingList())
            {
                throw std::runtime_error(rhi::FormatError(*error));
            }
            if (std::chrono::steady_clock::now() >= deadline)
            {
                StopPending("Timed out cancelling an unsubmitted graph");
            }
            std::this_thread::yield();
        }
    }

    rg::SubmittedGraph Submit(rg::ExecutionBatch& batch, rg::ExecutionObservation* observation)
    {
        if (const auto& error = batch.GetRecordingError())
        {
            // Cancellation preserves the recording error. Release the list before allocating.
            Cancel(batch);
            throw std::runtime_error(rhi::FormatError(*error));
        }
        auto result = batch.Submit(observation);
        if (auto* rejected = std::get_if<rg::SubmitNotEnqueued>(&result))
        {
            Cancel(batch);
            throw std::runtime_error(rhi::FormatError(rejected->error));
        }
        if (batch.HasPendingList())
        {
            Cancel(batch);
        }
        return Take(std::move(result));
    }
}

int main(int argc, char** argv)
try
{
    using namespace consumer;
    const bool pressure = argc == 3 && std::string_view(argv[2]) == "--pressure";
    Require(argc == 2 || pressure, "Expected adapter UUID or luid:<hex> [--pressure]");
    const auto request = rhi::ParseAdapterRequest(argv[1]);
    Require(request.has_value(), "Invalid adapter");
#if ORIGO_RHI_HAS_D3D12
    constexpr auto kBackend = rhi::BackendKind::D3D12;
#else
    constexpr auto kBackend = rhi::BackendKind::Vulkan;
#endif
    auto instance = Take(rhi::Instance::Create({kBackend}));
    for (const auto& detail : instance.GetBackendDetails())
    {
        std::cout << detail.key << '=' << detail.value << '\n';
    }
    std::optional<rhi::BindlessDesc> bindings;
#if defined(ORIGO_CONSUMER_OFFSCREEN)
    // A single resident table and a single view fit this small heap.
    bindings = rhi::BindlessDesc{256, 8};
#endif
    auto selection =
        rhi::SelectAdapters(Take(instance.EnumerateAdapters({.bindless = bindings})), request);
    auto device = Take(rhi::CreateOnSelectedAdapter<rhi::Device>(
        selection, "offscreen", [&](const rhi::AdapterId& id)
        { return instance.CreateDevice(id, {.bindless = bindings}); }));
    const auto& info = device.GetAdapterInfo();
    std::cout << "adapter=" << info.name << " request=" << rhi::FormatAdapterRequest(*request);
    if (info.deviceLuid)
    {
        std::cout << " luid=" << rhi::FormatAdapterLuid(*info.deviceLuid);
    }
    if (info.deviceUuid)
    {
        std::cout << " uuid=" << rhi::FormatAdapterUuid(*info.deviceUuid);
    }
    if (info.driver)
    {
        std::cout << " driver=" << info.driver->name << " " << info.driver->info;
    }
    std::cout << '\n';
    for (const auto& detail : info.backendDetails)
    {
        std::cout << detail.key << '=' << detail.value << '\n';
    }
    try
    {
        Run(device, pressure);
    }
    catch (...)
    {
        if (auto error = std::move(device).Shutdown())
        {
            std::cerr << rhi::FormatError(*error) << '\n';
        }
        throw;
    }
    if (auto error = std::move(device).Shutdown())
    {
        throw std::runtime_error(rhi::FormatError(*error));
    }
    std::cout << "shutdown=ok\n";
    return 0;
}
catch (const std::exception& error)
{
    std::cerr << error.what() << '\n';
    return 1;
}
