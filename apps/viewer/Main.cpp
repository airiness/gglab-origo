#include <origo/viewer/Run.h>

int main(int argc, char** argv)
{
    return origo::viewer::Run(argc, argv, origo::app::RunMode::CommandLine).exitCode;
}
