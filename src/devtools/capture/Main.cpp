#include <origo/capture/Package.h>

#include "Replay.h"

#include <chrono>
#include <filesystem>
#include <iostream>
#include <optional>
#include <string_view>

int main(int argc, char** argv)
{
    using namespace origo::capture;
    using Clock = std::chrono::steady_clock;
    try
    {
        if (argc == 2 && std::string_view(argv[1]) == "list-cases")
        {
            std::cout << detail::ListReplayCases() << '\n';
            return 0;
        }
        if ((argc == 4 || (argc == 6 && std::string_view(argv[4]) == "--environment")) &&
            std::string_view(argv[1]) == "check-recipe")
        {
            std::optional<std::filesystem::path> environment;
            if (argc == 6)
            {
                environment = argv[5];
            }
            const auto result = detail::CheckReplayRecipe(argv[2], argv[3], environment);
            std::cout << result.report << '\n';
            return result.accepted ? 0 : 1;
        }
        const auto start = Clock::now();
        if (argc == 5 && std::string_view(argv[1]) == "pack-clear")
        {
            const auto staged = StagedPackage::StageClear(argv[2], argv[3], argv[4]);
            staged.Publish();
            std::cout << "Published " << argv[4] << '\n';
        }
        else if (argc == 4 && std::string_view(argv[1]) == "pack-measurement")
        {
            const auto staged = StagedPackage::StageMeasurement(argv[2], argv[3]);
            const auto stagedAt = Clock::now();
            staged.Publish();
            std::cout
                << "Published " << argv[3]
                << " measurement-window/1 structure and identities checked; statistics=unverified\n"
                << "Import and stage us: "
                << std::chrono::duration_cast<std::chrono::microseconds>(stagedAt - start).count()
                << '\n';
        }
        else if (argc == 4 && std::string_view(argv[1]) == "pack-detailed")
        {
            const auto staged = StagedPackage::StageDetailed(argv[2], argv[3]);
            staged.Publish();
            std::cout << "Published " << argv[3] << " viewer-detailed/1; content=unverified\n";
        }
        else if (argc == 3 && std::string_view(argv[1]) == "inspect")
        {
            const auto package = ReadPackage(argv[2]);
            std::cout << "Package " << package.id << " " << package.profile << " "
                      << package.run.scope << " run " << package.run.id << " cutoff "
                      << package.cutoff.value << " " << package.cutoff.domain << '\n';
            for (const auto& item : package.evidence)
            {
                if (const auto* frame = std::get_if<ClearReadback>(&item.description))
                {
                    const auto verdict = item.state.verification;
                    const char* pixels = verdict == Verification::Passed         ? "passed"
                                         : verdict == Verification::ContentError ? "content-error"
                                                                                 : "unverified";
                    std::cout << item.id << " " << frame->queue << " " << frame->completionPoint
                              << " " << item.artifact << " offset=" << frame->offsetBytes
                              << " pitch=" << frame->rowPitchBytes << " pixels=" << pixels << '\n';
                }
                else if (const auto* frozen = std::get_if<ArchivedExecution>(&item.description))
                {
                    const auto& row = frozen->row.submission;
                    std::cout << item.id << " operation=" << row.primary.id.operation
                              << " submission=" << row.primary.id.submission
                              << " point=" << row.primary.id.point << " output="
                              << (row.output ? std::to_string(row.output->id.submission) : "none")
                              << " work=" << (row.counts ? "available" : "unavailable")
                              << " items=" << frozen->items.size()
                              << " profile=" << (frozen->row.profile ? "summary" : "none");
                    if (const auto& scene = frozen->scene)
                    {
                        std::cout << " commands="
                                  << (scene->work ? 2 : 0) + int(scene->draw.has_value())
                                  << " headers="
                                  << int(scene->results.before.has_value()) +
                                         int(scene->results.after.has_value())
                                  << " inputs=" << bool(scene->section)
                                  << " edit=" << bool(scene->edit)
                                  << " check=" << bool(scene->results.check);
                    }
                    std::cout << '\n';
                }
                else if (const auto* work = std::get_if<DetailedWork>(&item.description))
                {
                    std::cout << item.id << " " << item.artifact << " shot=" << work->shot
                              << " scene=" << work->scene << " revision=" << work->revision
                              << " sequence=" << work->sequence << " point=" << work->point
                              << " output=" << work->outputPoint
                              << " fixed=" << work->materialMapCapacity
                              << " capacity=" << work->capacity
                              << " requested=" << work->requestedCount
                              << " effective=" << work->effectiveCount
                              << " dropped=" << work->droppedCount << " content="
                              << (item.state.verification == Verification::ContentError
                                      ? "producer-rejected"
                                      : "unverified")
                              << '\n';
                }
                else
                {
                    const auto& window = std::get<FrozenMeasurement>(item.description);
                    std::cout << item.id << " " << item.artifact << " host=" << window.host
                              << " mode=" << window.mode << " dictionary=" << window.dictionary
                              << " anchor=" << window.anchor << " members=" << window.members << "/"
                              << window.targetMembers
                              << " memberSetSha256=" << window.memberSetSha256
                              << " stop=" << window.stop
                              << " structure and identities checked; statistics=unverified\n";
                }
            }
        }
        else
        {
            std::cerr << "Usage: origo-capture list-cases | check-recipe RECIPE INPUT "
                         "[--environment FILE] | pack-clear SOURCE RECIPE DESTINATION | "
                         "pack-measurement SOURCE.json DESTINATION | "
                         "pack-detailed SOURCE.json DESTINATION | inspect PACKAGE\n";
            return 2;
        }
        std::cout
            << "Elapsed us: "
            << std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - start).count()
            << '\n';
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << "Capture error: " << error.what() << '\n';
        return 1;
    }
}
