# Check the whole selection before publishing any changes. Rehashing an existing
# container without its generation record would bless stale or damaged bytecode.
function(check_programs directory)
    foreach(program IN LISTS PROGRAMS)
        set(input "${directory}/${program}.orsc")
        file(READ "${DIGEST_DIRECTORY}/${program}.sha256" expected LIMIT 65)
        file(SHA256 "${input}" actual)
        if(NOT actual STREQUAL expected)
            message(FATAL_ERROR "Shader digest mismatch: ${input} (expected ${expected}, got ${actual})")
        endif()
    endforeach()
endfunction()

check_programs("${SOURCE}")
if(INSTALL_PROGRAMS)
    # Use the regular install manifest, then verify even files that CMake skipped
    # because their modification times matched.
    foreach(program IN LISTS PROGRAMS)
        file(INSTALL DESTINATION "${DESTINATION}" TYPE FILE FILES "${SOURCE}/${program}.orsc")
    endforeach()
    set(DESTINATION "$ENV{DESTDIR}${DESTINATION}")
endif()
foreach(program IN LISTS PROGRAMS)
    set(INPUT "${SOURCE}/${program}.orsc")
    set(DIGEST "${DIGEST_DIRECTORY}/${program}.sha256")
    set(OUTPUT "${DESTINATION}/${program}.orsc")
    if(EXISTS "${OUTPUT}")
        file(SHA256 "${OUTPUT}" installed)
        file(READ "${DIGEST}" expected LIMIT 65)
        if(installed STREQUAL expected)
            continue()
        endif()
    endif()
    include("${DEPLOY}")
endforeach()
if(INSTALL_PROGRAMS)
    return()
endif()

# Derive the runtime checksums from the verified copies. Do not update the
# header on a failed copy, an invalid container or a concurrent replacement.
execute_process(COMMAND "${TOOL}" ${PROGRAMS} WORKING_DIRECTORY "${DESTINATION}"
    OUTPUT_VARIABLE entries COMMAND_ERROR_IS_FATAL ANY)
check_programs("${DESTINATION}")
set(content [=[#pragma once
#include <cstdint>
namespace origo::viewer::programs
{
    struct Program
    {
        const char* filename;
        std::uint64_t checksum;
    };
@entries@}
]=])
file(CONFIGURE OUTPUT "${MANIFEST}" CONTENT "${content}" @ONLY)
