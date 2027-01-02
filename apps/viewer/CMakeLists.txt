cmake_minimum_required(VERSION 3.24)
if(CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
    project(OrigoViewer LANGUAGES CXX)
    include(Standalone.cmake)
endif()

if(NOT ORIGO_BUILD_VIEWER)
    set(viewerEngine "${ORIGO_SOURCE_DIR}")
endif()
if(TARGET origo-viewer OR TARGET origo::viewer OR TARGET origo-viewer-runtime)
    message(FATAL_ERROR "Duplicate Viewer target at ${CMAKE_CURRENT_SOURCE_DIR} with Origo at ${viewerEngine}")
endif()
if(NOT WIN32)
    message(FATAL_ERROR "Viewer requires Windows")
endif()
set(viewerComponents app_entry)
if(ORIGO_BUILD_VIEWER_WINDOW)
    list(APPEND viewerComponents app_imgui window_submission graph_inspector)
    if(ORIGO_BUILD_PROFILING AND ORIGO_ENABLE_PROFILING)
        list(APPEND viewerComponents profiler_panel)
    endif()
    if(ORIGO_BUILD_CAPTURE)
        list(APPEND viewerComponents graph_capture)
        if(ORIGO_BUILD_PROFILING AND ORIGO_ENABLE_PROFILING)
            list(APPEND viewerComponents profile_projection)
        endif()
    endif()
endif()
if(ORIGO_BUILD_PROFILING AND ORIGO_ENABLE_PROFILING)
    list(APPEND viewerComponents graph_profile measurement_report)
endif()
if(CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
    viewer_load_engine()
endif()
set(viewerDependencies geometry render_session shader ${viewerComponents})
foreach(dependency IN LISTS viewerDependencies)
    if(NOT TARGET origo::${dependency})
        message(FATAL_ERROR "Viewer requires origo::${dependency} from ${viewerEngine}. Check backends and the host shader compiler.")
    endif()
endforeach()
get_property(viewerProfiles TARGET origo::shader PROPERTY ORIGO_SHADER_PROFILES)
if((ORIGO_ENABLE_VULKAN AND NOT "spirv_1_6" IN_LIST viewerProfiles) OR
   (ORIGO_ENABLE_D3D12 AND NOT "sm_6_6" IN_LIST viewerProfiles))
    message(FATAL_ERROR "Viewer requires spirv_1_6 for Vulkan and sm_6_6 for D3D12 at ${viewerEngine}")
endif()
set(viewerDeploy "${viewerEngine}/cmake/DeployShader.cmake")
if(NOT EXISTS "${viewerDeploy}")
    message(FATAL_ERROR "Missing shader deployment script: ${viewerDeploy}")
endif()
include("${viewerEngine}/cmake/Json.cmake")
origo_enable_platform_process()

add_subdirectory(shared)
add_executable(origo-viewer Main.cpp)
set_property(TARGET origo-viewer PROPERTY ORIGO_VIEWER_CHECKS "${CMAKE_CURRENT_SOURCE_DIR}/tests")
add_library(origo-viewer-runtime STATIC
    DetailedExport.cpp
    DetailedExport.h
    Run.cpp
    OffscreenReceipts.cpp OffscreenReceipts.h
    OffscreenCheck.cpp
    OffscreenCheck.h
    OffscreenProfile.cpp
    OffscreenProfile.h
    OffscreenSubmission.h
    ViewerAdapters.h
    ViewerDiagnostics.cpp
    ViewerDiagnostics.h
    ViewerError.h
    ViewerWork.cpp
    ViewerWork.h
    SceneSelection.h
    SceneShaders.cpp
    SceneShaders.h
    ViewOptions.h
)
target_link_libraries(origo-viewer-runtime PRIVATE origo::viewer_shared origo::platform_process
    nlohmann_json::nlohmann_json)
set(windowSources SceneEditor.cpp SceneEditor.h WindowHost.cpp WindowHost.h WindowCameraInput.h
    WindowConditions.h WindowDiagnostics.cpp WindowDiagnostics.h
    WindowOutput.cpp WindowOutput.h WindowSchedule.h WindowTiming.h)
set(windowProfileSources DisplayMeasurement.cpp DisplayMeasurement.h ViewerMeasurement.cpp
    ViewerMeasurement.h WindowProfile.cpp WindowProfile.h WindowProfileUi.cpp)
if(ORIGO_BUILD_VIEWER_WINDOW)
    target_sources(origo-viewer-runtime PRIVATE ${windowSources})
    target_link_libraries(origo-viewer-runtime PRIVATE origo::window_submission origo::app_imgui origo::graph_inspector)
else()
    origo_exclude_sources(${windowSources})
endif()
target_compile_definitions(origo-viewer-runtime PRIVATE ORIGO_VIEWER_WINDOW=$<BOOL:${ORIGO_BUILD_VIEWER_WINDOW}>)
target_compile_definitions(origo-viewer-runtime PRIVATE ORIGO_VIEWER_BUILD_CONFIGURATION="$<CONFIG>")
if(TARGET origo::profiling AND ORIGO_ENABLE_PROFILING)
    target_sources(origo-viewer-runtime PRIVATE ViewerProfile.cpp ViewerProfile.h ProfileExport.cpp ProfileExport.h
        BenchmarkCoverage.cpp BenchmarkCoverage.h)
    target_link_libraries(origo-viewer-runtime PRIVATE origo::profiling origo::measurement_report origo::graph_profile)
    if(ORIGO_BUILD_VIEWER_WINDOW)
        target_sources(origo-viewer-runtime PRIVATE ${windowProfileSources})
        target_link_libraries(origo-viewer-runtime PRIVATE origo::profiler_panel)
    else()
        origo_exclude_sources(${windowProfileSources})
    endif()
    set(viewerProfilingDefinitions ORIGO_VIEWER_PROFILING=1)
else()
    origo_exclude_sources(ViewerProfile.cpp ViewerProfile.h ProfileExport.cpp ProfileExport.h
        BenchmarkCoverage.cpp BenchmarkCoverage.h)
    origo_exclude_sources(${windowProfileSources})
    set(viewerProfilingDefinitions ORIGO_VIEWER_PROFILING=0 ORIGO_DISABLE_PROFILING)
endif()
# Private Viewer headers and inline scopes must have the same definition in white-box tests.
if(ORIGO_BUILD_CAPTURE AND ORIGO_BUILD_VIEWER_WINDOW)
    target_sources(origo-viewer-runtime PRIVATE WindowCapture.h WindowCapture.cpp Investigation.h Investigation.cpp
        SceneEvidence.cpp SceneEvidence.h SharedSelection.cpp SharedSelection.h)
    if(ORIGO_BUILD_CAPTURE_IO)
        target_link_libraries(origo-viewer-runtime PRIVATE origo::capture_io)
    endif()
    target_link_libraries(origo-viewer-runtime PRIVATE origo::graph_capture)
    if(TARGET origo::profile_projection)
        target_link_libraries(origo-viewer-runtime PRIVATE origo::profile_projection)
    endif()
    list(APPEND viewerProfilingDefinitions ORIGO_VIEWER_CAPTURE=1)
else()
    origo_exclude_sources(WindowCapture.h WindowCapture.cpp Investigation.h Investigation.cpp
        SceneEvidence.cpp SceneEvidence.h SharedSelection.cpp SharedSelection.h)
    list(APPEND viewerProfilingDefinitions ORIGO_VIEWER_CAPTURE=0)
endif()
list(APPEND viewerProfilingDefinitions ORIGO_VIEWER_CAPTURE_IO=$<BOOL:${ORIGO_BUILD_CAPTURE_IO}>)
if(WIN32 AND ORIGO_BUILD_CAPTURE AND ORIGO_BUILD_VIEWER_WINDOW AND ORIGO_BUILD_CAPTURE_IO)
    target_sources(origo-viewer-runtime PRIVATE LiveSnapshots.cpp LiveSnapshots.h)
else()
    origo_exclude_sources(LiveSnapshots.cpp LiveSnapshots.h)
endif()
set(liveSources LiveCapture.h LiveCapture.cpp LiveWork.h LiveWork.cpp Win32LiveCapture.cpp)
if(WIN32 AND ORIGO_BUILD_CAPTURE AND ORIGO_BUILD_VIEWER_WINDOW)
    set(viewerLive "${viewerEngine}/tools/capture/live.py")
    if(NOT EXISTS "${viewerLive}")
        message(FATAL_ERROR "Missing live capture client: ${viewerLive}")
    endif()
    target_sources(origo-viewer-runtime PRIVATE ${liveSources} "${viewerLive}")
    target_link_libraries(origo-viewer-runtime PRIVATE advapi32 user32)
    list(APPEND viewerProfilingDefinitions ORIGO_VIEWER_LIVE=1)
else()
    origo_exclude_sources(${liveSources})
    list(APPEND viewerProfilingDefinitions ORIGO_VIEWER_LIVE=0)
endif()
target_compile_definitions(origo-viewer-runtime PRIVATE ${viewerProfilingDefinitions})
add_library(origo::viewer ALIAS origo-viewer-runtime)
target_sources(origo-viewer-runtime PUBLIC
    FILE_SET HEADERS BASE_DIRS include FILES include/origo/viewer/Run.h)
target_link_libraries(origo-viewer-runtime PUBLIC origo::app_entry)
target_link_libraries(origo-viewer PRIVATE origo::viewer)
origo_set_msvc_options(origo-viewer)
origo_set_msvc_options(origo-viewer-runtime)
set_property(TARGET origo-viewer-runtime PROPERTY FOLDER "Apps/Viewer")
set_property(TARGET origo-viewer PROPERTY FOLDER "Apps/Viewer")
origo_source_tree(origo-viewer-runtime .)
origo_source_tree(origo-viewer .)

# Copy from the producer. A newer module deployment can mask stale or replaced contents.
get_target_property(sceneShaders origo::render ORIGO_SHADER_GENERATED_DIRECTORY)
get_target_property(sceneDigests origo::render ORIGO_SHADER_DIGEST_DIRECTORY)
if(NOT sceneDigests)
    message(FATAL_ERROR "Viewer requires generation-time shader digests from ${viewerEngine}")
endif()
get_property(viewerScenePrograms TARGET origo::viewer_shared PROPERTY ORIGO_SCENE_PROGRAMS)
list(APPEND viewerScenePrograms ClearCompactWork AppendWork FinalizeWork)
set(viewerDetailedPrograms ClearFixedWork BuildFixedWork ClearWorkChecks ConsumeWork)
get_property(viewerMeshPrograms TARGET origo::render_session PROPERTY ORIGO_SCENE_MESH_PROGRAMS)
if(NOT viewerMeshPrograms)
    message(FATAL_ERROR "Viewer requires Mesh scene programs from ${viewerEngine}")
endif()
# The fixed replay recipes still select Direct. Keep their program inventory unchanged.
set_target_properties(origo-viewer PROPERTIES ORIGO_SCENE_PROGRAMS "${viewerScenePrograms}"
    ORIGO_DETAILED_PROGRAMS "${viewerDetailedPrograms}" ORIGO_SCENE_MESH_PROGRAMS "${viewerMeshPrograms}")
set(viewerPrograms ${viewerScenePrograms} ${viewerDetailedPrograms} ${viewerMeshPrograms})
add_executable(origo-viewer-programs tools/ViewerPrograms.cpp)
target_link_libraries(origo-viewer-programs PRIVATE origo::core origo::shader)
origo_set_msvc_options(origo-viewer-programs)
origo_source_tree(origo-viewer-programs .)
set_target_properties(origo-viewer-programs PROPERTIES FOLDER "Build Infrastructure/Shaders"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/tools/$<CONFIG>")
set(viewerManifestDir "${CMAKE_CURRENT_BINARY_DIR}/programs/$<CONFIG>")
set(viewerManifest "${viewerManifestDir}/ViewerPrograms.h")
add_custom_target(origo-viewer-shaders
    COMMAND "${CMAKE_COMMAND}" "-DTOOL=$<TARGET_FILE:origo-viewer-programs>"
        "-DSOURCE=${sceneShaders}/SceneShaders" "-DDIGEST_DIRECTORY=${sceneDigests}/SceneShaders"
        "-DDESTINATION=$<TARGET_FILE_DIR:origo-viewer>/shaders/SceneShaders"
        "-DDEPLOY=${viewerDeploy}" "-DPROGRAMS=${viewerPrograms}"
        "-DMANIFEST=${viewerManifest}" -P "${CMAKE_CURRENT_SOURCE_DIR}/ViewerPrograms.cmake"
    BYPRODUCTS "${viewerManifest}" SOURCES ViewerPrograms.cmake VERBATIM)
target_include_directories(origo-viewer-runtime PRIVATE "${viewerManifestDir}")
add_dependencies(origo-viewer-runtime origo-viewer-shaders)
set_property(TARGET origo-viewer-shaders PROPERTY FOLDER "Build Infrastructure/Shaders")
add_dependencies(origo-viewer-shaders origo::render)
add_dependencies(origo-viewer origo-viewer-shaders)
if(ORIGO_ENABLE_D3D12)
    origo_deploy_agility_sdk(origo-viewer)
endif()

if(ORIGO_BUILD_VIEWER_WINDOW)
    # Hub and Viewer share one deployment per configuration.
    get_target_property(imguiShaders origo::imgui_renderer ORIGO_SHADER_GENERATED_DIRECTORY)
    get_target_property(imguiProgram origo::imgui_renderer ORIGO_IMGUI_PROGRAM)
    get_target_property(imguiDigests origo::imgui_renderer ORIGO_SHADER_DIGEST_DIRECTORY)
    cmake_path(REMOVE_EXTENSION imguiProgram LAST_ONLY OUTPUT_VARIABLE imguiName)
    add_custom_target(origo-imgui-runtime-shader
        COMMAND "${CMAKE_COMMAND}"
            "-DINPUT=${imguiShaders}/${imguiProgram}" "-DDIGEST=${imguiDigests}/${imguiName}.sha256"
            "-DOUTPUT=$<TARGET_FILE_DIR:origo-viewer>/shaders/${imguiProgram}"
            -P "${viewerDeploy}"
        VERBATIM)
    set_property(TARGET origo-imgui-runtime-shader PROPERTY FOLDER "Build Infrastructure/Shaders")
    add_dependencies(origo-imgui-runtime-shader origo::imgui_renderer)
    add_dependencies(origo-viewer-shaders origo-imgui-runtime-shader)
endif()

if(NOT ORIGO_BUILD_VIEWER)
    set(runtime "$<TARGET_FILE_DIR:origo-viewer>")
    # cmake --install does not rebuild. Recheck the launch files and repair any
    # same-timestamp replacements at the destination before installing the host.
    function(viewer_install_programs directory digests)
        set(programs "${ARGN}")
        set(code [=[
            set(SOURCE "@runtime@/shaders/@directory@")
            set(DESTINATION "${CMAKE_INSTALL_PREFIX}/shaders/@directory@")
            set(DIGEST_DIRECTORY "@digests@/@directory@")
            set(PROGRAMS "@programs@")
            set(DEPLOY "@viewerDeploy@")
            set(INSTALL_PROGRAMS ON)
            include("@CMAKE_CURRENT_SOURCE_DIR@/ViewerPrograms.cmake")
        ]=])
        string(CONFIGURE "${code}" code @ONLY)
        install(CODE "${code}")
    endfunction()
    viewer_install_programs(SceneShaders "${sceneDigests}" ${viewerPrograms})
    if(ORIGO_BUILD_VIEWER_WINDOW)
        cmake_path(GET imguiName PARENT_PATH directory)
        cmake_path(GET imguiName FILENAME program)
        viewer_install_programs("${directory}" "${imguiDigests}" "${program}")
    endif()
    install(TARGETS origo-viewer RUNTIME DESTINATION .)
    if(ORIGO_ENABLE_D3D12)
        install(FILES "${runtime}/D3D12/D3D12Core.dll" DESTINATION D3D12)
        if(ORIGO_DEPLOY_D3D12_DEBUG_LAYER)
            install(FILES "${runtime}/D3D12/d3d12SDKLayers.dll" DESTINATION D3D12)
        endif()
    endif()
endif()

if(PROJECT_IS_TOP_LEVEL AND BUILD_TESTING AND NOT CMAKE_CROSSCOMPILING)
    find_package(Python3 3.8 REQUIRED COMPONENTS Interpreter)
    add_test(NAME origo-viewer-command-output COMMAND "${Python3_EXECUTABLE}" -B -I -S
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_command_output.py" "$<TARGET_FILE:origo-viewer>")
    set_tests_properties(origo-viewer-command-output PROPERTIES LABELS "core;viewer" TIMEOUT 40)

    add_executable(origo-viewer-scene-tests tests/SceneSelectionTests.cpp
        tests/check_scene_programs.py tests/check_program_integrity.py)
    target_link_libraries(origo-viewer-scene-tests PRIVATE origo::viewer origo::viewer_shared
        origo::shader nlohmann_json::nlohmann_json)
    origo_set_msvc_options(origo-viewer-scene-tests)
    origo_source_tree(origo-viewer-scene-tests .)
    set_property(TARGET origo-viewer-scene-tests PROPERTY FOLDER "Tests/Viewer")
    add_test(NAME origo-viewer-scene-selection COMMAND "${Python3_EXECUTABLE}" -B -I -S
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_scene_programs.py"
        "$<TARGET_FILE:origo-viewer-scene-tests>" "$<TARGET_FILE_DIR:origo-viewer>/shaders/SceneShaders")
    add_test(NAME origo-viewer-program-integrity COMMAND "${Python3_EXECUTABLE}" -B -I -S
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_program_integrity.py" "${CMAKE_COMMAND}"
        "${viewerDeploy}" "$<TARGET_FILE:origo-viewer-programs>"
        "${sceneShaders}/SceneShaders" "${sceneDigests}/SceneShaders")
    set_tests_properties(origo-viewer-scene-selection origo-viewer-program-integrity
        PROPERTIES LABELS "core;viewer" TIMEOUT 60)

    add_executable(origo-viewer-shared-tests tests/SharedViewerTests.cpp)
    target_link_libraries(origo-viewer-shared-tests PRIVATE origo::viewer_shared)
    origo_set_msvc_options(origo-viewer-shared-tests)
    origo_source_tree(origo-viewer-shared-tests .)
    set_property(TARGET origo-viewer-shared-tests PROPERTY FOLDER "Tests/Viewer")
    add_test(NAME origo-viewer-shared COMMAND origo-viewer-shared-tests)
    set_tests_properties(origo-viewer-shared PROPERTIES LABELS "core;viewer" TIMEOUT 15)
else()
    origo_exclude_sources(tests/SharedViewerTests.cpp tests/SceneSelectionTests.cpp)
endif()

# Only the engine test suite owns the RHI fixtures and Render test programs.
if(ORIGO_BUILD_VIEWER AND PROJECT_IS_TOP_LEVEL AND BUILD_TESTING AND NOT CMAKE_CROSSCOMPILING)
    set(viewerPython "${CMAKE_COMMAND}" -E env "PYTHONPATH=${viewerEngine}" "${Python3_EXECUTABLE}" -B)
    add_executable(origo-viewer-output-tests tests/OffscreenSubmissionTests.cpp
        tests/CheckOutputTimeout.cmake tests/check_command_output.py)
    target_link_libraries(origo-viewer-output-tests PRIVATE origo::viewer_shared origo::rendergraph
        origo::viewer origo::render_session origo_rhi_test_support origo_rhi_result_test_support
        origo_render_cancellation_test_support
        nlohmann_json::nlohmann_json)
    target_compile_definitions(origo-viewer-output-tests PRIVATE ${viewerProfilingDefinitions})
    if("spirv_1_6" IN_LIST viewerProfiles)
        add_dependencies(origo-viewer-output-tests origo-viewer-shaders)
        add_test(NAME origo-viewer-offscreen-retry COMMAND origo-viewer-output-tests --retry
            "$<TARGET_FILE_DIR:origo-viewer>/shaders/SceneShaders")
        set_tests_properties(origo-viewer-offscreen-retry PROPERTIES LABELS "core;viewer" TIMEOUT 30)
    endif()
    origo_set_msvc_options(origo-viewer-output-tests)
    set_property(TARGET origo-viewer-output-tests PROPERTY FOLDER "Tests/Viewer")
    origo_source_tree(origo-viewer-output-tests .)
    add_test(NAME origo-viewer-offscreen-settlement COMMAND origo-viewer-output-tests)
    set_tests_properties(origo-viewer-offscreen-settlement PROPERTIES LABELS "core;viewer" TIMEOUT 15)
    add_test(NAME origo-viewer-offscreen-cancel-timeout COMMAND "${CMAKE_COMMAND}"
        "-DviewerTest=$<TARGET_FILE:origo-viewer-output-tests>"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/CheckOutputTimeout.cmake")
    set_tests_properties(origo-viewer-offscreen-cancel-timeout PROPERTIES LABELS "extended;viewer" TIMEOUT 25)

    add_executable(origo-viewer-profile-tests tests/ProfileScenarios.cpp tests/run_cpu_profile.py)
    target_link_libraries(origo-viewer-profile-tests PRIVATE origo::viewer_shared origo::viewer origo::render_session
        nlohmann_json::nlohmann_json)
    target_compile_definitions(origo-viewer-profile-tests PRIVATE ${viewerProfilingDefinitions})
    if(TARGET origo::profiling AND ORIGO_ENABLE_PROFILING)
        target_link_libraries(origo-viewer-profile-tests PRIVATE origo::profiling)
    endif()
    if(ORIGO_ENABLE_D3D12)
        origo_deploy_agility_sdk(origo-viewer-profile-tests)
    endif()
    origo_set_msvc_options(origo-viewer-profile-tests)
    set_property(TARGET origo-viewer-profile-tests PROPERTY FOLDER "Tests/Viewer")
    origo_source_tree(origo-viewer-profile-tests .)

    add_executable(origo-viewer-work-tests tests/CourtyardWorkTests.cpp
        tests/BindingInputs.cpp tests/BindingInputs.h tests/run_binding_inputs.py)
    target_compile_definitions(origo-viewer-work-tests PRIVATE ${viewerProfilingDefinitions})
    target_link_libraries(origo-viewer-work-tests PRIVATE origo::viewer_shared origo::viewer
        origo_render_work_test_support origo_rhi_result_test_support nlohmann_json::nlohmann_json)
    if(ORIGO_BUILD_CAPTURE AND ORIGO_BUILD_VIEWER_WINDOW AND ORIGO_BUILD_CAPTURE_IO)
        target_compile_definitions(origo-viewer-work-tests PRIVATE ORIGO_TEST_SNAPSHOT_IO=1)
        target_link_libraries(origo-viewer-work-tests PRIVATE origo::graph_capture origo::capture_io)
        if(TARGET origo::profile_projection)
            target_link_libraries(origo-viewer-work-tests PRIVATE origo::profile_projection)
        endif()
    endif()
    origo_set_msvc_options(origo-viewer-work-tests)
    set_property(TARGET origo-viewer-work-tests PROPERTY FOLDER "Tests/Viewer")
    add_dependencies(origo-viewer-work-tests origo-viewer-shaders)
    if(ORIGO_ENABLE_D3D12)
        origo_deploy_agility_sdk(origo-viewer-work-tests)
    endif()
    origo_source_tree(origo-viewer-work-tests .)
    get_target_property(testShaders render-scene-shaders ORIGO_SHADER_DEPLOY_DIRECTORY)
    get_target_property(shaderc origo_render ORIGO_SHADERC_COMMAND)

    if(TARGET origo::profiling AND ORIGO_ENABLE_PROFILING)
        add_executable(origo-measurement-reports tests/MeasurementReports.cpp tests/check_measurement_reports.py
            "${viewerEngine}/src/devtools/capture/tests/viewer-window-fifo-v3.json")
        target_link_libraries(origo-measurement-reports PRIVATE origo::measurement_report origo::core)
        origo_set_msvc_options(origo-measurement-reports)
        set_property(TARGET origo-measurement-reports PROPERTY FOLDER "Tests/Viewer")
        origo_source_tree(origo-measurement-reports .)
        add_test(NAME origo-viewer-measurement-reports COMMAND ${viewerPython}
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_measurement_reports.py" "$<TARGET_FILE:origo-measurement-reports>")
        set_tests_properties(origo-viewer-measurement-reports PROPERTIES LABELS "core;viewer")
        add_custom_target(origo-viewer-measurement-tests
            COMMAND "${CMAKE_CTEST_COMMAND}" -C "$<CONFIG>" --output-on-failure --no-tests=error
                -R "^origo-viewer-measurement-"
            DEPENDS origo-viewer origo-measurement-reports
            SOURCES tests/run_measurement.py tests/run_display_comparison.py tests/run_profile_qualification.py
            VERBATIM)
        set_property(TARGET origo-viewer-measurement-tests PROPERTY FOLDER "Tests/Viewer")
        origo_source_tree(origo-viewer-measurement-tests .)
    else()
        origo_exclude_sources(tests/MeasurementReports.cpp)
    endif()
    function(origo_viewer_capture_test backend name)
        set(testName "origo-viewer-${name}-${backend}")
        add_test(NAME ${testName} COMMAND ${viewerPython}
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_courtyard_capture.py"
            --viewer "$<TARGET_FILE:origo-viewer>" --backend "${backend}" --offscreen-only ${ARGN})
        set_tests_properties(${testName} PROPERTIES LABELS "core;gpu;viewer"
            SKIP_RETURN_CODE 77 TIMEOUT 60)
    endfunction()

    foreach(backend IN ITEMS Vulkan D3D12)
        string(TOUPPER "${backend}" backendUpper)
        if(ORIGO_ENABLE_${backendUpper})
            string(TOLOWER "${backend}" backendName)
            set(workTest "origo-viewer-courtyard-work-${backendName}")
            add_test(NAME ${workTest} COMMAND "${CMAKE_COMMAND}" -E env
                "$<SHELL_PATH:$<TARGET_FILE:origo-viewer-work-tests>>" "${backendName}"
                "$<TARGET_FILE_DIR:origo-viewer>/shaders/SceneShaders" "${testShaders}/SceneTestShaders")
            set(bindingTest "origo-viewer-binding-inputs-${backendName}")
            add_test(NAME ${bindingTest} COMMAND ${viewerPython}
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_binding_inputs.py"
                "$<TARGET_FILE:origo-viewer-work-tests>" "${backendName}"
                "$<TARGET_FILE_DIR:origo-viewer>/shaders/SceneShaders")
            set_tests_properties(${workTest} ${bindingTest} PROPERTIES LABELS "extended;gpu;viewer" TIMEOUT 45)
            if(backendName STREQUAL "vulkan")
                set_tests_properties(${workTest} ${bindingTest} PROPERTIES
                    ENVIRONMENT "VK_LOADER_LAYERS_ENABLE=VK_LAYER_KHRONOS_validation;VK_KHRONOS_VALIDATION_VALIDATE_SYNC=true;VK_KHRONOS_VALIDATION_REPORT_FLAGS=info,warn,perf,error;VK_KHRONOS_VALIDATION_DEBUG_ACTION=VK_DBG_LAYER_ACTION_LOG_MSG"
                    FAIL_REGULAR_EXPRESSION "VUID-|SYNC-HAZARD|Validation (Error|Warning)")
            elseif(ORIGO_DEPLOY_D3D12_DEBUG_LAYER)
                set_tests_properties(${workTest} ${bindingTest} PROPERTIES ENVIRONMENT "ORIGO_D3D12_DEBUG_LAYER=1"
                    FAIL_REGULAR_EXPRESSION "ORIGO_D3D12_VALIDATION .* failed:")
            endif()
            if(TARGET origo-viewer-measurement-tests)
                set(testName "origo-viewer-measurement-${backendName}")
                add_test(NAME ${testName} COMMAND ${viewerPython}
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_measurement.py"
                    --viewer "$<TARGET_FILE:origo-viewer>" --backend "${backendName}" --limits)
                set_tests_properties(${testName} PROPERTIES LABELS "extended;gpu;viewer"
                    SKIP_RETURN_CODE 77 TIMEOUT 180)
            endif()
            set(profileTest "origo-viewer-cpu-profile-${backendName}")
            set(profileArgs)
            if(NOT (TARGET origo::profiling AND ORIGO_ENABLE_PROFILING))
                list(APPEND profileArgs --removed)
            endif()
            add_test(NAME ${profileTest} COMMAND ${viewerPython}
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_cpu_profile.py"
                --viewer "$<TARGET_FILE:origo-viewer>" --backend "${backendName}"
                --scenarios "$<TARGET_FILE:origo-viewer-profile-tests>" ${profileArgs})
            set_tests_properties(${profileTest} PROPERTIES LABELS "core;gpu;viewer"
                SKIP_RETURN_CODE 77 TIMEOUT 100)

            set(testName "origo-viewer-offscreen-${backendName}")
            add_test(NAME ${testName} COMMAND ${viewerPython}
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_offscreen_check.py"
                --viewer "$<TARGET_FILE:origo-viewer>" --backend "${backendName}")
            set_tests_properties(${testName} PROPERTIES LABELS "core;gpu;viewer" SKIP_RETURN_CODE 77 TIMEOUT 50)
            set(worldTestName "origo-viewer-world-${backendName}")
            add_test(NAME ${worldTestName} COMMAND ${viewerPython}
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_offscreen_check.py"
                --viewer "$<TARGET_FILE:origo-viewer>" --backend "${backendName}" --world)
            set_tests_properties(${worldTestName} PROPERTIES LABELS "core;gpu;viewer"
                SKIP_RETURN_CODE 77 TIMEOUT 50)
            # Compare cameras and the edit for direct rendering and full consumption.
            # Capacity and delivery checks only need one pose and its unchanged repeat.
            origo_viewer_capture_test(${backendName} courtyard-capture)
            origo_viewer_capture_test(${backendName} statistics --geometry-work 0 --check-shot overview)
            origo_viewer_capture_test(${backendName} detailed-auto --geometry-work detailed:auto)
            origo_viewer_capture_test(${backendName} detailed-8 --geometry-work detailed:8 --check-shot reverse)
            origo_viewer_capture_test(${backendName} detailed-0 --geometry-work detailed:0 --check-shot overview)
            origo_viewer_capture_test(${backendName} detailed-deferred --geometry-work detailed:auto
                --work-budget 3248 --work-poll-interval 2 --check-shot reverse-edited)
            set(invalidWorkTest "origo-viewer-invalid-courtyard-work-${backendName}")
            add_test(NAME ${invalidWorkTest} COMMAND ${viewerPython}
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_invalid_courtyard_work.py"
                --viewer "$<TARGET_FILE:origo-viewer>" --backend "${backendName}"
                --shaderc "${shaderc}")
            set_tests_properties(${invalidWorkTest} PROPERTIES LABELS "extended;gpu;viewer"
                SKIP_RETURN_CODE 77 TIMEOUT 90)
        endif()
    endforeach()
else()
    origo_exclude_sources(tests/CourtyardWorkTests.cpp tests/ProfileScenarios.cpp tests/MeasurementReports.cpp
        tests/BindingInputs.cpp tests/BindingInputs.h tests/run_binding_inputs.py
        tests/OffscreenSubmissionTests.cpp)
endif()

set(viewerWindowTests tests/WindowOutputTests.cpp tests/GraphCommandTests.cpp
    tests/GraphCommandTests.h tests/check_graph_commands.py
    tests/scene_consumption.py tests/test_scene_consumption.py tests/courtyard_dynamics.py)
if(ORIGO_BUILD_VIEWER AND ORIGO_BUILD_VIEWER_WINDOW AND PROJECT_IS_TOP_LEVEL AND BUILD_TESTING
    AND TARGET origo_rhi_test_support
    AND "spirv_1_6" IN_LIST viewerProfiles AND NOT CMAKE_CROSSCOMPILING)
    add_executable(origo-viewer-window-tests ${viewerWindowTests})
    if(ORIGO_BUILD_CAPTURE AND ORIGO_BUILD_VIEWER_WINDOW)
        target_sources(origo-viewer-window-tests PRIVATE tests/check_investigation.py)
        target_link_libraries(origo-viewer-window-tests PRIVATE origo::graph_capture)
        if(ORIGO_BUILD_CAPTURE_IO)
            target_link_libraries(origo-viewer-window-tests PRIVATE origo::capture_io)
            target_compile_definitions(origo-viewer-window-tests PRIVATE ORIGO_TEST_SNAPSHOT_IO=1)
        endif()
        if(TARGET origo::profile_projection)
            target_link_libraries(origo-viewer-window-tests PRIVATE origo::profile_projection)
        endif()
    endif()
    target_compile_definitions(origo-viewer-window-tests PRIVATE ${viewerProfilingDefinitions})
    target_link_libraries(origo-viewer-window-tests PRIVATE origo::viewer_shared origo::viewer origo::render_session
        origo::window_submission origo::app_imgui origo_rhi_test_support nlohmann_json::nlohmann_json)
    if(TARGET origo::profiling AND ORIGO_ENABLE_PROFILING)
        target_sources(origo-viewer-window-tests PRIVATE tests/run_frame_pacing.py tests/test_frame_pacing.py
            tests/capture_pairs.py tests/check_measurement_lock.py tests/run_capture_costs.py)
        target_link_libraries(origo-viewer-window-tests PRIVATE origo::profile_inspection origo::graph_profile)
        add_test(NAME origo-viewer-frame-pacing-logs COMMAND "${Python3_EXECUTABLE}" -B -E -S
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_frame_pacing.py")
        set_tests_properties(origo-viewer-frame-pacing-logs PROPERTIES LABELS "core;viewer")
    endif()
    origo_set_msvc_options(origo-viewer-window-tests)
    set_property(TARGET origo-viewer-window-tests PROPERTY FOLDER "Tests/Viewer")
    origo_source_tree(origo-viewer-window-tests .)
    add_dependencies(origo-viewer-window-tests origo-viewer-shaders)
    add_test(NAME origo-viewer-window-settlement COMMAND origo-viewer-window-tests
        "$<TARGET_FILE_DIR:origo-viewer>/shaders/SceneShaders")
    add_test(NAME origo-viewer-graph-commands COMMAND ${viewerPython}
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_graph_commands.py" "$<TARGET_FILE:origo-viewer-window-tests>")
    add_test(NAME origo-viewer-scene-consumption COMMAND ${viewerPython}
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_scene_consumption.py"
        "$<TARGET_FILE:origo-viewer-window-tests>" "$<TARGET_FILE_DIR:origo-viewer>/shaders/SceneShaders")
    add_test(NAME origo-viewer-instance-identity COMMAND origo-viewer-window-tests --instance-identity)
    add_test(NAME origo-viewer-courtyard-assembly COMMAND origo-viewer-window-tests --courtyard-assembly)
    add_test(NAME origo-viewer-courtyard-animation COMMAND origo-viewer-window-tests --courtyard-animation)
    set_tests_properties(origo-viewer-window-settlement origo-viewer-graph-commands origo-viewer-instance-identity
        origo-viewer-courtyard-assembly origo-viewer-courtyard-animation origo-viewer-scene-consumption
        PROPERTIES LABELS "core;viewer" TIMEOUT 15)
else()
    origo_exclude_sources(${viewerWindowTests})
endif()

if(ORIGO_BUILD_VIEWER AND ORIGO_BUILD_VIEWER_WINDOW AND TARGET origo_profiler_panel
    AND PROJECT_IS_TOP_LEVEL AND BUILD_TESTING AND NOT CMAKE_CROSSCOMPILING)
    add_executable(origo-measurement-review tests/ReviewMeasurement.cpp tests/run_report_review.py)
    target_link_libraries(origo-measurement-review PRIVATE origo::profiler_panel origo::core
        origo_imgui nlohmann_json::nlohmann_json)
    origo_set_msvc_options(origo-measurement-review)
    set_property(TARGET origo-measurement-review PROPERTY FOLDER "Tests/Viewer")
    origo_source_tree(origo-measurement-review .)
else()
    origo_exclude_sources(tests/ReviewMeasurement.cpp)
endif()

if(WIN32 AND ORIGO_BUILD_VIEWER_WINDOW AND ORIGO_BUILD_CAPTURE AND PROJECT_IS_TOP_LEVEL
    AND BUILD_TESTING AND NOT CMAKE_CROSSCOMPILING)
    add_executable(origo-viewer-live-tests tests/LiveCaptureTests.cpp tests/check_live.py
        tests/check_live_window.py tests/check_handoff.py tests/check_capture_handoff.py)
    target_compile_definitions(origo-viewer-live-tests PRIVATE ${viewerProfilingDefinitions})
    target_link_libraries(origo-viewer-live-tests PRIVATE origo::viewer origo::graph_capture
        origo::render_session nlohmann_json::nlohmann_json)
    if(TARGET origo::profile_projection)
        target_link_libraries(origo-viewer-live-tests PRIVATE origo::profile_projection)
    endif()
    origo_set_msvc_options(origo-viewer-live-tests)
    set_property(TARGET origo-viewer-live-tests PROPERTY FOLDER "Tests/Viewer")
    origo_source_tree(origo-viewer-live-tests .)
    add_test(NAME origo-viewer-live-evidence COMMAND origo-viewer-live-tests)
    add_test(NAME origo-viewer-live-pipe COMMAND "${Python3_EXECUTABLE}" -B -I -S
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_live.py" "$<TARGET_FILE:origo-viewer-live-tests>"
        "${viewerLive}")
    set_tests_properties(origo-viewer-live-evidence PROPERTIES LABELS "core;viewer;capture" TIMEOUT 15)
    if(ORIGO_BUILD_CAPTURE_IO AND NOT CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
        add_test(NAME origo-viewer-capture-handoff COMMAND "${Python3_EXECUTABLE}" -B -E -S
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_capture_handoff.py" test
            "$<TARGET_FILE:origo-snapshot-tests>" "$<TARGET_FILE:origo-capture>"
            "${PROJECT_BINARY_DIR}/capture-reader.pyz" "${PROJECT_BINARY_DIR}/capture-mcp.pyz")
        set_tests_properties(origo-viewer-capture-handoff PROPERTIES LABELS "core;viewer;capture" TIMEOUT 45)
    endif()
    set_tests_properties(origo-viewer-live-pipe PROPERTIES LABELS "extended;viewer;capture" TIMEOUT 45)
else()
    origo_exclude_sources(tests/LiveCaptureTests.cpp)
endif()

if(ORIGO_BUILD_VIEWER_WINDOW AND PROJECT_IS_TOP_LEVEL AND BUILD_TESTING AND NOT CMAKE_CROSSCOMPILING)
    add_test(NAME origo-viewer-window-runners COMMAND "${Python3_EXECUTABLE}" -B -I -S
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_window_runners.py" "${viewerEngine}/tools")
    set_tests_properties(origo-viewer-window-runners PROPERTIES LABELS "core;viewer;tools" TIMEOUT 60)
    add_executable(origo-viewer-entry-tests tests/RunTests.cpp tests/check_window_runners.py tests/viewer_tools.py)
    target_link_libraries(origo-viewer-entry-tests PRIVATE origo::viewer)
    if(ORIGO_ENABLE_D3D12)
        origo_deploy_agility_sdk(origo-viewer-entry-tests)
    endif()
    origo_set_msvc_options(origo-viewer-entry-tests)
    set_property(TARGET origo-viewer-entry-tests PROPERTY FOLDER "Tests/Viewer")
    origo_source_tree(origo-viewer-entry-tests .)
    add_test(NAME origo-viewer-entry COMMAND origo-viewer-entry-tests)
    set_tests_properties(origo-viewer-entry PROPERTIES LABELS "core;viewer" TIMEOUT 15)

    add_executable(origo-viewer-window-arguments-tests tests/WindowArgumentsTests.cpp)
    target_compile_definitions(origo-viewer-window-arguments-tests PRIVATE ${viewerProfilingDefinitions})
    target_link_libraries(origo-viewer-window-arguments-tests PRIVATE origo::viewer)
    if(ORIGO_ENABLE_D3D12)
        origo_deploy_agility_sdk(origo-viewer-window-arguments-tests)
    endif()
    origo_set_msvc_options(origo-viewer-window-arguments-tests)
    set_property(TARGET origo-viewer-window-arguments-tests PROPERTY FOLDER "Tests/Viewer")
    origo_source_tree(origo-viewer-window-arguments-tests .)
    add_test(NAME origo-viewer-window-arguments COMMAND origo-viewer-window-arguments-tests)
    set_tests_properties(origo-viewer-window-arguments PROPERTIES LABELS "core;viewer" TIMEOUT 15)
else()
    origo_exclude_sources(tests/WindowArgumentsTests.cpp tests/RunTests.cpp)
endif()

if(ORIGO_BUILD_VIEWER_WINDOW AND WIN32 AND PROJECT_IS_TOP_LEVEL AND BUILD_TESTING AND NOT CMAKE_CROSSCOMPILING)
    add_executable(origo-viewer-window-input-tests)
    target_sources(origo-viewer-window-input-tests PRIVATE tests/win32/WindowInputTests.cpp)
    target_link_libraries(origo-viewer-window-input-tests PRIVATE
        origo::app_imgui user32)
    origo_set_msvc_options(origo-viewer-window-input-tests)
    set_property(TARGET origo-viewer-window-input-tests PROPERTY FOLDER "Tests/Viewer")
    origo_source_tree(origo-viewer-window-input-tests .)
    add_test(NAME origo-viewer-window-wheel-input COMMAND origo-viewer-window-input-tests)
    set_tests_properties(origo-viewer-window-wheel-input PROPERTIES LABELS "core;viewer" TIMEOUT 15)
else()
    origo_exclude_sources(tests/win32/WindowInputTests.cpp)
endif()
