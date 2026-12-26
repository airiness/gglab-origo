#pragma once

#include <origo/capture/SceneEvidence.h>

#include <span>

namespace origo::capture
{
    // A copy of one key in the original compact list. No GPU ABI or native handles.
    struct WorkItem
    {
        uint32_t instanceSlot, sectionIndex, instanceGeneration, geometryGeneration;
        bool operator==(const WorkItem&) const = default;
    };

    enum class PayloadState
    {
        Absent,
        Available,
        Expired,
        TooLarge
    };

    // The source position identifies the publication (or a recovery cutoff), never
    // a location in the investigation's change stream.
    struct ProfileSummary
    {
        uint64_t generation, position, step, draws, triangles;
        bool valid;
        bool recovered = false;
        bool operator==(const ProfileSummary&) const = default;
    };

    struct IndexedEvidence
    {
        Submission submission;
        std::optional<ProfileSummary> profile{};
        PayloadState payload = PayloadState::Absent;
    };

    struct WorkRange
    {
        uint32_t first = 0, count = 0;
    };

    // A single host boundary. The profile projection is a summary only. No raw
    // measurement definitions are borrowed. The item span lives with its reader.
    struct ExecutionSnapshot
    {
        IndexedEvidence row;
        uint64_t cutoff;
        uint64_t profileCutoff;
        WorkRange selection;
        std::span<const WorkItem> items;
        // The reader owns this immutable projection, independently of the live ring.
        const SceneEvidence* scene = nullptr;
    };
}
