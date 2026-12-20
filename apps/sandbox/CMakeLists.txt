include("${PROJECT_SOURCE_DIR}/cmake/Json.cmake")
origo_enable_platform_process()

add_executable(origo-sandbox Main.cpp)
add_library(origo-sandbox-runtime STATIC
    AdapterDiagnostics.cpp
    AdapterDiagnostics.h
    Run.cpp
    ClearCapture.cpp
    ClearCapture.h
    CommandLine.cpp
    CommandLine.h
    ExitCode.h
    WindowHost.h
)
target_compile_definitions(origo-sandbox-runtime PRIVATE ORIGO_BUILD_CONFIGURATION="$<CONFIG>")
add_library(origo::sandbox ALIAS origo-sandbox-runtime)
target_sources(origo-sandbox-runtime PUBLIC
    FILE_SET HEADERS BASE_DIRS include FILES include/origo/sandbox/Run.h)
target_link_libraries(origo-sandbox-runtime PUBLIC origo::app_entry)
target_link_libraries(origo-sandbox PRIVATE origo::sandbox)
origo_set_msvc_options(origo-sandbox)
origo_set_msvc_options(origo-sandbox-runtime)
set_property(TARGET origo-sandbox-runtime PROPERTY FOLDER "Apps/Sandbox")
target_link_libraries(origo-sandbox-runtime PRIVATE origo::core origo::rhi nlohmann_json::nlohmann_json)
if(TARGET origo_rendergraph AND TARGET origo-toolchain-sample-shaders)
    target_link_libraries(origo-sandbox-runtime PRIVATE origo::rendergraph)
    target_compile_definitions(origo-sandbox-runtime PRIVATE ORIGO_SANDBOX_HAS_RENDERGRAPH=1)
else()
    target_compile_definitions(origo-sandbox-runtime PRIVATE ORIGO_SANDBOX_HAS_RENDERGRAPH=0)
endif()
add_library(origo-sandbox-cases STATIC DrawTriangle.cpp DrawTriangle.h SandboxShader.cpp SandboxShader.h)
if(TARGET origo_rendergraph AND TARGET origo-toolchain-sample-shaders)
    target_sources(origo-sandbox-cases PRIVATE
        OffscreenBatch.cpp OffscreenBatch.h OffscreenBatchCancellation.cpp)
    target_link_libraries(origo-sandbox-cases PRIVATE origo::rendergraph)
else()
    origo_exclude_sources(OffscreenBatch.cpp OffscreenBatch.h OffscreenBatchCancellation.cpp)
endif()
if(WIN32)
    target_sources(origo-sandbox-cases PRIVATE WindowImageSettlement.cpp WindowImageSettlement.h)
endif()
origo_set_msvc_options(origo-sandbox-cases)
target_link_libraries(origo-sandbox-cases PUBLIC origo::rhi PRIVATE origo::platform_process)
target_link_libraries(origo-sandbox-runtime PRIVATE origo-sandbox-cases)
set_property(TARGET origo-sandbox-cases PROPERTY FOLDER "Apps/Sandbox")
set(triangleProfiles "")
if(TARGET origo-toolchain-sample-shaders)
    get_property(triangleProfiles TARGET origo_shader PROPERTY ORIGO_SHADER_PROFILES)
    get_target_property(sampleShaders origo-toolchain-sample-shaders ORIGO_SHADER_DEPLOY_DIRECTORY)
    add_custom_target(origo-sandbox-triangle-deploy
        COMMAND "${CMAKE_COMMAND}"
            "-DINPUT=${sampleShaders}/ToolchainSample/DrawTriangle.orsc"
            "-DOUTPUT=$<TARGET_FILE_DIR:origo-sandbox>/shaders/ToolchainSample/DrawTriangle.orsc"
            -P "${PROJECT_SOURCE_DIR}/cmake/DeployShader.cmake"
        VERBATIM)
    set_property(TARGET origo-sandbox-triangle-deploy PROPERTY FOLDER "Build Infrastructure/Shaders")
    add_dependencies(origo-sandbox-triangle-deploy origo-toolchain-sample-shaders)
    add_dependencies(origo-sandbox origo-sandbox-triangle-deploy)
    target_compile_definitions(origo-sandbox-cases PUBLIC ORIGO_SANDBOX_HAS_TRIANGLE=1)
    target_link_libraries(origo-sandbox-cases PUBLIC origo::shader PRIVATE origo-toolchain-sample-shaders)
else()
    target_compile_definitions(origo-sandbox-cases PUBLIC ORIGO_SANDBOX_HAS_TRIANGLE=0)
endif()
target_compile_definitions(origo-sandbox-runtime PRIVATE
    "ORIGO_SANDBOX_HAS_TRIANGLE_SPIRV=$<IN_LIST:spirv_1_6,${triangleProfiles}>"
    "ORIGO_SANDBOX_HAS_TRIANGLE_DXIL=$<IN_LIST:sm_6_6,${triangleProfiles}>"
)
origo_source_tree(origo-sandbox-cases .)
if(ORIGO_BUILD_SANDBOX_OVERLAY)
    set_property(TARGET origo-sandbox PROPERTY VS_DEBUGGER_COMMAND_ARGUMENTS "--graph-overlay")
    add_library(origo-sandbox-overlay STATIC)
    target_sources(origo-sandbox-overlay PRIVATE
        SandboxMenu.cpp SandboxMenu.h GraphOverlay.cpp GraphOverlay.h GraphOverlayImpl.h
        shaders/GraphCompositeAbi.h)
    origo_set_msvc_options(origo-sandbox-overlay)
    target_link_libraries(origo-sandbox-overlay PUBLIC
        origo::imgui_renderer origo::graph_inspector origo-sandbox-cases origo::app_input)
    if(TARGET origo_profiler_panel)
        target_sources(origo-sandbox-overlay PRIVATE SandboxProfile.cpp SandboxProfile.h
            SandboxMeasurement.cpp SandboxMeasurement.h ProfileDiagnostics.h)
        target_link_libraries(origo-sandbox-overlay PRIVATE origo::app_entry origo::profiler_panel
            origo::graph_profile origo::measurement_report)
        target_compile_definitions(origo-sandbox-overlay PUBLIC ORIGO_SANDBOX_PROFILING=1
            PRIVATE ORIGO_BUILD_CONFIGURATION="$<CONFIG>")
    else()
        target_compile_definitions(origo-sandbox-overlay PUBLIC ORIGO_SANDBOX_PROFILING=0)
    endif()
    target_link_libraries(origo-sandbox-runtime PRIVATE origo-sandbox-overlay)
    origo_add_shaders(origo-sandbox-overlay MANIFEST shaders/programs.json
        DEPLOY_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/overlay/$<CONFIG>")
    get_target_property(overlayShaders origo-sandbox-overlay ORIGO_SHADER_DEPLOY_DIRECTORY)
    origo_source_tree(origo-sandbox-overlay .)
    add_custom_target(origo-sandbox-overlay-runtime
        COMMAND "${CMAKE_COMMAND}"
            "-DINPUT=${overlayShaders}/SandboxOverlay/Composite.orsc"
            "-DOUTPUT=$<TARGET_FILE_DIR:origo-sandbox>/shaders/SandboxOverlay/Composite.orsc"
            -P "${PROJECT_SOURCE_DIR}/cmake/DeployShader.cmake"
        VERBATIM)
    add_dependencies(origo-sandbox-overlay-runtime origo-sandbox-overlay-deploy)
    add_dependencies(origo-sandbox origo-sandbox-overlay-runtime)
    set_property(TARGET origo-sandbox-overlay PROPERTY FOLDER "Apps/Sandbox")
    set_property(TARGET origo-sandbox-overlay-runtime PROPERTY FOLDER "Build Infrastructure/Shaders")
else()
    origo_exclude_sources(SandboxMenu.cpp SandboxMenu.h GraphOverlay.cpp GraphOverlay.h
        GraphOverlayImpl.h shaders/GraphCompositeAbi.h)
endif()
if(NOT (ORIGO_BUILD_SANDBOX_OVERLAY AND TARGET origo_profiler_panel))
    origo_exclude_sources(SandboxProfile.cpp SandboxProfile.h SandboxMeasurement.cpp
        SandboxMeasurement.h ProfileDiagnostics.h)
endif()
target_compile_definitions(origo-sandbox-runtime PRIVATE
    ORIGO_SANDBOX_HAS_OVERLAY=$<BOOL:${ORIGO_BUILD_SANDBOX_OVERLAY}>)
if(WIN32)
    target_sources(origo-sandbox-runtime PRIVATE
        ManualWindowFrame.cpp ManualWindowFrame.h WindowHost.cpp)
    target_link_libraries(origo-sandbox-runtime PRIVATE origo::platform)
endif()
if(ORIGO_ENABLE_D3D12)
    origo_deploy_agility_sdk(origo-sandbox)
endif()
origo_source_tree(origo-sandbox-runtime .)
origo_source_tree(origo-sandbox .)

if(WIN32 AND PROJECT_IS_TOP_LEVEL AND BUILD_TESTING AND NOT CMAKE_CROSSCOMPILING)
    add_executable(origo-sandbox-window-tests)
    target_sources(origo-sandbox-window-tests PRIVATE
        tests/WindowSettlementTests.cpp ManualWindowFrame.cpp ManualWindowFrame.h
        ClearCapture.cpp ClearCapture.h CommandLine.cpp CommandLine.h)
    target_include_directories(origo-sandbox-window-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
    target_compile_definitions(origo-sandbox-window-tests PRIVATE
        ORIGO_BUILD_CONFIGURATION="$<CONFIG>" ORIGO_SANDBOX_HAS_RENDERGRAPH=0
        ORIGO_SANDBOX_HAS_OVERLAY=0 ORIGO_SANDBOX_HAS_TRIANGLE_SPIRV=0 ORIGO_SANDBOX_HAS_TRIANGLE_DXIL=0)
    target_link_libraries(origo-sandbox-window-tests PRIVATE
        origo-sandbox-cases origo_rhi_test_support nlohmann_json::nlohmann_json)
    origo_set_msvc_options(origo-sandbox-window-tests)
    set_property(TARGET origo-sandbox-window-tests PROPERTY FOLDER "Tests/Sandbox")
    origo_source_tree(origo-sandbox-window-tests .)
    add_test(NAME origo-sandbox-window-settlement COMMAND origo-sandbox-window-tests)
    set_tests_properties(origo-sandbox-window-settlement PROPERTIES LABELS "core;sandbox" TIMEOUT 15)
else()
    origo_exclude_sources(tests/WindowSettlementTests.cpp)
endif()

if(PROJECT_IS_TOP_LEVEL AND BUILD_TESTING AND NOT CMAKE_CROSSCOMPILING AND ORIGO_BUILD_SANDBOX_OVERLAY)
    add_executable(origo-sandbox-overlay-tests)
    target_sources(origo-sandbox-overlay-tests PRIVATE
        tests/GraphOverlayTests.cpp tests/CheckOffscreenCancelTimeout.cmake tests/run_profile_window.py)
    target_include_directories(origo-sandbox-overlay-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
    target_link_libraries(origo-sandbox-overlay-tests PRIVATE origo-sandbox-overlay origo_rhi_test_support)
    if(TARGET origo_profiler_panel)
        target_link_libraries(origo-sandbox-overlay-tests PRIVATE origo::profile_inspection)
    endif()
    if("spirv_1_6" IN_LIST triangleProfiles)
        add_test(NAME origo-sandbox-menu-submissions COMMAND origo-sandbox-overlay-tests --menu-contracts)
        set_tests_properties(origo-sandbox-menu-submissions PROPERTIES LABELS core)
    endif()
    add_test(NAME origo-sandbox-offscreen-cancel-retry
        COMMAND origo-sandbox-overlay-tests --offscreen-cancel-retry)
    add_test(NAME origo-sandbox-offscreen-cancel-timeout COMMAND "${CMAKE_COMMAND}"
        "-DsandboxTest=$<TARGET_FILE:origo-sandbox-overlay-tests>"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/CheckOffscreenCancelTimeout.cmake")
    set_tests_properties(origo-sandbox-offscreen-cancel-retry origo-sandbox-offscreen-cancel-timeout
        PROPERTIES LABELS "core;sandbox" TIMEOUT 15)
    origo_set_msvc_options(origo-sandbox-overlay-tests)
    if(ORIGO_ENABLE_D3D12)
        origo_deploy_agility_sdk(origo-sandbox-overlay-tests)
    endif()
    add_dependencies(origo-sandbox-overlay-tests origo-sandbox-overlay-runtime origo-sandbox-triangle-deploy)
    set_property(TARGET origo-sandbox-overlay-tests PROPERTY FOLDER "Tests/Sandbox")
    origo_source_tree(origo-sandbox-overlay-tests .)
else()
    origo_exclude_sources(tests/GraphOverlayTests.cpp tests/CheckOffscreenCancelTimeout.cmake)
endif()

if(PROJECT_IS_TOP_LEVEL AND BUILD_TESTING AND NOT CMAKE_CROSSCOMPILING AND
   (WIN32 OR CMAKE_SYSTEM_NAME STREQUAL "Linux"))
    origo_get_shader_backends(triangleBackends "${triangleProfiles}")
    if(triangleBackends)
        find_package(Python3 3.8 REQUIRED COMPONENTS Interpreter)
    endif()
    if(triangleBackends AND TARGET origo_rendergraph)
        add_custom_target(origo-sandbox-timing-tests
            COMMAND "${CMAKE_CTEST_COMMAND}" -C "$<CONFIG>" --output-on-failure --no-tests=error
                -R "^origo-sandbox-gpu-timing-"
            DEPENDS origo-sandbox
            SOURCES tests/run_gpu_timing.py
            VERBATIM)
        set_property(TARGET origo-sandbox-timing-tests PROPERTY FOLDER "Tests/Sandbox")
        origo_source_tree(origo-sandbox-timing-tests .)
    endif()
    foreach(backend IN LISTS triangleBackends)
        if(TARGET origo_rendergraph)
            set(testName "origo-sandbox-triangle-graph-${backend}")
            set(triangleArgs --compare-graph)
            set(timingTest "origo-sandbox-gpu-timing-${backend}")
            add_test(NAME ${timingTest}
                COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_gpu_timing.py"
                    --sandbox "$<TARGET_FILE:origo-sandbox>" --backend "${backend}")
            set_tests_properties(${timingTest} PROPERTIES LABELS "extended;gpu;sandbox" SKIP_RETURN_CODE 77 TIMEOUT 130)
        else()
            set(testName "origo-sandbox-triangle-${backend}")
            set(triangleArgs)
        endif()
        add_test(NAME ${testName}
            COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_triangle_smoke.py"
                --sandbox "$<TARGET_FILE:origo-sandbox>" --backend "${backend}" ${triangleArgs})
        set_tests_properties(${testName} PROPERTIES LABELS "core;gpu;sandbox" SKIP_RETURN_CODE 77 TIMEOUT 75)
        if(TARGET origo-sandbox-overlay-tests)
            set(testName "origo-sandbox-graph-overlay-${backend}")
            add_test(NAME ${testName}
                COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_graph_overlay.py"
                    --overlay-test "$<TARGET_FILE:origo-sandbox-overlay-tests>" --backend "${backend}")
            set_tests_properties(${testName} PROPERTIES LABELS "extended;gpu;sandbox" SKIP_RETURN_CODE 77 TIMEOUT 30)
        endif()
    endforeach()
endif()
