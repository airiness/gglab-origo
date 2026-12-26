#pragma once

#include <origo/capture/SceneEvidence.h>
#include <nlohmann/json_fwd.hpp>

#include <optional>
#include <string>

namespace origo::viewer
{
    // A share is a value. It owns no live row, readback, selection cursor or permission.
    struct SharedSelection
    {
        uint64_t revision = 0;
        capture::GraphId primary{};
        capture::Publication publication{};
        std::optional<capture::GraphId> output;
        bool showOutput = false;
        std::optional<capture::SectionBinding> section;
        bool operator==(const SharedSelection&) const = default;
    };

    [[nodiscard]] nlohmann::json DescribeSelection(const SharedSelection& selection);

#if ORIGO_VIEWER_CAPTURE_IO
    struct InvestigationReport
    {
        uint64_t cutoff;
        std::string packageId, author, ruleVersion, finding, limits, nextExperiment;
    };

    [[nodiscard]] std::string SaveSelection(const SharedSelection& selection);
    [[nodiscard]] InvestigationReport OpenReport(const SharedSelection& selection);
#endif
}
