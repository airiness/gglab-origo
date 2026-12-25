#pragma once

#include <origo/capture/ExecutionSnapshot.h>

#include <cstdint>
#include <filesystem>
#include <string>
#include <variant>
#include <vector>

namespace origo::capture
{
    enum class Execution
    {
        Unknown,
        Submitted,
        Complete
    };

    enum class Acquisition
    {
        NotRequested,
        Pending,
        Unavailable,
        Available
    };

    enum class Coverage
    {
        Unknown,
        Partial,
        Complete
    };

    enum class Verification
    {
        Unverified,
        Passed,
        ContentError,
        UntrustedIdentity
    };

    struct EvidenceState
    {
        Execution execution = Execution::Unknown;
        Acquisition acquisition = Acquisition::NotRequested;
        Coverage coverage = Coverage::Unknown;
        Verification verification = Verification::Unverified;

        [[nodiscard]] bool HasCompleteEvidence() const noexcept
        {
            return execution == Execution::Complete && acquisition == Acquisition::Available &&
                   coverage == Coverage::Complete &&
                   verification != Verification::UntrustedIdentity;
        }
    };

    struct ClearReadback
    {
        std::string queue;
        std::uint64_t completionPoint;
        std::uint64_t offsetBytes;
        std::uint64_t rowPitchBytes;
    };

    // A complete report can describe an incomplete or unsuccessful window.
    struct FrozenMeasurement
    {
        std::string dictionary;
        std::string host;
        std::string mode;
        std::string anchor;
        std::uint64_t targetMembers;
        std::uint64_t members;
        std::string memberSetSha256;
        std::string stop;
    };

    struct DetailedWork
    {
        std::string shot;
        std::uint64_t scene;
        std::uint64_t revision;
        std::uint64_t sequence;
        std::uint64_t point;
        std::uint64_t outputPoint;
        std::uint32_t materialMapCapacity;
        std::uint32_t capacity;
        std::uint32_t requestedCount;
        std::uint32_t effectiveCount;
        std::uint32_t droppedCount;
    };

    struct ArchivedExecution
    {
        IndexedEvidence row;
        uint64_t profileCutoff;
        WorkRange selection;
        std::vector<WorkItem> items;
        std::optional<SceneEvidence> scene{};
    };

    struct Evidence
    {
        std::string id;
        std::string target;
        std::string artifact;
        EvidenceState state;
        std::variant<ClearReadback, FrozenMeasurement, DetailedWork, ArchivedExecution> description;
    };

    struct Artifact
    {
        std::string id;
        std::string path;
        std::string encoding;
        std::string bytes;
    };

    struct RunIdentity
    {
        std::string scope;
        std::string id;
    };

    struct Cutoff
    {
        std::string domain;
        std::uint64_t value = 0;
    };

    // Owns the snapshot. Imported run keys have package-local scope only.
    struct Package
    {
        std::string id;
        std::string profile;
        RunIdentity run;
        Cutoff cutoff;
        std::vector<Evidence> evidence;
        std::vector<Artifact> artifacts;
        // Digest of the exact manifest bytes verified by ReadPackage.
        std::string manifestSha256;
    };

    // All operations throw on invalid input or I/O failure. Staging claims a new directory.
    // Abandon it to cancel. Only Publish makes the checked snapshot visible to ReadPackage.
    class StagedPackage
    {
    public:
        [[nodiscard]] static StagedPackage StageClear(const std::filesystem::path& source,
                                                      const std::filesystem::path& recipe,
                                                      const std::filesystem::path& destination);
        [[nodiscard]] static StagedPackage
        StageMeasurement(const std::filesystem::path& source,
                         const std::filesystem::path& destination);
        [[nodiscard]] static StagedPackage StageDetailed(const std::filesystem::path& source,
                                                         const std::filesystem::path& destination);
        [[nodiscard]] static StagedPackage StageSnapshot(const ExecutionSnapshot& snapshot,
                                                         const std::filesystem::path& destination);
        void Publish() const;

    private:
        std::filesystem::path m_Directory;
        std::string m_Manifest;
        StagedPackage(Package package, const std::filesystem::path& destination);
    };

    [[nodiscard]] Package ReadPackage(const std::filesystem::path& directory);
}
