#include "../LiveCapture.h"

#include <origo/core/Require.h>

#include <iostream>
#include <nlohmann/json.hpp>

namespace
{
    using namespace origo;
    using core::Require;
    using Json = nlohmann::json;
    constexpr uint64_t kRun = (uint64_t{1} << 60) + 1;
    constexpr capture::IndexBudget kBudget{2, 4, 4096, 1, 2, 2 * sizeof(capture::WorkItem)};

    capture::Submission Scene(uint64_t run, uint64_t operation)
    {
        const capture::GraphId id{run, operation, operation + 1, operation + 2, operation + 3};
        return {{id}, operation, capture::Publication{1, operation, 7}, capture::Delivery::Pending};
    }

    void CheckReader()
    {
        capture::EvidenceIndex history(kRun, kBudget);
        viewer::LiveEvidence live("test", kRun, "vulkan", 1);
        const auto read = [&](std::string_view request)
        { return Json::parse(live.Answer(request, live.Policy())); };
        for (auto request : {"test", "other latest", "test2 status"})
        {
            Require(read(request).at("status") == "stale", "accepted stale registration");
        }
        for (auto request :
             {"test observe", "test export", "test show 0 3", "test show 01 3", "test show 1 3 ",
              "test latest extra", "test show 1", "test show 1 18446744073709551616"})
        {
            Require(read(request).at("status") == "invalid", "accepted malformed command");
        }
        auto first = Scene(kRun, 1);
        Require(history.Append(first), "missing scene");
        Require(read("test latest").at("status") == "not-found", "borrowed unpublished data");
        live.Publish(history, false);
        const auto pending = read("test show 1 3");
        Require(pending.at("run") == std::to_string(kRun) &&
                    pending.at("evidence").at("work") == "pending",
                "wrong published scene");
        Require(first.DeliverWork(*first.publication, first.primary.id.point,
                                  capture::WorkCounts{5, 0}) &&
                    history.Update(first),
                "failed work update");
        Require(read("test latest") == pending, "updated before publication");
        live.Publish(history, false);
        const auto updated = read("test latest");
        Require(updated.at("evidence").at("effective") == 0 &&
                    updated.at("cutoff") != pending.at("cutoff"),
                "lost a real zero");
        const auto previous = live.Policy();
        live.Publish(history, true);
        Require(history.Append(Scene(kRun, 3)) && history.Append(Scene(kRun, 6)),
                "failed to rotate history");
        live.Publish(history, true);
        Require(read("test latest").at("status") == "restricted" &&
                    read("test status").at("operations") == Json::array({"status"}),
                "exposed evidence while measuring");
        live.Publish(history, false);
        Require(Json::parse(live.Answer("test latest", previous)).at("status") == "stale",
                "reused pre-measurement authorization");
        Require(read("test show 1 3").at("status") == "expired" &&
                    read("test show 2 4").at("status") == "not-found" &&
                    read("test show 3 8").at("status") == "mismatch" &&
                    read("test show 3 5").at("evidence").at("operation") == 3 &&
                    read("test latest").at("evidence").at("operation") == 6,
                "lost identity across eviction or replaced selection");
        capture::EvidenceIndex other(kRun + 1, kBudget);
        live.Publish(other, false);
        Require(read("test latest").at("status") == "restricted", "accepted another run");
    }

    // Only the test driver controls the host. The pipe exposes the production read protocol.
    void Serve()
    {
        auto run = kRun;
        for (;;)
        {
            capture::EvidenceIndex history(run, kBudget);
            Require(history.Append(Scene(run, 1)), "failed initial submission");
            viewer::LiveCapture service(history, "vulkan");
            std::cout << service.Endpoint() << std::endl;
            std::string command;
            while (std::getline(std::cin, command))
            {
                if (command == "exit")
                {
                    return;
                }
                if (command == "restart" || command == "reenter")
                {
                    run += command == "reenter";
                    break;
                }
                if (command == "revoke")
                {
                    service.Revoke();
                }
                else
                {
                    Require(command == "lock" || command == "unlock" || command == "rotate",
                            "unknown driver action");
                    if (command == "rotate")
                    {
                        Require(history.Append(Scene(run, 4)) && history.Append(Scene(run, 9)),
                                "failed history rotation");
                    }
                    service.Publish(history, command == "lock");
                }
                std::cout << "ok" << std::endl;
            }
            if (!std::cin)
            {
                return;
            }
        }
    }
}

int main(int argc, char** argv)
try
{
    if (argc == 2 && std::string_view(argv[1]) == "--serve")
    {
        Serve();
    }
    else
    {
        CheckReader();
    }
    return 0;
}
catch (const std::exception& error)
{
    std::cerr << error.what() << '\n';
    return 1;
}
