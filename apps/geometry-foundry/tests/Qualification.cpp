#include "Cycle.h"
#include "Win32Offscreen.h"

#include <fstream>

int main(int argc, char** argv)
try
{
    using namespace origo::foundry;
    const auto launched = qualification::Clock::now();
    Require(argc == 5, "Expected backend, explicit adapter, plan.json and fresh directory");
    std::ifstream file(argv[3]);
    const auto plan = Json::parse(file);
    const fs::path path = argv[4];
    Require(fs::create_directories(path), "Use a new output directory");
    fs::copy_file(argv[3], path / "plan.json");
    WithDevice(argv[1], argv[2], true, [&](auto& device, const auto& shaders)
               { qualification::Run(device, shaders, plan, path, launched); });
    return 0;
}
catch (const std::exception& error)
{
    std::cerr << error.what() << '\n';
    return 1;
}
