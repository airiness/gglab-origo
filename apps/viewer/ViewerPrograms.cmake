# Bind the executable to the producer's bytes, independently of the launch directory.
execute_process(COMMAND "${TOOL}" ${PROGRAMS} WORKING_DIRECTORY "${SOURCE}"
    OUTPUT_VARIABLE entries COMMAND_ERROR_IS_FATAL ANY)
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
