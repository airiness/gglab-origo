#pragma once

#include <origo/capture/ExecutionSnapshot.h>

#include <cstddef>
#include <memory>

namespace origo::capture
{
    struct RetentionBudget
    {
        size_t holds, versions, readers, itemsPerHold, bytes;
    };

    struct RetentionUsage
    {
        size_t reservedBytes = 0, activeBytes = 0, peakBytes = 0;
        size_t holds = 0, versions = 0, readers = 0, rejected = 0;
    };

    enum class RetentionFailure
    {
        None,
        Invalid,
        Busy,
        TooLarge,
        Disabled
    };

    struct HoldKey
    {
        uint64_t run = 0, serial = 0;
        bool operator==(const HoldKey&) const = default;
    };

    struct HoldResult
    {
        HoldKey key{};
        RetentionFailure failure = RetentionFailure::Invalid;
        explicit operator bool() const noexcept { return failure == RetentionFailure::None; }
    };

    namespace detail
    {
        class Retention;
        // Reference counts live inside the bounded store. Each owner holds one
        // move-only ticket and returns it after dropping its last view.
        struct ReleaseRetention
        {
            void operator()(Retention* store) const noexcept;
        };
        using RetentionOwner = std::unique_ptr<Retention, ReleaseRetention>;
    }

    // A reader pins a single immutable version. Share consumes a reader credit
    // without duplicating its storage. A moved or empty reader owns no credit.
    class SnapshotReader
    {
    public:
        SnapshotReader() = default;
        ~SnapshotReader();
        SnapshotReader(SnapshotReader&&) noexcept;
        SnapshotReader& operator=(SnapshotReader&&) noexcept;
        explicit operator bool() const noexcept { return bool(m_Owner); }
        [[nodiscard]] RetentionFailure Failure() const noexcept;
        [[nodiscard]] const ExecutionSnapshot* operator->() const noexcept;
        [[nodiscard]] const ExecutionSnapshot& operator*() const noexcept { return *operator->(); }
        [[nodiscard]] SnapshotReader Share() const noexcept;

    private:
        friend class EvidenceIndex;
        friend class detail::Retention;
        explicit SnapshotReader(RetentionFailure reason) noexcept : m_Failure(reason) {}
        SnapshotReader(detail::RetentionOwner owner, size_t slot) noexcept;
        detail::RetentionOwner m_Owner;
        size_t m_Slot = 0;
        RetentionFailure m_Failure = RetentionFailure::Invalid;
    };
}
