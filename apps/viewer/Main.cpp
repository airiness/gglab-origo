#include <origo/viewer/Run.h>

#include <iostream>

int main(int argc, char** argv)
{
    const auto result = origo::viewer::Run(argc, argv, origo::app::RunMode::CommandLine);
    // A redirected completion record can still be buffered after the Viewer shuts down.
    if (result.exitCode == 0 && !std::cout.flush())
    {
        std::cerr << "Origo Viewer: failed to flush standard output\n";
        return 1;
    }
    return result.exitCode;
}
