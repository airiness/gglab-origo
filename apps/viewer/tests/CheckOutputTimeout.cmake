execute_process(COMMAND "${viewerTest}" --timeout
    RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error TIMEOUT 15)
if(NOT result STREQUAL "1" OR NOT output STREQUAL ""
   OR NOT error MATCHES "retry with protected output"
   OR NOT error MATCHES "output submission cancellation: deferred cancellation: output still pending"
   OR NOT error MATCHES "Origo Viewer: timeout settling the output batch"
   OR error MATCHES "unwound pending output")
    message(FATAL_ERROR "Expected controlled termination with a pending output (${result}):\n${output}${error}")
endif()
