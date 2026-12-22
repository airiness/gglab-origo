#include <origo/capture/Package.h>

#include <fstream>
#include <iostream>
#include <stdexcept>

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
        Check(argc == 4);
        const std::filesystem::path root(argv[3]);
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

        const auto stage = [&](const char* name)
        { return StagedPackage::StageClear(argv[1], argv[2], root / name); };
        (void)stage("cancel");
        MustFail([&] { (void)ReadPackage(root / "cancel"); });
        const auto broken = stage("broken");
        std::filesystem::resize_file(root / "broken" / "cyan.npy", 10);
        MustFail([&] { broken.Publish(); });
        Check(!std::filesystem::exists(root / "broken" / "manifest.json"));
        const auto conflict = stage("conflict");
        const auto marker = root / "conflict" / "manifest.json";
        std::ofstream(marker) << "existing";
        MustFail([&] { conflict.Publish(); });
        std::string old;
        std::ifstream(marker) >> old;
        Check(old == "existing");

        const auto good = stage("published");
        good.Publish();
        MustFail([&] { good.Publish(); });
        MustFail([&] { (void)stage("published"); });
        const auto package = ReadPackage(root / "published");
        Check(package.evidence.size() == 2 && package.artifacts.size() == 5);
        Check(package.evidence.front().state.HasCompleteEvidence());
        Check(package.evidence.back().state.verification == Verification::Passed);
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
