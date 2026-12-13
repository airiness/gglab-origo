#include <origo/sandbox/Run.h>

int main(int argc, char** argv)
{
    return origo::sandbox::Run(argc, argv, origo::app::RunMode::CommandLine).exitCode;
}
