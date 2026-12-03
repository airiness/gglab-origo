#pragma once

#include <origo/core/DevAssert.h>

#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <type_traits>
#include <utility>
#include <vector>

namespace origo::render::detail
{
    template <typename Record> class SceneObjectSlots
    {
        static constexpr uint32_t kNoSlot = std::numeric_limits<uint32_t>::max();
        static_assert(std::is_nothrow_move_constructible_v<Record>);
        static_assert(std::is_nothrow_move_assignable_v<Record>);

    public:
        struct Slot
        {
            std::optional<Record> value;
            uint64_t dirtyRevision = 0;
            uint32_t generation = 1;
            uint64_t references = 0;
            uint32_t nextFree = kNoSlot;
            bool tombstoneSubmitted = false;

            bool operator==(const Slot&) const = default;
        };

        [[nodiscard]] std::size_t size() const { return m_Slots.size(); }
        [[nodiscard]] std::size_t max_size() const { return m_Slots.max_size(); }
        [[nodiscard]] const Slot& operator[](uint32_t index) const { return m_Slots[index]; }
        [[nodiscard]] Slot& operator[](uint32_t index) { return m_Slots[index]; }

        [[nodiscard]] bool CanInsert(uint32_t capacity) const
        {
            return m_FirstFree != kNoSlot || m_Slots.size() < capacity;
        }

        // Growing the slot table is the only allocating path. Recycling is a FIFO pop.
        [[nodiscard]] uint32_t Insert(Record record, uint64_t revision)
        {
            if (m_FirstFree == kNoSlot)
            {
                const auto index = static_cast<uint32_t>(m_Slots.size());
                m_Slots.push_back({std::move(record), revision});
                return index;
            }
            const auto index = m_FirstFree;
            auto& slot = m_Slots[index];
            m_FirstFree = slot.nextFree;
            if (m_FirstFree == kNoSlot)
            {
                m_LastFree = kNoSlot;
            }
            slot = {std::move(record), revision, slot.generation + 1};
            return index;
        }

        void Delete(uint32_t index, uint64_t revision) noexcept
        {
            auto& slot = m_Slots[index];
            slot.value.reset();
            slot.dirtyRevision = revision;
        }

        void Retain(uint32_t index) noexcept { ++m_Slots[index].references; }

        void SubmitTombstone(uint32_t index) noexcept
        {
            auto& slot = m_Slots[index];
            ORIGO_DEV_ASSERT(!slot.value && !slot.tombstoneSubmitted);
            slot.tombstoneSubmitted = true;
            Retain(index);
        }

        void Release(uint32_t index) noexcept
        {
            auto& slot = m_Slots[index];
            ORIGO_DEV_ASSERT(slot.references != 0);
            --slot.references;
            if (slot.references != 0 || !slot.tombstoneSubmitted || slot.generation == kNoSlot)
            {
                return;
            }
            if (m_LastFree != kNoSlot)
            {
                m_Slots[m_LastFree].nextFree = index;
            }
            else
            {
                m_FirstFree = index;
            }
            m_LastFree = index;
        }

        bool operator==(const SceneObjectSlots&) const = default;

    private:
        std::vector<Slot> m_Slots;
        uint32_t m_FirstFree = kNoSlot;
        uint32_t m_LastFree = kNoSlot;
    };
}
