#pragma once

#include "WindowCapture.h"
#include "LiveWork.h"
#include "SharedSelection.h"

#include <array>
#include <atomic>
#include <bit>
#include <memory>
#include <string>
#include <string_view>

namespace origo::viewer
{
    // One host writer and one transport reader. Neither side borrows a row from the other.
    class LiveEvidence
    {
    public:
        LiveEvidence(std::string endpoint, uint64_t run, std::string_view backend,
                     uint64_t deviceGeneration, LiveWork* work = nullptr);
        void Publish(const capture::EvidenceIndex& history, bool restricted,
                     const SharedSelection& selection = {}) noexcept;
        [[nodiscard]] const std::string& Endpoint() const noexcept { return m_Endpoint; }
        [[nodiscard]] uint64_t Policy() const noexcept { return m_Policy.load(); }
        [[nodiscard]] std::string Answer(std::string_view request, uint64_t policy);

    private:
        struct Snapshot
        {
            uint64_t cutoff = 0, evictedThrough = 0;
            size_t count = 0;
            SharedSelection selection{};
            std::array<capture::IndexedEvidence, WindowCapture::kHistoryRecords> rows{};
        };
        std::string m_Endpoint;
        uint64_t m_Run;
        std::string m_Backend;
        uint64_t m_DeviceGeneration;
        LiveWork* m_Work;
        // The producer and consumer each own one slot. Exchange only the third slot.
        static constexpr size_t kSlots = 3;
        static constexpr size_t kFresh = std::bit_ceil(kSlots);
        std::array<Snapshot, kSlots> m_Snapshots{};
        size_t m_Write = 0, m_Read = 1;
        std::atomic<size_t> m_Shared{2};
        uint64_t m_LastCutoff = 0;
        SharedSelection m_LastSelection{};
        // Odd values restrict access to status. A request cannot span policy changes.
        std::atomic<uint64_t> m_Policy{0};
    };

    class LiveCapture
    {
    public:
        LiveCapture(const capture::EvidenceIndex& history, std::string_view backend,
                    bool work = false, uint32_t exportItems = 0);
        ~LiveCapture();
        void Publish(const capture::EvidenceIndex& history, bool restricted,
                     const SharedSelection& selection = {}) noexcept;
        void Revoke() noexcept;
        [[nodiscard]] LiveWork* Jobs() const noexcept;
        void Advance(WindowCapture& capture, bool restricted, bool available) noexcept;
        [[nodiscard]] uint32_t Peer() const noexcept;
        [[nodiscard]] bool Active() const noexcept;
        [[nodiscard]] const std::string& Endpoint() const noexcept;

    private:
        struct Service;
        std::unique_ptr<Service> m_Service;
    };
}
