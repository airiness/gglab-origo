# Check the launch copy on every build. Recompile the host only if its manifest changes.
file(SHA256 "${SOURCE}/${PROGRAM}" digest)
cmake_path(GET PROGRAM PARENT_PATH directory)
file(MAKE_DIRECTORY "${DESTINATION}/${directory}")
file(COPY_FILE "${SOURCE}/${PROGRAM}" "${DESTINATION}/${PROGRAM}" ONLY_IF_DIFFERENT)
file(CONFIGURE OUTPUT "${MANIFEST}" CONTENT [=[#pragma once
namespace origo::app
{
    inline constexpr char kImGuiProgram[] = "@PROGRAM@";
    inline constexpr char kImGuiProfiles[] = "@PROFILES@";
    inline constexpr char kImGuiSha256[] = "@digest@";
}
]=] @ONLY)
