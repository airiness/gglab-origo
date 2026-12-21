#include "ReadbackDiagnostics.h"

#include <origo/core/Require.h>
#include <origo/rhi/AdapterSelection.h>

#include <exception>
#include <iostream>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// Adapter requests and selection order, without a GPU.
namespace
{
    namespace rhi = origo::rhi;
    using rhi::AdapterKind;

    constexpr rhi::AdapterUuid kUuidA{0x0a, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x01};
    constexpr rhi::AdapterUuid kUuidB{0x0b, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x02};
    // A LowPart of 0x0000ea89 and a HighPart of zero.
    constexpr rhi::AdapterLuid kLuidA{0x89, 0xea, 0, 0, 0, 0, 0, 0};
    constexpr rhi::AdapterLuid kLuidB{0x1c, 0xea, 0x01, 0, 0, 0, 0, 0};

    rhi::AdapterCandidate Candidate(std::string name, AdapterKind kind,
                                    std::optional<rhi::AdapterUuid> uuid,
                                    std::optional<rhi::AdapterLuid> luid)
    {
        rhi::AdapterCandidate candidate;
        candidate.adapter.name = std::move(name);
        candidate.adapter.kind = kind;
        candidate.adapter.deviceUuid = uuid;
        candidate.adapter.deviceLuid = luid;
        return candidate;
    }

    std::string Names(const rhi::AdapterSelection& selection)
    {
        std::string names;
        for (const auto& candidate : selection.candidates)
        {
            names += names.empty() ? candidate.adapter.name : ' ' + candidate.adapter.name;
        }
        return names;
    }

    std::string Attempts(const rhi::AdapterSelection& selection)
    {
        std::string names;
        for (const size_t index : selection.attempts)
        {
            const auto& name = selection.candidates[index].adapter.name;
            names += names.empty() ? name : ' ' + name;
        }
        return names;
    }

    void RequireFailure(const rhi::AdapterSelection& selection, const std::string& message)
    {
        const auto error = rhi::DescribeSelectionFailure(selection, "test device");
        origo::core::Require(error.message == message, "failure message: " + error.message);
    }

    void CheckRequestText()
    {
        const std::string uuid = "0a000000-0000-0000-0000-000000000001";
        const auto parsedUuid = rhi::ParseAdapterRequest(uuid);
        origo::core::Require(parsedUuid && *parsedUuid == rhi::AdapterRequest{kUuidA},
                             "UUID request");
        origo::core::Require(rhi::FormatAdapterRequest(*parsedUuid) == uuid,
                             "UUID request round trip");

        const auto parsedLuid = rhi::ParseAdapterRequest("luid:89ea000000000000");
        origo::core::Require(parsedLuid && *parsedLuid == rhi::AdapterRequest{kLuidA},
                             "LUID request");
        origo::core::Require(rhi::FormatAdapterRequest(*parsedLuid) == "luid:89ea000000000000",
                             "LUID request round trip");
        origo::core::Require(rhi::FormatAdapterLuid(kLuidB) == "1cea010000000000",
                             "LUID byte layout");

        // Uppercase digits are accepted and written back in lowercase.
        const auto upper = rhi::ParseAdapterRequest("luid:89EA000000000000");
        origo::core::Require(upper && *upper == rhi::AdapterRequest{kLuidA},
                             "uppercase LUID request");

        for (const char* text :
             {"", "luid:", "luid:89ea00000000000", "luid:89ea0000000000000",
              "luid:89ea00000000000g", "LUID:89ea000000000000", "89ea000000000000",
              "0a00000000000000000000000000000001", "0a000000-0000-0000-0000-00000000000",
              "0a000000-0000-0000-0000-0000000000011", "0a000000-0000-0000-00000-00000000001",
              "0a000000 0000-0000-0000-000000000001"})
        {
            origo::core::Require(!rhi::ParseAdapterRequest(text),
                                 std::string("accepted request: ") + text);
        }
    }

    void CheckOrder()
    {
        // Vulkan candidates: kind first, then UUID. Adapters with equal UUIDs keep their
        // enumeration order, and their LUIDs do not reorder them.
        auto vulkan = rhi::SelectAdapters({
            Candidate("other", AdapterKind::Other, kUuidA, {}),
            Candidate("integrated", AdapterKind::Integrated, kUuidA, {}),
            Candidate("discrete-b", AdapterKind::Discrete, kUuidB, kLuidA),
            Candidate("discrete-a1", AdapterKind::Discrete, kUuidA, kLuidB),
            Candidate("discrete-a2", AdapterKind::Discrete, kUuidA, {}),
        });
        origo::core::Require(Names(vulkan) == "discrete-a1 discrete-a2 discrete-b integrated other",
                             "UUID order: " + Names(vulkan));
        origo::core::Require(Attempts(vulkan) == Names(vulkan),
                             "automatic attempts: " + Attempts(vulkan));

        // D3D12 candidates have no UUID and sort by LUID bytes within a kind.
        auto d3d12 = rhi::SelectAdapters({
            Candidate("integrated", AdapterKind::Integrated, {}, kLuidB),
            Candidate("discrete-a", AdapterKind::Discrete, {}, kLuidA),
            Candidate("discrete-b", AdapterKind::Discrete, {}, kLuidB),
        });
        origo::core::Require(Names(d3d12) == "discrete-b discrete-a integrated",
                             "LUID order: " + Names(d3d12));
    }

    void CheckRequests()
    {
        const std::vector candidates{
            Candidate("first", AdapterKind::Discrete, kUuidA, kLuidA),
            Candidate("second", AdapterKind::Discrete, kUuidA, {}),
            Candidate("third", AdapterKind::Integrated, kUuidB, kLuidB),
        };

        // A UUID request keeps every adapter with that UUID.
        const auto byUuid = rhi::SelectAdapters(candidates, kUuidA);
        origo::core::Require(Attempts(byUuid) == "first second",
                             "UUID attempts: " + Attempts(byUuid));

        // A LUID request skips an adapter whose driver reports no valid LUID.
        const auto byLuid = rhi::SelectAdapters(candidates, kLuidA);
        origo::core::Require(Attempts(byLuid) == "first", "LUID attempts: " + Attempts(byLuid));

        const auto missing = rhi::SelectAdapters(candidates, rhi::AdapterLuid{1});
        origo::core::Require(missing.attempts.empty(), "missing LUID has attempts");
        RequireFailure(missing, "requested adapter LUID not found");

        // An ambiguous LUID request tries no adapter, even one that would pass.
        auto duplicated = candidates;
        duplicated[1].adapter.deviceLuid = kLuidA;
        const auto ambiguous = rhi::SelectAdapters(duplicated, kLuidA);
        origo::core::Require(ambiguous.attempts.empty(), "ambiguous LUID has attempts");
        RequireFailure(ambiguous, "requested adapter LUID matches more than one adapter");

        // A rejected adapter still matches the request but is not attempted.
        auto rejected = candidates;
        rejected[2].rejectionReasons.push_back("no graphics queue");
        const auto byRejected = rhi::SelectAdapters(rejected, kLuidB);
        origo::core::Require(byRejected.attempts.empty(), "rejected LUID has attempts");
        RequireFailure(byRejected, "requested adapter does not meet the test device requirements");
    }

    void CheckCreationOrder()
    {
        const std::vector candidates{
            Candidate("GPU", AdapterKind::Integrated, kUuidA, kLuidB),
            Candidate("GPU", AdapterKind::Discrete, kUuidA, kLuidA),
            Candidate("GPU", AdapterKind::Discrete, kUuidB, {}),
        };
        auto selection = rhi::SelectAdapters(candidates, kUuidA);
        origo::core::Require(rhi::tests::HasAmbiguousUuid(selection) &&
                                 selection.attempts == std::vector<size_t>{0, 2},
                             "a repeated UUID must be ambiguous for a pin but retain RHI attempts");
        std::vector<size_t> calls;
        const auto create = [&](const rhi::AdapterId& id)
            -> std::variant<rhi::AdapterLuid, rhi::AdapterRejection, rhi::RhiError>
        {
            for (size_t i = 0; i < selection.candidates.size(); ++i)
            {
                const auto& candidate = selection.candidates[i];
                if (&candidate.id == &id)
                {
                    calls.push_back(i);
                    if (candidate.adapter.deviceLuid == kLuidA)
                    {
                        return rhi::AdapterRejection{{"no readback memory"}};
                    }
                    return candidate.adapter.deviceLuid.value();
                }
            }
            throw std::runtime_error("attempt did not use the enumerated candidate");
        };
        const auto result =
            rhi::CreateOnSelectedAdapter<rhi::AdapterLuid>(selection, "test", create);
        origo::core::Require(calls == selection.attempts &&
                                 std::get<rhi::AdapterLuid>(result) == kLuidB &&
                                 selection.candidates[0].rejectionReasons ==
                                     std::vector<std::string>{"no readback memory"},
                             "late rejection lost the next matching device or its diagnostic");
        auto rejected = candidates;
        rejected[0].rejectionReasons = {"insufficient capacity"};
        origo::core::Require(rhi::tests::HasAmbiguousUuid(rhi::SelectAdapters(rejected, kUuidA)),
                             "capability filtering hid an ambiguous UUID");
        rejected[0].adapter.deviceLuid = kLuidA;
        for (const auto& id : {rhi::AdapterRequest{kLuidA}, rhi::AdapterRequest{kLuidB},
                               rhi::AdapterRequest{rhi::AdapterUuid{9}}})
        {
            calls.clear();
            selection = rhi::SelectAdapters(rejected, id);
            const auto denied =
                rhi::CreateOnSelectedAdapter<rhi::AdapterLuid>(selection, "test", create);
            origo::core::Require(calls.empty() && std::holds_alternative<rhi::RhiError>(denied),
                                 "an ambiguous or missing adapter fell back to a different GPU");
        }
    }
}

int main()
{
    try
    {
        CheckRequestText();
        CheckOrder();
        CheckRequests();
        CheckCreationOrder();
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
