# Exercise the executable with real files. Text-mode streams can treat SUB as EOF on Windows.
string(RANDOM LENGTH 12 suffix)
set(root "${CMAKE_CURRENT_BINARY_DIR}/replay-${suffix}")
file(MAKE_DIRECTORY "${root}")

function(check_run name expected reason)
    execute_process(COMMAND ${ARGN} WORKING_DIRECTORY "${root}"
        RESULT_VARIABLE result ERROR_VARIABLE diagnostic)
    if(NOT "${result}" STREQUAL "${expected}" OR NOT diagnostic MATCHES "${reason}")
        message(FATAL_ERROR "${name}: exit ${result}, expected ${expected}. ${diagnostic}")
    endif()
endfunction()

set(input "foundry-cpu-1 60 1 0 1 2 1\n1 1 0 burst 1\n")
file(WRITE "${root}/input" "${input}")
check_run(record 0 "^$" "${REPLAY}" input trace)
file(READ "${root}/trace" trace)
foreach(style IN ITEMS LF CRLF)
    file(CONFIGURE OUTPUT "${root}/recipe" CONTENT "${input}" NEWLINE_STYLE ${style})
    file(CONFIGURE OUTPUT "${root}/reference" CONTENT "${trace}" NEWLINE_STYLE ${style})
    check_run("${style}" 0 "^$" "${REPLAY}" recipe "good-${style}" reference)
    check_run("compare-${style}" 0 "^$" "${TESTS}" --compare trace reference)

    foreach(tail IN ITEMS extra sub)
        set(prefix "")
        if(tail STREQUAL "sub")
            string(ASCII 26 prefix)
        endif()
        file(CONFIGURE OUTPUT "${root}/bad-input" CONTENT "${input}${prefix}2 2 0 clear\n"
            NEWLINE_STYLE ${style})
        file(CONFIGURE OUTPUT "${root}/bad-reference" CONTENT "${trace}${prefix}tick 3 event 2\n"
            NEWLINE_STYLE ${style})
        check_run("input-${tail}-${style}" 1 "Trailing data" "${REPLAY}" bad-input)
        check_run("reference-${tail}-${style}" 1 "extra trace records"
            "${REPLAY}" recipe "bad-${tail}-${style}" bad-reference)
        check_run("actual-${tail}-${style}" 1 "extra trace records"
            "${TESTS}" --compare reference bad-reference)
    endforeach()
endforeach()
