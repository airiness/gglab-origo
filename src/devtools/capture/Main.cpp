#include <origo/capture/Package.h>

#include <chrono>
#include <iostream>
#include <string_view>

int main(int argc, char** argv)
{
    using namespace origo::capture;
    using Clock = std::chrono::steady_clock;
    try
    {
        const auto start = Clock::now();
        if (argc == 5 && std::string_view(argv[1]) == "pack-clear")
        {
            const auto staged = StagedPackage::StageClear(argv[2], argv[3], argv[4]);
            staged.Publish();
            std::cout << "Published " << argv[4] << '\n';
        }
        else if (argc == 3 && std::string_view(argv[1]) == "inspect")
        {
            const auto package = ReadPackage(argv[2]);
            std::cout << "Package " << package.id << " imported run " << package.run << " cutoff "
                      << package.cutoff << '\n';
            for (const auto& item : package.evidence)
            {
                const bool passed = item.state.verification == Verification::Passed;
                std::cout << item.id << " " << item.queue << " " << item.completionPoint << " "
                          << item.artifact << " offset=" << item.offsetBytes
                          << " pitch=" << item.rowPitchBytes
                          << " pixels=" << (passed ? "passed" : "content-error") << '\n';
            }
        }
        else
        {
            std::cerr
                << "Usage: origo-capture pack-clear SOURCE RECIPE DESTINATION | inspect PACKAGE\n";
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
