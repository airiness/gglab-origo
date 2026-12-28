# Drive the console without supplying an endpoint, tick stamps or serials.
string(RANDOM LENGTH 12 suffix)
set(root "${CMAKE_CURRENT_BINARY_DIR}/recording-${suffix}")
file(MAKE_DIRECTORY "${root}")

function(record name commands)
    file(WRITE "${root}/${name}.in" "start 60 2 17 3\n${commands}")
    execute_process(COMMAND "${REPLAY}" --record "${name}" ${ARGN}
        INPUT_FILE "${root}/${name}.in" WORKING_DIRECTORY "${root}"
        RESULT_VARIABLE result ERROR_VARIABLE diagnostic)
    if(NOT "${result}" STREQUAL "0" OR NOT diagnostic STREQUAL "")
        message(FATAL_ERROR "${name} failed (${result}) ${diagnostic}")
    endif()
endfunction()

function(reject name commands reason)
    file(WRITE "${root}/${name}.in" "start 60 2 17 3\n${commands}")
    execute_process(COMMAND "${REPLAY}" --record "${name}"
        INPUT_FILE "${root}/${name}.in" WORKING_DIRECTORY "${root}"
        RESULT_VARIABLE result ERROR_VARIABLE diagnostic)
    if(NOT "${result}" STREQUAL "1" OR NOT diagnostic MATCHES "${reason}" OR EXISTS "${root}/${name}")
        message(FATAL_ERROR "Unexpected ${name} result (${result}) ${diagnostic}")
    endif()
endfunction()

set(commands [=[preview 8 burst 3
preview 7 burst 1
cancel
queue 7 rate 90
preview 7 burst 3
preview 7 burst 1
advance 1
pause
commit
advance 3
step
advance 4
queue 7 rate 0
queue 7 clear
resume
advance 2
stop
]=])
record(live "${commands}" checkpoints)
record(quiet "queue 7 rate 90\nstep\nqueue 7 burst 1\nstep\nqueue 7 rate 0\nqueue 7 clear\nadvance 2\nstop\n")
set(expected [=[foundry-cpu-1 60 2 17 3 4 4
1 1 7 rate 90
2 2 7 burst 1
3 3 7 rate 0
3 4 7 clear
]=])
foreach(name IN ITEMS live quiet)
    file(READ "${root}/${name}" saved)
    if(NOT saved STREQUAL expected)
        message(FATAL_ERROR "Unexpected ${name} recording\n${saved}")
    endif()
endforeach()
execute_process(COMMAND "${REPLAY}" live trace WORKING_DIRECTORY "${root}" COMMAND_ERROR_IS_FATAL ANY)
file(READ "${root}/trace" trace)
file(READ "${root}/checkpoints" live)
string(FIND "${trace}" "tick 0 event 0" begin)
string(SUBSTRING "${trace}" ${begin} -1 replayed)
if(NOT replayed STREQUAL live OR NOT live MATCHES "tick 2 candidate 7/3/1 config 0 reject capacity"
        OR NOT live MATCHES "tick 3 death 2 clear" OR NOT live MATCHES "tick 4 live 0 births 2 deaths 2 rejected 2")
    message(FATAL_ERROR "Recorded steps differ from replay or hand calculation\n${live}")
endif()

reject(pending "advance 1\npause\nqueue 7 burst 1\nstop\n" "Unprocessed events")
reject(eof "advance 2\n" "Missing stop")
reject(extra "queue 1 burst 2 3\nstep\nstop\n" "Extra command fields")
reject(stale "preview 7 burst 1\ncancel\ncommit\nstep\nstop\n" "No preview")
reject(budget "queue 7 burst 4\nstep\nstop\n" "Candidate budget")
