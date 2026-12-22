#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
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

    struct Evidence
    {
        std::string id;
        std::string target;
        std::string queue;
        std::uint64_t completionPoint = 0;
        std::string artifact;
        EvidenceState state;
        std::uint64_t offsetBytes = 0;
        std::uint64_t rowPitchBytes = 0;
    };

    struct Artifact
    {
        std::string id;
        std::string path;
        std::string encoding;
        std::string bytes;
    };

    // Owns the snapshot. Imported run keys have package-local scope only.
    struct Package
    {
        std::string id;
        std::string run;
        std::uint64_t cutoff = 0;
        std::vector<Evidence> evidence;
        std::vector<Artifact> artifacts;
    };
}
