# Pin the bytes in the launch target. Restore missing copies even on a no-op rebuild.
file(MAKE_DIRECTORY "${DESTINATION}")
set(content [=[#pragma once
#include <array>
namespace origo::render
{
    struct SceneRasterProgram
    {
        const char* filename;
        const char* sha256;
    };
    inline constexpr std::array kSceneRasterPrograms{
]=])
foreach(program IN LISTS PROGRAMS)
    set(name "${program}.orsc")
    file(SHA256 "${SOURCE}/${name}" digest)
    file(COPY_FILE "${SOURCE}/${name}" "${DESTINATION}/${name}" ONLY_IF_DIFFERENT)
    string(APPEND content "        SceneRasterProgram{\"${name}\", \"${digest}\"},\n")
endforeach()
string(APPEND content "    };\n}\n")
file(CONFIGURE OUTPUT "${MANIFEST}" CONTENT "${content}" @ONLY)
