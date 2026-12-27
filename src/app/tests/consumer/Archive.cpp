#include <origo/capture/Package.h>

#include <cstdio>
#include <exception>

int main()
try
{
    using namespace origo::capture;
    constexpr GraphId kPrimary{1, 2, 3, 4, 5};
    constexpr uint64_t kColorRevision = 7;
    constexpr uint64_t kCutoff = 9;
    const Submission submission{{kPrimary}, kColorRevision};
    const ExecutionSnapshot snapshot{.row = {submission}, .cutoff = kCutoff};
    StagedPackage::StageSnapshot(snapshot, "snapshot").Publish();
    const auto package = ReadPackage("snapshot");
    const auto& record = std::get<ArchivedExecution>(package.evidence.at(0).description);
    return package.cutoff.value == kCutoff && record.row.submission == submission ? 0 : 1;
}
catch (const std::exception& error)
{
    std::fprintf(stderr, "%s\n", error.what());
    return 1;
}
