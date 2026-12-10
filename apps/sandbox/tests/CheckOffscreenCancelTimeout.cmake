execute_process(
    COMMAND "${sandboxTest}" --offscreen-cancel-timeout
    RESULT_VARIABLE result
    ERROR_VARIABLE error
    TIMEOUT 12)
if(NOT result STREQUAL "1"
   OR NOT error MATCHES "Sandbox shutdown timed out settling an offscreen batch after fake submit"
   OR NOT error MATCHES "scripted cancel: offscreen cancellation deferred")
    message(FATAL_ERROR "Expected the offscreen cancellation timeout (${result}):\n${error}")
endif()
