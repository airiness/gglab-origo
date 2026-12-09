execute_process(
    COMMAND "${sessionTest}" destroy-pending "${shaderDirectory}"
    RESULT_VARIABLE result
    ERROR_VARIABLE error
    TIMEOUT 15)
if(NOT result STREQUAL "1" OR NOT error MATCHES "SceneSession[.]cpp[(][0-9]+[)]: ORIGO_DEV_ASSERT")
    message(FATAL_ERROR "Expected the SceneSession destructor assertion (${result}):\n${error}")
endif()
