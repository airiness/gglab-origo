#include <origo/capture/EvidenceIndex.h>
#include <origo/capture/Package.h>
#include <origo/core/Require.h>

#include <array>
#include <iostream>

int main(int argc, char** argv)
try
{
    using namespace origo::capture;
    using origo::core::Require;
    Require(argc == 2, "expected snapshot directory");
    const auto root = std::filesystem::path(argv[1]);
    constexpr uint64_t kRun = UINT64_MAX - 1;
    constexpr GraphId kPrimary{kRun, 436, 437, 438, UINT64_MAX - 1};
    constexpr GraphId kOutput{kRun, 436, 439, 440, UINT64_MAX};
    EvidenceIndex index(kRun, {2, 8, 4096, 1, 3, 3 * sizeof(WorkItem)}, {2, 3, 4, 3, 8192});
    Submission scene{{kPrimary}, 8, Publication{9, 1, 2}, Delivery::Pending};
    Require(index.Append(scene), "append");
    const auto live = index.Hold(kPrimary, {1, 2});
    auto before = index.Freeze(live.key);
    const std::array<WorkItem, 3> keys{{{4, 1, 1, 8}, {4, 2, 1, 8}, {5, 0, 4, 7}}};
    Require(before && scene.BindOutput({kOutput}, kPrimary.point, 8, true) &&
                scene.Present(kOutput, Presentation::Failed) &&
                scene.DeliverWork(*scene.publication, kPrimary.point, WorkCounts{7, 3}) &&
                index.Update(scene, std::span{keys}),
            "delivery");
    auto after = index.Freeze(live.key);
    Require(after && index.Release(live.key) && !before->row.submission.output &&
                after->items.size() == 2 && after->items[0] == keys[1],
            "cutoff");
    const auto path = root / "slice";
    const auto staged = StagedPackage::StageSnapshot(*after, path);
    after = {};
    before = {};
    Require(!index.Retained().activeBytes && !std::filesystem::exists(path / "manifest.json"),
            "staging retained a reader or published early");
    staged.Publish();
    const auto package = ReadPackage(path);
    const auto& record = std::get<ArchivedExecution>(package.evidence.at(0).description);
    Require(record.row.submission == scene && record.items.size() == 2 &&
                record.items[1] == keys[2],
            "lost submitted output or changed Work slice");
    const GraphId independent{kRun, 445, 446, 447, UINT64_MAX};
    Require(index.Append({{independent}, 10}), "independent");
    const auto held = index.Hold(independent);
    auto only = index.Freeze(held.key);
    Require(only && index.Release(held.key), "independent hold");
    StagedPackage::StageSnapshot(*only, root / "independent").Publish();
    return 0;
}
catch (const std::exception& error)
{
    std::cerr << error.what() << '\n';
    return 1;
}
