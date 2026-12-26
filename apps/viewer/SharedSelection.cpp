#include "SharedSelection.h"

#include <nlohmann/json.hpp>
#if ORIGO_VIEWER_CAPTURE_IO
#include <origo/capture/Package.h>
#include <origo/core/Require.h>

#include <algorithm>
#include <format>
#include <fstream>
#include <set>
#include <vector>
#endif

namespace origo::viewer
{
    using Json = nlohmann::json;

    Json DescribeSelection(const SharedSelection& selection)
    {
        const auto identity = [](capture::GraphId id)
        {
            return Json{{"run", std::to_string(id.run)},
                        {"operation", std::to_string(id.operation)},
                        {"graph", std::to_string(id.graph)},
                        {"submission", std::to_string(id.submission)},
                        {"point", std::to_string(id.point)}};
        };
        const auto& p = selection.publication;
        Json section = nullptr;
        if (selection.section)
        {
            const auto key = [](capture::ObjectKey object)
            { return Json{{"slot", object.slot}, {"generation", object.generation}}; };
            const auto& binding = *selection.section;
            section = {{"instance", key(binding.instance)},
                       {"geometry", key(binding.geometry)},
                       {"section", binding.section}};
        }
        return {{"schema", "origo.selection/1"},
                {"revision", std::to_string(selection.revision)},
                {"primary", identity(selection.primary)},
                {"publication",
                 {{"scene", std::to_string(p.scene)},
                  {"sequence", std::to_string(p.sequence)},
                  {"revision", std::to_string(p.revision)}}},
                {"output", selection.output ? identity(*selection.output) : Json(nullptr)},
                {"focus", selection.showOutput ? "output" : "primary"},
                {"section", std::move(section)}};
    }

#if ORIGO_VIEWER_CAPTURE_IO
    namespace
    {
        namespace fs = std::filesystem;
        using core::Require;

        // Only open the fixed names under the directory chosen by this user's share.
        Json ReadReport(const fs::path& root)
        {
            const auto file = root / "report.json";
            Require(fs::is_directory(fs::symlink_status(root)) &&
                        fs::is_regular_file(fs::symlink_status(file)) &&
                        fs::hard_link_count(file) == 1,
                    "Report missing or linked");
            constexpr size_t kReportBytes = 16 * 1024;
            const auto size = fs::file_size(file);
            Require(size && size <= kReportBytes, "Invalid report size");
            std::string bytes(static_cast<size_t>(size), '\0');
            std::ifstream input(file, std::ios::binary);
            Require(input.read(bytes.data(), static_cast<std::streamsize>(size)) &&
                        input.peek() == std::char_traits<char>::eof() &&
                        bytes.find('\0') == std::string::npos,
                    "Invalid report file");
            std::vector<std::set<std::string>> keys;
            return Json::parse(bytes,
                               [&](int depth, Json::parse_event_t event, Json& node)
                               {
                                   // The deepest reference is selection.section.instance.generation.
                                   Require(depth <= 4, "Invalid report depth");
                                   if (event == Json::parse_event_t::object_start)
                                   {
                                       keys.emplace_back();
                                   }
                                   else if (event == Json::parse_event_t::object_end)
                                   {
                                       keys.pop_back();
                                   }
                                   else if (event == Json::parse_event_t::key)
                                   {
                                       Require(keys.back().insert(node.get<std::string>()).second,
                                               "Duplicate report field");
                                   }
                                   return true;
                               });
        }
    }

    std::string SaveSelection(const SharedSelection& selection)
    {
        const auto name =
            std::format("origo-selection-{}-{}", selection.primary.run, selection.revision);
        const auto bytes = DescribeSelection(selection).dump() + "\n";
        Require(fs::create_directory(name), "Selection directory already exists");
        std::ofstream file;
        file.exceptions(std::ios::failbit | std::ios::badbit);
        file.open(fs::path(name) / "selection.json", std::ios::binary);
        file << bytes;
        file.close();
        return name + "/selection.json";
    }

    InvestigationReport OpenReport(const SharedSelection& selection)
    {
        const fs::path root =
            std::format("origo-report-{}-{}", selection.primary.run, selection.revision);
        const auto doc = ReadReport(root);
        Require(doc.size() == 8 && doc.at("schema") == "origo.investigation/1" &&
                    doc.at("selection").dump() == DescribeSelection(selection).dump(),
                "Report does not match this shared selection");
        const auto package = capture::ReadPackage(root / "evidence");
        const auto& evidence = package.evidence.at(0);
        const auto& snapshot = std::get<capture::ArchivedExecution>(evidence.description);
        const auto& row = snapshot.row.submission;
        const Json source{{"packageId", package.id},
                          {"profile", package.profile},
                          {"manifestSha256", package.manifestSha256},
                          {"evidenceId", evidence.id},
                          {"cutoff", std::to_string(package.cutoff.value)},
                          {"cutoffDomain", package.cutoff.domain}};
        const auto output = row.output ? std::optional{row.output->id} : std::nullopt;
        const auto binding = snapshot.scene && snapshot.scene->section
                                 ? std::optional{snapshot.scene->section->binding}
                                 : std::nullopt;
        Require(doc.at("source").dump() == source.dump() && row.primary.id == selection.primary &&
                    row.publication == selection.publication && output == selection.output &&
                    binding == selection.section,
                "Report evidence does not match this submission");
        const auto text = [&](const char* name)
        {
            const auto value = doc.at(name).get<std::string>();
            constexpr size_t kFieldBytes = 1024;
            Require(
                value.size() <= kFieldBytes && value.find_first_not_of(' ') != value.npos &&
                    std::ranges::none_of(value, [](unsigned char c) { return c < 32 || c == 127; }),
                "Invalid report text");
            return value;
        };
        return {package.cutoff.value, package.id,     text("author"),        text("ruleVersion"),
                text("finding"),      text("limits"), text("nextExperiment")};
    }
#endif
}
