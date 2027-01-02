# The consumer uses only public target properties and its own deployment rule.
# Check against the compiler's separate records even on timestamp-only installs.
function(deploy source records folder name)
    set(input "${source}/${folder}/${name}.orsc")
    file(READ "${records}/${folder}/${name}.sha256" expected)
    file(SHA256 "${input}" actual)
    if(NOT actual STREQUAL expected)
        message(FATAL_ERROR "Wrong generated program: ${input}")
    endif()
    set(directory "${DESTINATION}/${folder}")
    if(NOT DEFINED HEADER)
        file(INSTALL DESTINATION "${directory}" TYPE FILE FILES "${input}")
        set(directory "$ENV{DESTDIR}${directory}")
    endif()
    set(output "${directory}/${name}.orsc")
    file(MAKE_DIRECTORY "${directory}")
    file(COPY_FILE "${input}" "${output}" ONLY_IF_DIFFERENT)
    file(SHA256 "${output}" delivered)
    if(NOT delivered STREQUAL expected)
        message(FATAL_ERROR "Wrong deployed program: ${output}")
    endif()
    set(digest "${expected}" PARENT_SCOPE)
endfunction()

set(content [=[#pragma once
#include <array>
namespace standalone
{
    struct Program
    {
        const char* filename;
        const char* sha256;
    };
    inline constexpr std::array kScenePrograms{
]=])
foreach(name IN LISTS PROGRAMS)
    deploy("${RENDER}" "${RENDER_HASHES}" SceneShaders "${name}")
    string(APPEND content "        Program{\"${name}.orsc\", \"${digest}\"},\n")
endforeach()
deploy("${PROJECT}" "${PROJECT_HASHES}" Project SwapChannels)
if(DEFINED HEADER)
    string(APPEND content "    };\n    inline constexpr auto kSwapDigest = \"${digest}\";\n}\n")
    file(CONFIGURE OUTPUT "${HEADER}" CONTENT "${content}" @ONLY)
endif()
