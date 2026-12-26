#include <origo/capture/Package.h>

#include <cstdlib>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string_view>

namespace
{
    using namespace origo::capture;

    template <typename F> void MustFail(F operation)
    {
        try
        {
            operation();
        }
        catch (const std::exception&)
        {
            return;
        }
        throw std::runtime_error("Unexpected success");
    }

    void Check(bool condition)
    {
        if (!condition)
        {
            throw std::runtime_error("Invalid capture state");
        }
    }
}

int main(int argc, char** argv)
{
    try
    {
        const bool interrupt = argc > 1 && std::string_view(argv[1]) == "--interrupt";
        if (interrupt)
        {
            --argc;
            ++argv;
        }
        Check(argc == 3 || argc == 4);
        const bool detailed = argc == 4 && std::string_view(argv[1]) == "--detailed";
        const bool measurement = argc == 3;
        const std::filesystem::path root(argv[argc - 1]);
        EvidenceState state;
        Check(!state.HasCompleteEvidence());
        state = {Execution::Complete, Acquisition::Unavailable, Coverage::Unknown,
                 Verification::Unverified};
        Check(!state.HasCompleteEvidence());
        state = {Execution::Complete, Acquisition::Available, Coverage::Partial,
                 Verification::Passed};
        Check(!state.HasCompleteEvidence());
        state.coverage = Coverage::Complete;
        state.verification = Verification::ContentError;
        Check(state.HasCompleteEvidence());
        state.verification = Verification::UntrustedIdentity;
        Check(!state.HasCompleteEvidence());

        const auto report = root / "source.json";
        if (measurement || detailed)
        {
            std::filesystem::copy_file(argv[argc - 2], report);
        }
        const auto stage = [&](const char* name)
        {
            if (detailed)
            {
                return StagedPackage::StageDetailed(report, root / name);
            }
            return measurement ? StagedPackage::StageMeasurement(report, root / name)
                               : StagedPackage::StageClear(argv[1], argv[2], root / name);
        };
        if (interrupt)
        {
            // Terminate with the staged object still alive, before the publication link.
            constexpr int kInterrupted = 23;
            const auto staged = stage("interrupted");
            std::_Exit(kInterrupted);
        }
        (void)stage("cancel");
        MustFail([&] { (void)ReadPackage(root / "cancel"); });
        const auto broken = stage("broken");
        const auto* payload = detailed      ? "detailed.json"
                              : measurement ? "measurement.json"
                                            : "cyan.npy";
        std::filesystem::resize_file(root / "broken" / payload, 10);
        MustFail([&] { broken.Publish(); });
        Check(!std::filesystem::exists(root / "broken" / "manifest.json"));
        const auto altered = stage("altered");
        std::ofstream(root / "altered" / "manifest.pending", std::ios::app) << ' ';
        MustFail([&] { altered.Publish(); });
        Check(!std::filesystem::exists(root / "altered" / "manifest.json"));
        const auto conflict = stage("conflict");
        const auto marker = root / "conflict" / "manifest.json";
        std::ofstream(marker) << "existing";
        MustFail([&] { conflict.Publish(); });
        std::string old;
        std::ifstream(marker) >> old;
        Check(old == "existing");

        const auto good = stage("published");
        MustFail([&] { (void)stage("published"); });
        if (measurement || detailed)
        {
            // A staged snapshot cannot depend on a later version of the source file.
            std::ofstream(report) << "{}";
        }
        good.Publish();
        MustFail([&] { good.Publish(); });
        const auto package = ReadPackage(root / "published");
        Check(package.evidence.at(0).state.HasCompleteEvidence());
        if (detailed)
        {
            Check(package.run.scope == "import" && package.cutoff.domain == "scene-sequence");
            Check(package.evidence.size() == 1 && package.artifacts.size() == 1);
            const auto& item = package.evidence.front();
            Check(item.state.verification == Verification::Unverified);
            const auto& work = std::get<DetailedWork>(item.description);
            Check(work.sequence == package.cutoff.value && work.materialMapCapacity == 25 &&
                  work.capacity == 8 && work.effectiveCount == 8 && work.droppedCount == 17);
        }
        else if (measurement)
        {
            Check(package.run.scope == "native" && package.cutoff.domain == "history-position");
            Check(package.evidence.size() == 1 && package.artifacts.size() == 1);
            const auto& item = package.evidence.front();
            Check(item.state.verification == Verification::Unverified);
            Check(std::get<FrozenMeasurement>(item.description).members == 1);
        }
        else
        {
            Check(package.run.scope == "import" && package.cutoff.domain == "graphics-point");
            Check(package.evidence.size() == 2 && package.artifacts.size() == 5);
            Check(package.evidence.back().state.verification == Verification::Passed);
            Check(std::get<ClearReadback>(package.evidence.back().description).completionPoint ==
                  package.cutoff.value);
        }
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
