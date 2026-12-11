#include "DynamicBufferTests.h"

#include "ContractTestSupport.h"

#include <origo/core/Require.h>

#include <array>
#include <iostream>

namespace origo::rhi::tests
{
    namespace
    {
        constexpr uint64_t kBufferSize = 64;
        constexpr uint64_t kSourceOffset = 3;
        constexpr uint64_t kReadbackOffset = 5;
        constexpr uint64_t kOtherRangeOffset = 48;
        constexpr uint64_t kWaitNs = 5'000'000'000;
        constexpr AccessScope kCopyWrite{PipelineStage::Copy, Access::CopyWrite};
        constexpr AccessScope kHostRead{PipelineStage::Host, Access::HostRead};

        struct FrameSlot
        {
            OwnedBuffer dynamicBuffer;
            std::optional<SyncPoint> lastUse;
        };

        void RequireInvalidUsage(const std::optional<RhiError>& error, const char* message)
        {
            core::Require(error && error->kind == RhiErrorKind::InvalidUsage, message);
        }

        ReadbackRecord RecordCopy(CommandList& list, const FrameSlot& slot,
                                  const OwnedBuffer& result, size_t sizeBytes)
        {
            const auto handle = result.GetHandle();
            auto record =
                Take(list.CopyBufferToReadback(slot.dynamicBuffer.GetHandle(), handle,
                                               {kSourceOffset, kReadbackOffset, sizeBytes}));
            Check(list.Barrier(handle, kCopyWrite, kHostRead));
            return record;
        }

        void CheckBytes(Device& device, const OwnedBuffer& result, const ReadbackRecord& record,
                        std::span<const std::byte> expected)
        {
            const auto mapped = Take(device.MapReadback(result.GetHandle(), record));
            core::Require(mapped.GetOffsetBytes() == kReadbackOffset && !mapped.GetTextureCopy(),
                          "Dynamic readback returned the wrong byte range");
            core::Require(std::ranges::equal(mapped.GetBytes(), expected),
                          "GPU read different bytes from the Dynamic buffer");
        }
    }

    void CheckDynamicBufferSlots(Device& device, const DynamicBufferTestHooks& hooks)
    {
        constexpr std::array firstBytes{std::byte{0x12}, std::byte{0x34}, std::byte{0x56},
                                        std::byte{0x78}, std::byte{0x9a}};
        constexpr std::array otherBytes{std::byte{0xfc}, std::byte{0x87}, std::byte{0x42},
                                        std::byte{0x19}, std::byte{0xea}};
        constexpr std::array reusedBytes{std::byte{0xde}, std::byte{0xad}, std::byte{0xbe},
                                         std::byte{0xef}, std::byte{0x71}};
        constexpr std::array unusedByte{std::byte{0x20}};
        std::array<FrameSlot, 2> slots;
        for (size_t index = 0; index < slots.size(); ++index)
        {
            slots[index].dynamicBuffer = Take(
                device.CreateBuffer({kBufferSize, MemoryUsage::Dynamic, BufferUsage::CopySource}));
            const auto handle = slots[index].dynamicBuffer.GetHandle();
            const auto desc = Take(device.GetBufferDesc(handle));
            core::Require(desc.memoryUsage == MemoryUsage::Dynamic &&
                              desc.usage == BufferUsage::CopySource,
                          "Dynamic buffer description lost its memory usage");
            hooks.inspect(index, handle);
        }
        auto& first = slots[0];
        auto& other = slots[1];
        const auto firstBuffer = first.dynamicBuffer.GetHandle();
        const auto otherBuffer = other.dynamicBuffer.GetHandle();
        auto firstResult = Take(device.CreateReadbackBuffer(kBufferSize));
        auto otherResult = Take(device.CreateReadbackBuffer(kBufferSize));
        auto reusedResult = Take(device.CreateReadbackBuffer(kBufferSize));
        auto cancelledResult = Take(device.CreateReadbackBuffer(kBufferSize));
        auto& queue = device.GetGraphicsQueue();

        Check(device.WriteBuffer(firstBuffer, kSourceOffset, firstBytes));
        auto firstList = Take(queue.Begin());
        const auto firstRecord = RecordCopy(firstList, first, firstResult, firstBytes.size());
        RequireInvalidUsage(device.WriteBuffer(firstBuffer, kOtherRangeOffset, unusedByte),
                            "The pending frame allowed an overwrite of another range");
        Check(device.WriteBuffer(otherBuffer, kSourceOffset, unusedByte));
        hooks.block();
        first.lastUse = Take(queue.Submit(std::move(firstList)));
        core::Require(Take(queue.Query(*first.lastUse)) == CompletionStatus::Pending &&
                          Take(queue.Wait(*first.lastUse, 0)) == CompletionStatus::Timeout,
                      "The native gate did not keep the first frame in flight");
        RequireInvalidUsage(device.WriteBuffer(firstBuffer, kOtherRangeOffset, unusedByte),
                            "The in-flight frame allowed an overwrite of another range");
        Check(device.WriteBuffer(otherBuffer, kSourceOffset, firstBytes));

        auto cancelled = Take(queue.Begin());
        const auto cancelledRecord =
            RecordCopy(cancelled, first, cancelledResult, firstBytes.size());
        // A separate result lets both slots participate without adding a write-after-write hazard.
        static_cast<void>(RecordCopy(cancelled, other, otherResult, otherBytes.size()));
        RequireInvalidUsage(device.WriteBuffer(otherBuffer, kOtherRangeOffset, unusedByte),
                            "The pending second slot allowed an overwrite");
        core::Require(!Take(queue.Cancel(std::move(cancelled))),
                      "Cancelling the list published a point");
        core::Require(Take(queue.Query(*first.lastUse)) == CompletionStatus::Pending,
                      "The earlier frame escaped the gate during cancellation");
        RequireInvalidUsage(device.WriteBuffer(firstBuffer, kOtherRangeOffset, unusedByte),
                            "Cancel released the earlier in-flight reference");
        Check(device.WriteBuffer(otherBuffer, kOtherRangeOffset, unusedByte));
        Check(device.WriteBuffer(otherBuffer, kSourceOffset, otherBytes));
        const auto cancelledError =
            Take<RhiError>(device.MapReadback(cancelledResult.GetHandle(), cancelledRecord));
        core::Require(cancelledError.kind == RhiErrorKind::InvalidUsage,
                      "The cancelled Dynamic copy could still be mapped");

        auto otherList = Take(queue.Begin());
        const auto otherRecord = RecordCopy(otherList, other, otherResult, otherBytes.size());
        other.lastUse = Take(queue.Submit(std::move(otherList)));
        core::Require(other.lastUse->GetValue() == first.lastUse->GetValue() + 1,
                      "The cancelled list consumed a completion point");
        hooks.release();
        core::Require(Take(queue.Wait(*first.lastUse, kWaitNs)) == CompletionStatus::Completed,
                      "The first frame did not complete after the gate was released");
        CheckBytes(device, firstResult, firstRecord, firstBytes);
        core::Require(Take(queue.Wait(*other.lastUse, kWaitNs)) == CompletionStatus::Completed,
                      "The second frame did not complete after the gate was released");
        CheckBytes(device, otherResult, otherRecord, otherBytes);

        Check(device.WriteBuffer(firstBuffer, kOtherRangeOffset, unusedByte));
        Check(device.WriteBuffer(firstBuffer, kSourceOffset, reusedBytes));
        auto reused = Take(queue.Begin());
        const auto reusedRecord = RecordCopy(reused, first, reusedResult, reusedBytes.size());
        first.lastUse = Take(queue.Submit(std::move(reused)));
        core::Require(first.lastUse->GetValue() == other.lastUse->GetValue() + 1,
                      "The reused slot did not save a new completion point");
        core::Require(Take(queue.Wait(*first.lastUse, kWaitNs)) == CompletionStatus::Completed,
                      "The reused slot did not complete");
        CheckBytes(device, reusedResult, reusedRecord, reusedBytes);
        std::cout << "Dynamic frame slots: passed (pending, in flight, cancelled, completed and "
                     "reused)\n";
    }
}
