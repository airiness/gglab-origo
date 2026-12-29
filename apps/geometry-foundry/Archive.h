#pragma once

#include "SceneAdapter.h"

#include <origo/capture/EvidenceIndex.h>

namespace origo::foundry
{
    Json WorkPasses(const render::ScenePublishReceipt& pub);
    Json WorkEvidence(const render::GeometryWorkResult& work);

    // Bounded to the short plans. Capture owns snapshots, Work and cutoff semantics.
    class Archive
    {
    public:
        explicit Archive(uint64_t run);
        void Add(const rhi::Queue& queue, const render::SceneViewReceipt& frame,
                 const rg::ExecutionObservation& observation,
                 const std::optional<render::SceneOverrideEdit>& edit);
        void Deliver(const render::GeometryWorkResult& work);
        void Bind(const rhi::Queue& queue, rhi::SyncPoint point,
                  const rg::ExecutionObservation& output, uint64_t sequence, uint64_t producer,
                  uint64_t color);
        void Save(const fs::path& directory);

    private:
        capture::EvidenceIndex m_Index;
        std::map<uint64_t, capture::Submission> m_Views;
        capture::SnapshotReader m_Early;
    };
}
