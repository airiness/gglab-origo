# Match the case-sensitive configuration names in the fixed recipe registry.
get_property(multiConfig GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
if(multiConfig)
    set(replayConfigurations "${CMAKE_CONFIGURATION_TYPES}")
else()
    set(replayConfigurations "${CMAKE_BUILD_TYPE}")
endif()
list(FILTER replayConfigurations INCLUDE REGEX "^(Debug|Develop|Release)$")
if(NOT replayConfigurations)
    message(STATUS "Skipping controlled replay (requires Debug, Develop or Release)")
    return()
endif()
if(multiConfig)
    set(replayTestOptions CONFIGURATIONS ${replayConfigurations})
endif()

find_package(Python3 3.8 REQUIRED COMPONENTS Interpreter)
set(replay "${PROJECT_BINARY_DIR}/capture-replay-$<CONFIG>.pyz")
set(replayOptions)
set(replayHosts origo-capture origo-rhi-readback-tests)
if(ORIGO_ENABLE_VULKAN)
    list(APPEND replayOptions --vulkan)
endif()
if(ORIGO_ENABLE_D3D12)
    list(APPEND replayOptions --d3d12)
    if(ORIGO_DEPLOY_D3D12_DEBUG_LAYER)
        list(APPEND replayOptions --debug-layer)
    endif()
endif()
if(TARGET origo-independent-graph-tests AND TARGET origo_graph_capture)
    list(APPEND replayHosts origo-independent-graph-tests)
    get_target_property(shaderRoot origo_graph_test_support ORIGO_SHADER_DEPLOY_DIRECTORY)
    list(APPEND replayOptions --graph "$<TARGET_FILE:origo-independent-graph-tests>"
        --shader "${shaderRoot}/GraphChecks/Composite.orsc" --graph-backends ${origoGraphChecks})
    if(TARGET origo_profile_projection)
        list(APPEND replayOptions --profiled)
    endif()
endif()

if(TARGET origo-viewer)
    list(APPEND replayHosts origo-viewer)
    get_target_property(scenePrograms origo-viewer ORIGO_SCENE_PROGRAMS)
    get_target_property(detailedPrograms origo-viewer ORIGO_DETAILED_PROGRAMS)
    get_target_property(viewerChecks origo-viewer ORIGO_VIEWER_CHECKS)
    list(APPEND replayOptions --viewer "$<TARGET_FILE:origo-viewer>" --viewer-tests "${viewerChecks}"
        --scene ${scenePrograms} --detailed ${detailedPrograms})
    if(TARGET origo_profiling AND ORIGO_ENABLE_PROFILING)
        list(APPEND replayOptions --measurement)
    endif()
endif()

# Bind the launcher to the deployed artifacts, including the configuration-specific shader.
# No process or platform dependencies are added to the offline reader or Capture IO.
set(replayEnabled "$<IN_LIST:$<CONFIG>,${replayConfigurations}>")
set(buildReplay "${Python3_EXECUTABLE}" -B -I -S "${CMAKE_CURRENT_SOURCE_DIR}/build_replay.py"
    --output "${replay}" --config "$<CONFIG>" --tool "$<TARGET_FILE:origo-capture>"
    --reader "${PROJECT_BINARY_DIR}/capture-reader.pyz"
    --clear "$<TARGET_FILE:origo-rhi-readback-tests>" ${replayOptions})
set(skipReplay "${CMAKE_COMMAND}" -E echo "Skipping controlled replay for $<CONFIG>")
add_custom_target(origo-capture-replay ALL
    COMMAND "$<IF:${replayEnabled},${buildReplay},${skipReplay}>"
    COMMAND_EXPAND_LISTS
    BYPRODUCTS "$<${replayEnabled}:${replay}>"
    SOURCES build_replay.py replay.py graph_receipts.py
        tests/check_replay_run.py tests/check_replay_layout.py tests/check_viewer_replay.py
    VERBATIM)
add_dependencies(origo-capture-replay origo-capture-compare ${replayHosts})
origo_source_tree(origo-capture-replay .)
set_property(TARGET origo-capture-replay PROPERTY FOLDER "Tools")

set(checkReplay "${Python3_EXECUTABLE}" -B -I -S "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_replay_run.py" "${replay}")
add_test(NAME origo-capture-replay-contracts COMMAND ${checkReplay} --contracts ${replayTestOptions})
add_test(NAME origo-capture-replay-layout
    COMMAND "${Python3_EXECUTABLE}" -B -I -S "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_replay_layout.py"
        "$<TARGET_FILE:origo-capture>" "$<CONFIG>" ${replayTestOptions})
set_tests_properties(origo-capture-replay-contracts origo-capture-replay-layout
    PROPERTIES LABELS "core;capture" TIMEOUT 60)
foreach(api IN ITEMS vulkan d3d12)
    string(TOUPPER "${api}" backend)
    if(ORIGO_ENABLE_${backend})
        set(validation)
        if(api STREQUAL "d3d12" AND ORIGO_DEPLOY_D3D12_DEBUG_LAYER)
            set(validation --strict-validation)
        endif()
        add_test(NAME origo-capture-replay-${api} COMMAND ${checkReplay} --backend ${api} ${validation}
            ${replayTestOptions})
        set_tests_properties(origo-capture-replay-${api} PROPERTIES
            LABELS "extended;capture;gpu" TIMEOUT 180 SKIP_RETURN_CODE 77)
        if(TARGET origo-viewer)
            add_test(NAME origo-capture-replay-viewer-${api}
                COMMAND "${Python3_EXECUTABLE}" -B -I -S
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_viewer_replay.py"
                    "${replay}" --backend ${api} ${validation} ${replayTestOptions})
            set_tests_properties(origo-capture-replay-viewer-${api} PROPERTIES
                LABELS "extended;capture;gpu;viewer" TIMEOUT 240 SKIP_RETURN_CODE 77)
        endif()
    endif()
endforeach()
