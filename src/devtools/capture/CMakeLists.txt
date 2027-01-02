set(snapshotHeaders include/origo/capture/Submission.h include/origo/capture/ExecutionSnapshot.h
    include/origo/capture/SceneEvidence.h)
set(submissionHeader include/origo/capture/WorkObservation.h
    include/origo/capture/EvidenceIndex.h include/origo/capture/Retention.h)
set(runtimeSources WorkObservation.cpp Submission.cpp EvidenceIndex.cpp Retention.cpp RetentionStore.h)
if(ORIGO_BUILD_CAPTURE)
    add_library(origo_capture STATIC ${runtimeSources})
    add_library(origo::capture ALIAS origo_capture)
    target_compile_features(origo_capture PUBLIC cxx_std_20)
    target_sources(origo_capture PUBLIC FILE_SET HEADERS BASE_DIRS include FILES ${submissionHeader} ${snapshotHeaders})
    origo_set_msvc_options(origo_capture)
    origo_source_tree(origo_capture .)
    origo_verify_interface_headers(origo_capture)
    set_property(TARGET origo_capture PROPERTY FOLDER "Engine/DevTools")
else()
    origo_exclude_sources(${runtimeSources} ${submissionHeader})
    if(NOT ORIGO_BUILD_CAPTURE_IO)
        origo_exclude_sources(${snapshotHeaders})
    endif()
endif()
if(TARGET origo_capture AND PROJECT_IS_TOP_LEVEL AND BUILD_TESTING AND NOT CMAKE_CROSSCOMPILING)
    add_executable(origo-submission-tests tests/SubmissionTests.cpp)
    target_link_libraries(origo-submission-tests PRIVATE origo::capture origo::core)
    origo_set_msvc_options(origo-submission-tests)
    origo_source_tree(origo-submission-tests .)
    set_property(TARGET origo-submission-tests PROPERTY FOLDER "Tests/DevTools")
    add_test(NAME origo-capture-submission COMMAND origo-submission-tests)
    set_tests_properties(origo-capture-submission PROPERTIES LABELS "core;capture" TIMEOUT 15)
    add_executable(origo-evidence-index-tests tests/EvidenceIndexTests.cpp)
    target_link_libraries(origo-evidence-index-tests PRIVATE origo::capture origo::core)
    origo_set_msvc_options(origo-evidence-index-tests)
    origo_source_tree(origo-evidence-index-tests .)
    set_property(TARGET origo-evidence-index-tests PROPERTY FOLDER "Tests/DevTools")
    add_test(NAME origo-capture-history COMMAND origo-evidence-index-tests)
    set_tests_properties(origo-capture-history PROPERTIES LABELS "core;capture" TIMEOUT 15)
    add_executable(origo-observation-tests tests/ObservationTests.cpp)
    target_link_libraries(origo-observation-tests PRIVATE origo::capture origo::core)
    origo_set_msvc_options(origo-observation-tests)
    origo_source_tree(origo-observation-tests .)
    set_property(TARGET origo-observation-tests PROPERTY FOLDER "Tests/DevTools")
    add_test(NAME origo-capture-observation COMMAND origo-observation-tests)
    set_tests_properties(origo-capture-observation PROPERTIES LABELS "core;capture" TIMEOUT 15)
    add_executable(origo-retention-tests tests/RetentionTests.cpp)
    target_link_libraries(origo-retention-tests PRIVATE origo::capture origo::core)
    origo_set_msvc_options(origo-retention-tests)
    origo_source_tree(origo-retention-tests .)
    set_property(TARGET origo-retention-tests PROPERTY FOLDER "Tests/DevTools")
    add_test(NAME origo-capture-retention COMMAND origo-retention-tests)
    set_tests_properties(origo-capture-retention PROPERTIES LABELS "core;capture" TIMEOUT 15)
else()
    origo_exclude_sources(tests/ObservationTests.cpp tests/SubmissionTests.cpp tests/EvidenceIndexTests.cpp tests/RetentionTests.cpp)
endif()

set(captureSources Package.cpp Clear.cpp Measurement.cpp Detailed.cpp SnapshotArchive.cpp SceneArchive.cpp SceneReview.cpp Archive.h
    Replay.cpp Replay.h PathEncoding.h)
set(captureHeader include/origo/capture/Package.h)
if(WIN32)
    list(APPEND captureSources Win32Digest.cpp)
    origo_exclude_sources(OpenSslDigest.cpp)
else()
    list(APPEND captureSources OpenSslDigest.cpp)
    origo_exclude_sources(Win32Digest.cpp)
endif()
if(NOT ORIGO_BUILD_CAPTURE_IO)
    origo_exclude_sources(${captureSources} ${captureHeader} Main.cpp tests/PackageTests.cpp tests/SnapshotTests.cpp tests/ObservationCosts.cpp)
    return()
endif()

include("${PROJECT_SOURCE_DIR}/cmake/Json.cmake")
add_library(origo_capture_io STATIC ${captureSources})
add_library(origo::capture_io ALIAS origo_capture_io)
target_sources(origo_capture_io PUBLIC FILE_SET HEADERS BASE_DIRS include FILES ${captureHeader} ${snapshotHeaders})
target_link_libraries(origo_capture_io PUBLIC origo::core PRIVATE nlohmann_json::nlohmann_json)
if(WIN32)
    target_link_libraries(origo_capture_io PRIVATE bcrypt)
else()
    find_package(OpenSSL REQUIRED COMPONENTS Crypto)
    target_link_libraries(origo_capture_io PRIVATE OpenSSL::Crypto)
endif()
origo_set_msvc_options(origo_capture_io)
origo_source_tree(origo_capture_io .)
origo_verify_interface_headers(origo_capture_io)
set_property(TARGET origo_capture_io PROPERTY FOLDER "Engine/DevTools")

add_executable(origo-capture Main.cpp recipes/reverse.json
    recipes/overview.json recipes/quadrants-clear.json)
target_link_libraries(origo-capture PRIVATE origo::capture_io)
origo_set_msvc_options(origo-capture)
origo_source_tree(origo-capture .)
set_property(TARGET origo-capture PROPERTY FOLDER "Tools")

if(PROJECT_IS_TOP_LEVEL AND NOT CMAKE_CROSSCOMPILING)
    find_package(Python3 3.8 REQUIRED COMPONENTS Interpreter)
    set(reader "${PROJECT_BINARY_DIR}/capture-reader.pyz")
    set(tools "${PROJECT_SOURCE_DIR}/tools")
    set(readerSources "${tools}/capture/build_reader.py" "${tools}/capture/verify_package.py"
        "${tools}/capture/verify_snapshot.py"
        "${tools}/capture/measurement.py" "${tools}/capture/work_reference.py"
        "${tools}/d3d12_diagnostics.py" "${tools}/rhi_diagnostics.py" "${tools}/vulkan_layers.py")
    set(ORIGO_CAPTURE_VIEWER_TESTS "" CACHE PATH "Trusted Viewer checks for offline Capture tools")
    set(viewerOptions)
    set(viewerSources)
    set(viewerRecipe)
    set(viewerChecks "${ORIGO_CAPTURE_VIEWER_TESTS}")
    if(TARGET origo-viewer)
        get_target_property(viewerChecks origo-viewer ORIGO_VIEWER_CHECKS)
        if(ORIGO_CAPTURE_VIEWER_TESTS AND NOT ORIGO_CAPTURE_VIEWER_TESTS STREQUAL viewerChecks)
            message(FATAL_ERROR "ORIGO_CAPTURE_VIEWER_TESTS conflicts with the selected Viewer at ${viewerChecks}")
        endif()
    endif()
    if(NOT viewerChecks STREQUAL "")
        if(NOT EXISTS "${viewerChecks}/courtyard_reference.py")
            message(FATAL_ERROR "Missing Viewer courtyard checks at ${viewerChecks}")
        endif()
        set(viewerRecipe "${viewerChecks}/recipes/courtyard-replay.json")
        list(APPEND viewerOptions --viewer-tests "${viewerChecks}")
        list(APPEND readerSources "${viewerChecks}/courtyard_reference.py")
        list(APPEND viewerSources "${viewerChecks}/viewer_receipts.py"
            "${viewerChecks}/viewer_test_support.py" "${viewerChecks}/run_courtyard_capture.py")
    endif()
    # A reconfigure can remove rules without touching any remaining source.
    set(readerSettings "${CMAKE_CURRENT_BINARY_DIR}/reader-settings.txt")
    file(CONFIGURE OUTPUT "${readerSettings}" CONTENT "${viewerOptions}\n")
    add_custom_command(OUTPUT "${reader}"
        COMMAND "${Python3_EXECUTABLE}" -B -I -S "${tools}/capture/build_reader.py" "${reader}" ${viewerOptions}
        DEPENDS "${readerSettings}" ${readerSources} VERBATIM)
    add_custom_target(origo-capture-reader DEPENDS "${reader}" SOURCES ${readerSources})
    origo_source_tree(origo-capture-reader "${tools}/capture")
    set_property(TARGET origo-capture-reader PROPERTY FOLDER "Tools")
    add_dependencies(origo-capture origo-capture-reader)

    # The optional stdio process imports the MCP SDK only at launch.
    set(adapter "${PROJECT_BINARY_DIR}/capture-mcp.pyz")
    set(adapterSources ${readerSources} "${tools}/capture/live.py"
        "${tools}/capture/mcp_tools.py" "${tools}/capture/mcp_adapter.py")
    add_custom_command(OUTPUT "${adapter}"
        COMMAND "${Python3_EXECUTABLE}" -B -I -S "${tools}/capture/build_reader.py" "${adapter}" --mcp ${viewerOptions}
        DEPENDS "${readerSettings}" ${adapterSources} VERBATIM)
    add_custom_target(origo-capture-mcp DEPENDS "${adapter}" SOURCES ${adapterSources}
        "${tools}/capture/tests/check_mcp.py")
    origo_source_tree(origo-capture-mcp "${tools}/capture")
    set_property(TARGET origo-capture-mcp PROPERTY FOLDER "Tools")

    set(comparator "$<TARGET_FILE_DIR:origo-capture>/capture-compare.pyz")
    add_custom_target(origo-capture-compare ALL
        COMMAND "${Python3_EXECUTABLE}" -B -I -S "${tools}/capture/build_reader.py" "${comparator}" --compare ${viewerOptions}
        SOURCES ${readerSources} "${tools}/capture/compare.py"
            "${tools}/capture/comparison_sources.py" "${tools}/capture/comparison_rules.py"
            ${viewerSources} "${tools}/capture/graph_receipts.py"
            "${tools}/capture/replay.py" "${PROJECT_SOURCE_DIR}/src/rhi/tests/readback.py"
            "${PROJECT_SOURCE_DIR}/src/rhi/tests/offscreen_recipe.py"
            "${tools}/capture/tests/check_compare.py"
        VERBATIM)
    add_dependencies(origo-capture-compare origo-capture)
    origo_source_tree(origo-capture-compare "${tools}/capture")
    set_property(TARGET origo-capture-compare PROPERTY FOLDER "Tools")
    if(BUILD_TESTING)
        add_test(NAME origo-capture-compare COMMAND "${Python3_EXECUTABLE}" -B -I -S
            "${tools}/capture/tests/check_compare.py" "${comparator}")
        set_tests_properties(origo-capture-compare PROPERTIES LABELS "core;capture" TIMEOUT 90)
    endif()
endif()

if(PROJECT_IS_TOP_LEVEL AND BUILD_TESTING AND NOT CMAKE_CROSSCOMPILING)
    if(TARGET origo_capture)
        add_executable(origo-observation-costs tests/ObservationCosts.cpp)
        target_link_libraries(origo-observation-costs PRIVATE origo::capture origo::capture_io origo::core nlohmann_json::nlohmann_json)
        origo_set_msvc_options(origo-observation-costs)
        origo_source_tree(origo-observation-costs .)
        set_property(TARGET origo-observation-costs PROPERTY FOLDER "Tests/DevTools")
        add_test(NAME origo-capture-pressure COMMAND origo-observation-costs check)
        set_tests_properties(origo-capture-pressure PROPERTIES LABELS "core;capture" TIMEOUT 30)

        add_executable(origo-snapshot-tests tests/SnapshotTests.cpp tests/check_snapshot.py)
        target_link_libraries(origo-snapshot-tests PRIVATE origo::capture origo::capture_io origo::core)
        origo_set_msvc_options(origo-snapshot-tests)
        origo_source_tree(origo-snapshot-tests .)
        set_property(TARGET origo-snapshot-tests PROPERTY FOLDER "Tests/DevTools")
        add_dependencies(origo-snapshot-tests origo-capture origo-capture-mcp)
        add_test(NAME origo-capture-mcp-tools COMMAND "${Python3_EXECUTABLE}" -B -I -S
            "${tools}/capture/tests/check_mcp.py" "${adapter}" "${reader}" "$<TARGET_FILE:origo-snapshot-tests>")
        set_tests_properties(origo-capture-mcp-tools PROPERTIES LABELS "core;capture;tools" TIMEOUT 30)
        set(snapshotCheck "${Python3_EXECUTABLE}" -B -I -S "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_snapshot.py"
            "$<TARGET_FILE:origo-capture>" "${reader}")
        add_test(NAME origo-capture-snapshot COMMAND ${snapshotCheck} "$<TARGET_FILE:origo-snapshot-tests>")
        set_tests_properties(origo-capture-snapshot PROPERTIES LABELS "core;capture" TIMEOUT 60)
        if(TARGET origo-viewer-window-tests)
            add_test(NAME origo-capture-snapshot-viewer COMMAND ${snapshotCheck}
                "$<TARGET_FILE:origo-viewer-window-tests>" "$<TARGET_FILE_DIR:origo-viewer>/shaders/SceneShaders"
                "$<TARGET_EXISTS:origo_profile_projection>")
            set_tests_properties(origo-capture-snapshot-viewer PROPERTIES LABELS "core;capture;viewer" TIMEOUT 60)
            if(TARGET origo-viewer-work-tests)
                add_dependencies(origo-viewer-work-tests origo-capture)
                foreach(backend IN ITEMS vulkan d3d12)
                    string(TOUPPER "${backend}" upper)
                    if(ORIGO_ENABLE_${upper})
                        set(sceneTest "origo-capture-snapshot-scene-${backend}")
                        add_test(NAME ${sceneTest} COMMAND ${snapshotCheck}
                            "$<TARGET_FILE:origo-viewer-work-tests>" --scene "${backend}"
                            "$<TARGET_FILE_DIR:origo-viewer>/shaders/SceneShaders")
                        set_tests_properties(${sceneTest} PROPERTIES LABELS "extended;capture;viewer;gpu" TIMEOUT 90)
                    endif()
                endforeach()
            endif()
        endif()
    else()
        origo_exclude_sources(tests/SnapshotTests.cpp tests/ObservationCosts.cpp)
    endif()
    add_executable(origo-capture-tests tests/PackageTests.cpp tests/check_packages.py tests/check_clear.py
        tests/check_measurement.py tests/check_handoff.py tests/check_work.py
        tests/check_relocation.py tests/check_replay.py tests/viewer-window-fifo-v3.json)
    target_link_libraries(origo-capture-tests PRIVATE origo::capture_io)
    origo_set_msvc_options(origo-capture-tests)
    set_property(TARGET origo-capture-tests PROPERTY FOLDER "Tests/DevTools")
    add_dependencies(origo-capture-tests origo-capture-compare)
    add_test(NAME origo-capture-replay-recipes
        COMMAND "${Python3_EXECUTABLE}" -B -I -S "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_replay.py"
            "$<TARGET_FILE:origo-capture>" ${viewerRecipe})
    set_tests_properties(origo-capture-replay-recipes PROPERTIES LABELS "core;capture" TIMEOUT 60)
    add_test(NAME origo-capture-packages
        COMMAND "${Python3_EXECUTABLE}" -B -I -S "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_packages.py"
            "$<TARGET_FILE:origo-capture>" "$<TARGET_FILE:origo-capture-tests>" "${reader}")
    set_tests_properties(origo-capture-packages PROPERTIES LABELS "core;capture" TIMEOUT 90)
    add_test(NAME origo-capture-measurement
        COMMAND "${Python3_EXECUTABLE}" -B -I -S "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_measurement.py"
            "$<TARGET_FILE:origo-capture>" "$<TARGET_FILE:origo-capture-tests>" "${reader}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/viewer-window-fifo-v3.json")
    set_tests_properties(origo-capture-measurement PROPERTIES LABELS "core;capture" TIMEOUT 90)
    add_test(NAME origo-capture-work
        COMMAND "${Python3_EXECUTABLE}" -B -I -S "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_work.py" "${reader}")
    set_tests_properties(origo-capture-work PROPERTIES LABELS "core;capture" TIMEOUT 30)
    if(viewerOptions)
        target_sources(origo-capture-tests PRIVATE "${viewerRecipe}" "${viewerChecks}/check_detailed.py"
            "${viewerChecks}/check_detailed_gpu.py" "${viewerChecks}/check_courtyard_comparison.py")
        add_test(NAME origo-capture-detailed
            COMMAND "${Python3_EXECUTABLE}" -B -I -S "${viewerChecks}/check_detailed.py"
                "$<TARGET_FILE:origo-capture>" "$<TARGET_FILE:origo-capture-tests>" "${reader}")
        add_test(NAME origo-capture-compare-courtyard
            COMMAND "${Python3_EXECUTABLE}" -B -I -S "${viewerChecks}/check_courtyard_comparison.py" "${comparator}")
        set_tests_properties(origo-capture-detailed origo-capture-compare-courtyard
            PROPERTIES LABELS "core;capture;viewer" TIMEOUT 90)
    endif()
    origo_source_tree(origo-capture-tests .)
    add_test(NAME origo-capture-relocation
        COMMAND "${Python3_EXECUTABLE}" -B -I -S "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_relocation.py"
            "$<TARGET_FILE:origo-capture>" "$<TARGET_FILE:origo-capture-tests>" "${reader}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/viewer-window-fifo-v3.json" ${viewerOptions})
    set_tests_properties(origo-capture-relocation PROPERTIES LABELS "core;capture" TIMEOUT 90)
    if(TARGET origo-measurement-reports)
        add_test(NAME origo-capture-handoff
            COMMAND "${Python3_EXECUTABLE}" -B -I -S "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_handoff.py"
                "$<TARGET_FILE:origo-capture>" "${reader}" "$<TARGET_FILE:origo-measurement-reports>")
        set_tests_properties(origo-capture-handoff PROPERTIES LABELS "core;capture" TIMEOUT 120)
    endif()
    if(TARGET origo-rhi-readback-tests OR TARGET origo-viewer)
        foreach(api IN ITEMS vulkan d3d12)
            string(TOUPPER "${api}" backend)
            if(ORIGO_ENABLE_${backend})
                set(validation)
                if(api STREQUAL "d3d12" AND ORIGO_DEPLOY_D3D12_DEBUG_LAYER)
                    set(validation --strict-validation)
                endif()
                if(TARGET origo-rhi-readback-tests)
                    add_test(NAME origo-capture-clear-${api}
                        COMMAND "${Python3_EXECUTABLE}" -B -I -S "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_clear.py"
                            --tool "$<TARGET_FILE:origo-capture>" --reader "${reader}"
                            --exe "$<TARGET_FILE:origo-rhi-readback-tests>" --backend ${api} ${validation})
                    set_tests_properties(origo-capture-clear-${api} PROPERTIES
                        LABELS "extended;capture;gpu" TIMEOUT 90 SKIP_RETURN_CODE 77)
                endif()
                if(TARGET origo-viewer)
                    add_test(NAME origo-capture-detailed-${api}
                        COMMAND "${Python3_EXECUTABLE}" -B -I -S "${viewerChecks}/check_detailed_gpu.py"
                            --tool "$<TARGET_FILE:origo-capture>" --reader "${reader}"
                            --viewer "$<TARGET_FILE:origo-viewer>" --backend ${api} --ctest ${validation})
                    set_tests_properties(origo-capture-detailed-${api} PROPERTIES
                        LABELS "extended;capture;gpu;viewer" TIMEOUT 180 SKIP_RETURN_CODE 77)
                endif()
            endif()
        endforeach()
    endif()
else()
    origo_exclude_sources(tests/PackageTests.cpp tests/SnapshotTests.cpp tests/ObservationCosts.cpp)
endif()
