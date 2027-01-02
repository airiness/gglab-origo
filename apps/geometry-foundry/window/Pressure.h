#pragma once

#include "Replay.h"

#include <origo/render/SceneSession.h>
#include <nlohmann/json.hpp>

#include <deque>

namespace origo::foundry
{
    class StormScene;
    struct Storm;

    constexpr uint32_t kFaces = 6;
    constexpr uint32_t kMaps = 2 * kFaces;
    constexpr uint64_t kPairBudget = 1824; // Two Detailed groups at C=6.
    constexpr uint64_t kFullBudget = 3168; // Two Detailed groups at C=M.

    enum class Inspection
    {
        Off,
        Statistics,
        Detailed
    };

    struct WorkPlan
    {
        uint32_t capacity = 8;
        Inspection mode = Inspection::Detailed;
        bool uneven = false;
        bool defer = false;
        ObjectId object = 2;
        uint32_t section = 1;
        uint64_t follow = 1; // Publication where the user chose this binding.
        std::optional<int> rejected;
        bool operator==(const WorkPlan&) const = default;
    };

    struct WorkSample
    {
        WorkPlan plan;
        uint64_t sequence;
        uint64_t point;
        uint64_t revision;
        uint64_t required;
        uint64_t outstanding;
        render::GeometryWorkObservationStatus status;
        std::optional<render::SceneBindingInputs> inputs;
        std::optional<render::GeometryWorkDetails> details;
        std::optional<render::GeometryWorkStatistics> stats;
        std::optional<uint32_t> selected;
        uint64_t delivered = 0;
        std::string error;
    };

    struct Pressure
    {
        static LiveRecording TwoCubes();
        void LoadPlan(const nlohmann::json& data, size_t count);
        nlohmann::json Schedule() const;
        void Controls(Storm& storm);
        void Prepare(Storm& storm, render::SceneSession& session, render::SceneViewRequest& request,
                     nlohmann::json& edits);
        nlohmann::json Record(Storm& storm, const render::SceneViewReceipt& frame);
        void Deliver(Storm& storm, const render::GeometryWorkResult& work, bool closing);

        // Poll follows the last published view, independent of edits to the next plan.
        bool Deferred() const { return !history.empty() && history.back().plan.defer; }

        WorkPlan plan;
        uint64_t budget = kPairBudget;
        std::vector<WorkPlan> frames;
        std::deque<WorkSample> history;
        std::optional<WorkSample> pinned;
        size_t scan = 0;
        int pairLeft = 0;
        uint64_t lastPair = 0;
        uint64_t lastGap = 0;
        int draft = 8;
        uint64_t required = 0;
        uint64_t outstanding = 0;
    };

    nlohmann::json SectionProof(const render::SceneBindingInputs& inputs);
    nlohmann::json WorkEvidence(const render::GeometryWorkResult& work, const WorkSample& sample);
}
