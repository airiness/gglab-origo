#include "SceneFrameStorage.h"

#include <origo/rhi/test/TestDevice.h>

#include <iostream>
#include <stdexcept>

namespace
{
    using namespace origo::render;
    using namespace origo::render::detail;
    namespace rhi = origo::rhi;

    void Require(bool condition, const char* message)
    {
        if (!condition)
        {
            throw std::runtime_error(message);
        }
    }

    void CheckFrameSlots()
    {
        rhi::test::TestDevice fixture(rhi::BindlessDesc{128, 32});
        auto& device = fixture.GetDevice();
        auto storage = std::get<std::unique_ptr<SceneFrameStorage>>(
            SceneFrameStorage::Create(device, {5, 2, 2, 2}, 2));

        FrozenSceneUpdate update{.revision = 1};
        update.instances.push_back({0, 1, {.generation = 1}});
        update.materials.push_back({0, 1, {.generation = 1}});
        constexpr std::array descriptors{1u, 2u, 3u, 4u};
        const auto first = std::get<PreparedSceneFrame>(storage->Prepare(update, descriptors, 1));
        Require(first.updates && first.root.handle != first.updates->handle,
                "The root and scatter input must be physically separate");
        const auto rootDesc = std::get<rhi::BufferDesc>(device.GetBufferDesc(first.root.handle));
        const auto inputDesc =
            std::get<rhi::BufferDesc>(device.GetBufferDesc(first.updates->handle));
        Require(rootDesc.memoryUsage == rhi::MemoryUsage::Dynamic &&
                    rootDesc.usage == rhi::BufferUsage::ConstantBuffer &&
                    inputDesc.memoryUsage == rhi::MemoryUsage::Dynamic &&
                    inputDesc.usage == rhi::BufferUsage::ShaderRead,
                "Each frame buffer must use its corresponding dynamic RHI type");
        const auto before = first.root.imported.get().GetSnapshot();
        const auto& input = first.updates->imported.get().GetSnapshot();
        Require(before.stateRevision == 1 && before.ranges.size() == 1 &&
                    std::get<rhi::BufferRange>(before.ranges[0].range) ==
                        rhi::BufferRange{0, first.root.sizeBytes} &&
                    input.stateRevision == 2 && input.ranges.size() == 2,
                "Every range must appear in the final snapshot for its own physical buffer");
        for (std::size_t i = 0; i < input.ranges.size(); ++i)
        {
            const auto& batch = first.scatter.batches[i];
            Require(std::get<rhi::BufferRange>(input.ranges[i].range) ==
                        rhi::BufferRange{batch.offsetBytes, batch.sizeBytes},
                    "Inter-batch padding must stay outside the imported upload ranges");
        }

        const FrozenSceneUpdate readOnly{.revision = 1};
        const auto second =
            std::get<PreparedSceneFrame>(storage->Prepare(readOnly, descriptors, 2));
        Require(second.root.handle != first.root.handle && !second.updates,
                "An outstanding root must occupy its own slot and read-only work has no scatter");
        const auto checkInUse = [&]
        {
            const auto result = storage->Prepare(update, descriptors, 3);
            const auto* error = std::get_if<SceneError>(&result);
            Require(error && error->kind == SceneErrorKind::InUse,
                    "Occupied slots must return InUse");
            Require(first.root.imported.get().GetSnapshot() == before,
                    "Backpressure must preserve the original prepared contents");
        };
        checkInUse();
        Require(storage->Settle(first.token, SceneSubmitStatus::NotEnqueued),
                "A retryable submission must keep the frame lease");
        checkInUse();
        Require(storage->Settle(first.token, SceneSubmitStatus::CancelPending),
                "Pending cancellation must keep the frame lease");
        checkInUse();

        auto& queue = device.GetGraphicsQueue();
        auto list = std::get<rhi::CommandList>(queue.Begin());
        const auto point = std::get<rhi::SyncPoint>(queue.Submit(std::move(list)));
        Require(storage->Settle(first.token, SceneSubmitStatus::Submitted, point),
                "A successful submission must record its completion point");
        checkInUse();
        fixture.Complete(point);
        const auto recycled =
            std::get<PreparedSceneFrame>(storage->Prepare(update, descriptors, 3));
        Require(recycled.root.handle == first.root.handle && recycled.token != first.token &&
                    !storage->Settle(first.token, SceneSubmitStatus::Cancelled),
                "Completion enables reuse with a fresh token and rejects stale settlement");

        Require(storage->Settle(second.token, SceneSubmitStatus::Cancelled),
                "Confirmed cancellation must release the other slot");
        const auto cancelled =
            std::get<PreparedSceneFrame>(storage->Prepare(readOnly, descriptors, 4));
        Require(cancelled.root.handle == second.root.handle && cancelled.token != second.token,
                "A cancelled slot can be immediately reused");
        Require(storage->Settle(cancelled.token, SceneSubmitStatus::ExecutionUnknown) &&
                    storage->Settle(recycled.token, SceneSubmitStatus::Cancelled),
                "Unknown execution quarantines its frame slot");
        const auto last = std::get<PreparedSceneFrame>(storage->Prepare(readOnly, descriptors, 5));
        Require(last.root.handle == recycled.root.handle &&
                    std::holds_alternative<SceneError>(storage->Prepare(update, descriptors, 6)) &&
                    storage->Settle(last.token, SceneSubmitStatus::Cancelled),
                "A quarantined slot must never be reused");

        auto other = std::get<std::unique_ptr<SceneFrameStorage>>(
            SceneFrameStorage::Create(device, {5, 2, 2, 2}, 1));
        const auto foreign = std::get<PreparedSceneFrame>(other->Prepare(readOnly, descriptors, 6));
        Require(!other->Settle(first.token, SceneSubmitStatus::Cancelled) &&
                    other->Settle(foreign.token, SceneSubmitStatus::Cancelled),
                "An otherwise matching token belongs to its original frame storage");
        Require(!fixture.HasBackendViolations(),
                "Frame storage must honor dynamic buffer lifetimes");
    }
}

int main()
{
    try
    {
        CheckFrameSlots();
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
