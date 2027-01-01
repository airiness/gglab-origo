#pragma once

#include <origo/capture/EvidenceIndex.h>
#include <origo/render/SceneSession.h>
#include <nlohmann/json.hpp>

#include <filesystem>
#include <map>

namespace origo::foundry
{
    namespace fs = std::filesystem;
    namespace rg = rendergraph;
    using Json = nlohmann::json;
    // Return only validated report text for a pinned, application-owned selection.
    Json ReadFinding(const fs::path& root, const Json& grant);
    Json WorkPasses(const render::ScenePublishReceipt& pub,
                    const rg::ExecutionResult* mesh = nullptr);
    Json WorkEvidence(const render::GeometryWorkResult& work);

    // Bounded to the short plans. Capture owns snapshots, Work and cutoff semantics.
    class Archive
    {
    public:
        explicit Archive(uint64_t run, size_t itemsPerView, uint64_t earlySequence = 0);
        void Add(const rhi::Queue& queue, const render::SceneViewReceipt& frame,
                 const rg::ExecutionObservation& observation,
                 const std::optional<render::SceneOverrideEdit>& edit);
        void Deliver(const render::GeometryWorkResult& work);
        void Bind(const rhi::Queue& queue, rhi::SyncPoint point,
                  const rg::ExecutionObservation& output, uint64_t sequence, uint64_t producer,
                  uint64_t color, bool window = false);
        void Present(uint64_t sequence, capture::Presentation result);
        auto Cutoff() const { return m_Index.Head().position; }
        void Save(const fs::path& directory);

    private:
        capture::EvidenceIndex m_Index;
        std::map<uint64_t, capture::Submission> m_Views;
        uint64_t m_EarlySequence;
        capture::SnapshotReader m_Early;
    };
}
