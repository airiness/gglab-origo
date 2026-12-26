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
        for (auto request : {"test observe", "test export", "test shared 1", "test show 0 3",
                             "test show 01 3", "test show 1 3 ", "test latest extra", "test show 1",
                             "test show 1 18446744073709551616"})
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
        const viewer::SharedSelection selection{1, first.primary.id, *first.publication};
        Require(read("test shared").at("status") == "not-found", "shared private selection");
        live.Publish(history, false, selection);
        const auto shared = read("test shared").at("selection");
        Require(shared.at("primary").at("run") == std::to_string(kRun) &&
                    shared.at("publication").at("sequence") == "1" && shared.at("revision") == "1",
                "wrong shared submission");
        live.Publish(history, false);
        Require(read("test shared").at("status") == "not-found", "stale share at same cutoff");
        auto foreign = selection;
        foreign.primary.run++;
        live.Publish(history, false, foreign);
        Require(read("test shared").at("status") == "not-found", "accepted cross-run share");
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
                    read("test shared").at("status") == "restricted" &&
                    read("test status").at("operations") == Json::array({"status"}),
                "exposed evidence while measuring");
        live.Publish(history, false, selection);
        Require(read("test shared").at("selection") == shared &&
                    read("test shared").at("coverage") == "expired",
                "eviction redirected a shared reference");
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

    void CheckWorkProtocol()
    {
        capture::EvidenceIndex history(kRun, kBudget);
        size_t wakes = 0;
        viewer::LiveWork jobs([&] { ++wakes; });
        viewer::LiveEvidence live("test", kRun, "vulkan", 1, &jobs);
        const auto read = [&](std::string_view request)
        { return Json::parse(live.Answer(request, live.Policy())); };
        for (auto request : {"test observe 1 1", "test observe 1 1 0", "test observe 1 60001 1",
                             "test cancel 2", "test job 01", "test job 1 ", "test job 1 2",
                             "test observe 1 2 18446744073709551616"})
        {
            Require(read(request).at("status") == "invalid", "accepted malformed Work request");
        }
        Require(read("other observe 1 5000 64").at("status") == "stale" &&
                    read("test freeze 1 5000 1 3").at("status") == "denied" &&
                    read("test export 2 5000 1").at("status") == "denied" &&
                    read("test job 1").at("status") == "not-found" && !wakes,
                "unauthorized observation reached the host");
        const auto request = "test observe 1 5000 64";
        const auto first = read(request);
        Require(first.at("job").at("phase") == "queued" && read(request) == first &&
                    read("test observe 1 5000 63").at("status") == "conflict" && wakes == 1,
                "duplicated a pending job");
        live.Publish(history, true);
        Require(read(request).at("status") == "restricted" &&
                    read("test job 1").at("status") == "restricted" &&
                    read("test cancel 1 1").at("status") == "restricted",
                "exposed work during measurement");
        live.Publish(history, false);
        jobs.Advance(nullptr, live.Policy(), true, viewer::ObservationTime());
        Require(!jobs.Waiting() && !jobs.DeadlineMs() &&
                    read(request).at("job").at("decision") == "locked" && wakes == 1,
                "replayed work across a policy change");
    }

#if ORIGO_VIEWER_CAPTURE_IO
    void CheckSnapshotProtocol()
    {
        size_t wakes = 0;
        viewer::LiveWork jobs([&] { ++wakes; }, false, 1);
        viewer::LiveEvidence live("test", kRun, "vulkan", 1, &jobs);
        const auto read = [&](std::string_view request)
        { return Json::parse(live.Answer(request, live.Policy())); };
        Require(read("test status").at("operations") ==
                        Json::array({"status", "latest", "show", "shared", "freeze", "export",
                                     "job", "cancel"}) &&
                    read("test observe 1 5000 64").at("status") == "denied",
                "snapshot access granted GPU observation");
        for (auto request :
             {"test freeze 1 5000 1", "test freeze 1 5000 1 3 4", "test freeze 1 5000 1 03",
              "test export 2 60001 1", "test export 2 5000 1 path", "test export 2 5000 0"})
        {
            Require(read(request).at("status") == "invalid", "invalid snapshot request");
        }
        const auto queued = read("test freeze 1 5000 1 3");
        Require(queued.at("job").at("phase") == "queued" &&
                    read("test freeze 1 5000 1 3") == queued &&
                    read("test freeze 1 5000 1 4").at("status") == "conflict" &&
                    read("test freeze 1 5000 2 3").at("status") == "conflict" &&
                    read("test export 1 5000 1").at("status") == "conflict" &&
                    read("test export 2 5000 1").at("job").at("phase") == "queued" &&
                    read("test export 2 5000 3").at("status") == "conflict" && wakes == 2,
                "snapshot identity was not stable across retries");
    }
#endif

    struct WorkClient
    {
        size_t wakes = 0;
        viewer::LiveWork jobs{[this] { ++wakes; }};
        uint64_t nowMs = 1000;
        Json Call(std::string_view verb, std::initializer_list<uint64_t> args,
                  std::string_view expected = "ok")
        {
            Json response;
            Require(jobs.Request(verb, args, 0, nowMs, response) == expected, "wrong job response");
            return expected == "ok" ? response.at("job") : Json{};
        }
    };

    void CheckRetention()
    {
        WorkClient client;
        auto& jobs = client.jobs;
        constexpr uint64_t timeoutMs = 50;
        const auto expiry = client.nowMs + timeoutMs;
        for (uint64_t key = 1; key <= jobs.kSlots; ++key)
        {
            client.Call("observe", {key, timeoutMs, 64});
        }
        client.Call("observe", {jobs.kSlots + 1, timeoutMs, 64}, "busy");
        jobs.Advance(nullptr, 0, true, client.nowMs);
        Require(jobs.DeadlineMs() == expiry && jobs.Pending() == jobs.kSlots, "wrong idle cutoff");
        client.nowMs = expiry - 1;
        const auto first = client.Call("observe", {1, timeoutMs, 64});
        Require(first.at("phase") == "waiting" && client.wakes == jobs.kSlots, "requeued retry");
        jobs.Advance(nullptr, 0, true, expiry);
        Require(!jobs.Pending() && !jobs.DeadlineMs(), "idle jobs failed to expire");
        client.nowMs = expiry + jobs.kRetentionMs - 1;
        client.Call("observe", {jobs.kSlots + 1, timeoutMs, 64}, "busy");
        const auto expired = client.Call("observe", {1, timeoutMs, 64});
        Require(expired.at("phase") == "expired" && expired.at("id") == first.at("id"),
                "overwrote retained result or refreshed deadline");
        ++client.nowMs;
        client.Call("job", {1}, "not-found");
        const auto next = client.Call("observe", {1, timeoutMs, 64});
        Require(next.at("id") != first.at("id"), "reused a job identity");
        client.Call("cancel", {1, std::stoull(first.at("id").get<std::string>())}, "mismatch");
        jobs.Advance(nullptr, 0, false, client.nowMs);
        Require(client.Call("job", {1}).at("decision") == "busy", "took a local reservation");
    }

    void CheckSharedWork()
    {
        WorkClient client;
        auto& jobs = client.jobs;
        constexpr capture::WorkTarget target{kRun, 7, 1, true};
        constexpr capture::WorkOffer offer{target, capture::Decision::Granted, 64};
        constexpr uint64_t timeoutMs = 100;
        const auto expiry = client.nowMs + timeoutMs;
        client.Call("observe", {1, timeoutMs, offer.bytes});
        client.Call("observe", {2, 2 * timeoutMs, offer.bytes});
        client.Call("observe", {3, 2 * timeoutMs, offer.bytes - 1});
        client.Call("observe", {4, 2 * timeoutMs, offer.bytes});
        jobs.Advance(nullptr, 0, true, client.nowMs);
        capture::WorkObservation work(target);
        jobs.Attach(work, client.nowMs);
        const auto graph = Scene(kRun, target.operation).primary.id;
        Require(work.Seal(offer, client.nowMs) && work.Submitted(graph), "missing shared upgrade");
        jobs.Advance(&work, 0, false, client.nowMs);
        Require(client.Call("job", {1}).at("phase") == "submitted" &&
                    client.Call("job", {3}).at("decision") == "over-limit" &&
                    !client.Call("job", {3}).contains("submission"),
                "mixed reader budgets");
        client.Call("cancel", {2, 2});
        client.Call("cancel", {2, 2});
        client.nowMs = expiry;
        jobs.Advance(&work, 0, false, expiry);
        Require(client.wakes == 5 && jobs.Pending() == 1 &&
                    jobs.DeadlineMs() == expiry + timeoutMs &&
                    client.Call("job", {1}).at("phase") == "expired" &&
                    client.Call("job", {2}).at("phase") == "cancelled" &&
                    !work.Retire({graph.point}, false),
                "cancel released the shared group");
        Require(work.Work(graph, capture::WorkCounts{0, 0}, {}, expiry) &&
                    work.Retire({graph.point}, false),
                "failed to retire actual delivery");
        jobs.Advance(&work, 0, true, expiry);
        const auto complete = client.Call("observe", {4, 2 * timeoutMs, offer.bytes});
        Require(complete.at("phase") == "complete" && complete.at("effective") == 0 &&
                    complete.at("submission") == std::to_string(graph.submission) &&
                    !client.Call("job", {1}).contains("effective") &&
                    !client.Call("job", {2}).contains("effective") && !jobs.Pending() &&
                    work.SubmitCalls() == 1,
                "late or duplicate delivery");
    }

    void CheckAbandonedWork()
    {
        constexpr capture::WorkTarget target{kRun, 9, 1, true};
        for (bool revoke : {true, false})
        {
            WorkClient client;
            auto& jobs = client.jobs;
            client.Call("observe", {1, 100, 64});
            jobs.Advance(nullptr, 0, true, client.nowMs);
            capture::WorkObservation work(target);
            jobs.Attach(work, client.nowMs);
            Require(work.Seal({target, capture::Decision::Granted, 64}, client.nowMs),
                    "no upgrade");
            if (!revoke)
            {
                work.Abort(true);
                jobs.Advance(&work, 0, false, client.nowMs);
                Require(client.Call("job", {1}).at("phase") == "failed" &&
                            work.State() == capture::BatchState::Cancelling,
                        "lost pending abort");
                work.Cancelled();
                continue;
            }
            const auto graph = Scene(kRun, target.operation).primary.id;
            Require(work.Submitted(graph), "missing submission");
            jobs.Advance(&work, 1, false, client.nowMs);
            Require(client.Call("job", {1}).at("phase") == "cancelled" &&
                        !work.Retire({graph.point}, false) &&
                        work.Work(graph, capture::WorkCounts{0, 0}, {}, client.nowMs) &&
                        work.Retire({graph.point}, false),
                    "unsafe revoke");
        }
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
        CheckWorkProtocol();
#if ORIGO_VIEWER_CAPTURE_IO
        CheckSnapshotProtocol();
#endif
        CheckRetention();
        CheckSharedWork();
        CheckAbandonedWork();
    }
    return 0;
}
catch (const std::exception& error)
{
    std::cerr << error.what() << '\n';
    return 1;
}
