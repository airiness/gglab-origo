cmake_minimum_required(VERSION 3.24)
project(Origo LANGUAGES CXX)

# Develop is a custom configuration. A missing rules override leaves its cached flags empty.
if(PROJECT_IS_TOP_LEVEL AND "${CMAKE_CXX_FLAGS_DEVELOP}" MATCHES "^[ \t]*$")
    get_property(multiConfig GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
    if(multiConfig)
        string(TOUPPER "${CMAKE_CONFIGURATION_TYPES}" origoConfigurations)
    else()
        string(TOUPPER "${CMAKE_BUILD_TYPE}" origoConfigurations)
    endif()
    if("DEVELOP" IN_LIST origoConfigurations)
        message(FATAL_ERROR "CMAKE_CXX_FLAGS_DEVELOP is empty. Develop requires optimization and debug information. "
            "Configure a fresh build directory with an Origo preset or pass "
            "-DCMAKE_USER_MAKE_RULES_OVERRIDE_CXX=${PROJECT_SOURCE_DIR}/cmake/Develop.cmake "
            "on the first configure.")
    endif()
endif()

include(cmake/CompilerOptions.cmake)
include(cmake/OutputDirectories.cmake)
include(cmake/SourceTree.cmake)
include(cmake/OrigoShaders.cmake)

option(ORIGO_ENABLE_VULKAN "Build the Vulkan RHI backend" ON)
option(ORIGO_ENABLE_D3D12 "Build the D3D12 RHI backend" ${WIN32})
if(WIN32)
    set(origoDefaultWindow WIN32)
else()
    set(origoDefaultWindow NONE)
endif()
set(ORIGO_RHI_WINDOW "${origoDefaultWindow}" CACHE STRING "RHI window implementation (WIN32, NONE or EXTERNAL)")
set_property(CACHE ORIGO_RHI_WINDOW PROPERTY STRINGS WIN32 NONE EXTERNAL)
set(origoWindowProvider "")
set(origoWindowNativeLink "")
if(NOT ORIGO_RHI_WINDOW STREQUAL "EXTERNAL" AND NOT "${ORIGO_RHI_WINDOW_PROVIDERS}" STREQUAL "")
    message(FATAL_ERROR "ORIGO_RHI_WINDOW_PROVIDERS requires ORIGO_RHI_WINDOW=EXTERNAL")
endif()
if(ORIGO_RHI_WINDOW STREQUAL "WIN32")
    if(NOT WIN32)
        message(FATAL_ERROR "ORIGO_RHI_WINDOW=WIN32 requires Windows")
    endif()
    set(origoWin32Surface ON)
elseif(ORIGO_RHI_WINDOW STREQUAL "NONE")
    set(origoWin32Surface OFF)
elseif(ORIGO_RHI_WINDOW STREQUAL "EXTERNAL")
    if(NOT ORIGO_ENABLE_VULKAN OR ORIGO_ENABLE_D3D12)
        message(FATAL_ERROR "ORIGO_RHI_WINDOW=EXTERNAL requires Vulkan alone")
    endif()
    set(origoWin32Surface OFF)
    include(cmake/ExternalSurface.cmake)
    origo_select_window_provider()
else()
    message(FATAL_ERROR "Select one ORIGO_RHI_WINDOW implementation: WIN32, NONE or EXTERNAL")
endif()
if(ORIGO_ENABLE_D3D12 AND NOT WIN32)
    message(FATAL_ERROR "ORIGO_ENABLE_D3D12 requires Windows")
endif()

# Origo's own solution uses folders. An embedding project controls its solution layout.
if(PROJECT_IS_TOP_LEVEL)
    set_property(GLOBAL PROPERTY USE_FOLDERS ON)
    set_property(GLOBAL PROPERTY PREDEFINED_TARGETS_FOLDER "Build Infrastructure/CMake")
endif()

if(PROJECT_IS_TOP_LEVEL)
    option(BUILD_TESTING "Build and register Origo tests" ON)
    if(BUILD_TESTING)
        enable_testing()
    endif()
endif()

if(ORIGO_ENABLE_D3D12)
    include(cmake/AgilitySdk.cmake)
endif()

# Built-in targets can request math without making it a dependency of core or RHI.
function(origo_enable_math)
    if(NOT TARGET origo_math)
        add_subdirectory("${CMAKE_CURRENT_FUNCTION_LIST_DIR}/src/math"
                         "${PROJECT_BINARY_DIR}/src/math")
    endif()
endfunction()

function(origo_enable_platform_process)
    if(NOT TARGET origo_platform_process)
        add_subdirectory("${CMAKE_CURRENT_FUNCTION_LIST_DIR}/src/platform/process"
                         "${PROJECT_BINARY_DIR}/src/platform/process")
    endif()
endfunction()

function(origo_enable_platform_file_version)
    if(NOT TARGET origo_platform_file_version)
        add_subdirectory("${CMAKE_CURRENT_FUNCTION_LIST_DIR}/src/platform/file_version"
                         "${PROJECT_BINARY_DIR}/src/platform/file_version")
    endif()
endfunction()

add_subdirectory(src/core)
option(ORIGO_BUILD_RENDERGRAPH "Build the RenderGraph compiler" OFF)
option(ORIGO_BUILD_PROFILING_API "Expose the header-only profiling API" OFF)
option(ORIGO_BUILD_PROFILING "Build the CPU profiling recorder" OFF)
option(ORIGO_ENABLE_PROFILING "Compile CPU measurement sites into rendering targets" ${ORIGO_BUILD_PROFILING})
if(ORIGO_BUILD_PROFILING_API OR ORIGO_BUILD_PROFILING OR
   (ORIGO_BUILD_RENDERGRAPH AND (ORIGO_ENABLE_VULKAN OR ORIGO_ENABLE_D3D12)))
    add_subdirectory(src/profiling)
endif()

option(ORIGO_BUILD_MATH "Build the math module even without a built-in consumer" OFF)
if(ORIGO_BUILD_MATH)
    origo_enable_math()
endif()

add_subdirectory(src/shader)
set_target_properties(origo_shader PROPERTIES
    ORIGO_SHADERC_BUILD_ROOT "${CMAKE_CURRENT_BINARY_DIR}"
    ORIGO_IS_TOP_LEVEL "${PROJECT_IS_TOP_LEVEL}"
)

option(ORIGO_BUILD_SHADERC "Build the native offline shader compiler" OFF)
set(ORIGO_SHADERC_EXECUTABLE "" CACHE FILEPATH "Path to a compatible host origo-shaderc executable")
set(ORIGO_SHADER_PACKAGE_CACHE "" CACHE PATH "Directory containing locked shader tool archives")
set(ORIGO_SHADER_PROFILES "" CACHE STRING "Shader profiles (spirv_1_6 and sm_6_6); empty follows enabled RHI backends")
origo_configure_shader_profiles()

if(ORIGO_ENABLE_VULKAN OR ORIGO_ENABLE_D3D12)
    add_subdirectory(src/rhi)
endif()
if(ORIGO_BUILD_RENDERGRAPH)
    add_subdirectory(src/rendergraph)
endif()
option(ORIGO_BUILD_RENDER "Build the RenderScene module" OFF)
if(ORIGO_BUILD_RENDER)
    add_subdirectory(src/render)
endif()

if(ORIGO_BUILD_SHADERC)
    origo_enable_shaderc()
endif()

if(PROJECT_IS_TOP_LEVEL)
    # Compose the test assets after the host tool, profiles and optional backends are known.
    # Windows also checks both programs without an RHI device.
    if(BUILD_TESTING AND NOT CMAKE_CROSSCOMPILING AND
       (ORIGO_BUILD_SHADERC OR ORIGO_SHADERC_EXECUTABLE))
        set(origoTestShaderDirectory "${PROJECT_BINARY_DIR}/test-shaders/$<CONFIG>")
        if(WIN32)
            add_subdirectory(src/shader/tests/shaders)
        endif()
        if(WIN32 OR (CMAKE_SYSTEM_NAME STREQUAL "Linux" AND ORIGO_ENABLE_VULKAN))
            add_subdirectory(src/rhi/tests/triangle/shaders)
        endif()
    endif()
    add_subdirectory(src/shader/tests)
    add_subdirectory(src/rhi/tests/triangle)
endif()

option(ORIGO_BUILD_VIEWER "Build the standalone Origo reference viewer" OFF)
option(ORIGO_BUILD_CAPTURE_IO "Build offline evidence package tools" OFF)
option(ORIGO_BUILD_CAPTURE "Build in-process submission correlation for diagnostic hosts" OFF)
# A disabled subproject must not replace the parent application's cached window choice.
if(PROJECT_IS_TOP_LEVEL OR ORIGO_BUILD_VIEWER)
    include(CMakeDependentOption)
    cmake_dependent_option(ORIGO_BUILD_VIEWER_WINDOW "Include the interactive Viewer and its UI"
        ON "ORIGO_BUILD_VIEWER" OFF)
else()
    set(ORIGO_BUILD_VIEWER_WINDOW OFF)
endif()
option(ORIGO_BUILD_HUB "Build the Origo developer hub" OFF)
if(ORIGO_BUILD_VIEWER_WINDOW AND NOT origoWin32Surface)
    message(FATAL_ERROR "The windowed Viewer requires ORIGO_RHI_WINDOW=WIN32")
endif()
if(ORIGO_BUILD_HUB AND (NOT WIN32 OR NOT ORIGO_BUILD_VIEWER_WINDOW))
    message(FATAL_ERROR "ORIGO_BUILD_HUB requires Windows and the windowed Viewer")
endif()
option(ORIGO_BUILD_GEOMETRY "Build procedural geometry without a built-in consumer" OFF)
option(ORIGO_BUILD_FOUNDRY "Build Geometry Foundry CPU replay" OFF)
option(ORIGO_BUILD_FOUNDRY_WINDOW "Build the Geometry Storm window" OFF)
if(ORIGO_BUILD_FOUNDRY_WINDOW AND (NOT ORIGO_BUILD_FOUNDRY OR NOT origoWin32Surface
   OR NOT TARGET origo_render_session))
    message(FATAL_ERROR "Geometry Storm requires Foundry, a Win32 surface and scene raster support")
endif()
if(ORIGO_BUILD_GEOMETRY OR ORIGO_BUILD_FOUNDRY OR ORIGO_BUILD_VIEWER OR
   (TARGET origo_render AND PROJECT_IS_TOP_LEVEL AND BUILD_TESTING))
    origo_enable_math()
    add_subdirectory(src/geometry)
endif()

# Keep the scene integration check available in RenderScene-only test builds.
if(TARGET origo_render AND PROJECT_IS_TOP_LEVEL AND BUILD_TESTING)
    add_subdirectory(src/render/tests/geometry)
else()
    origo_exclude_sources(src/render/tests/geometry/GeometrySceneTests.cpp)
endif()
set(ORIGO_APP_COMPONENTS "" CACHE STRING "Additional App targets to expose (names without origo::)")
set(origoAppComponents "${ORIGO_APP_COMPONENTS}")
if(ORIGO_BUILD_VIEWER_WINDOW OR ORIGO_BUILD_FOUNDRY_WINDOW)
    list(APPEND origoAppComponents app_imgui window_submission)
endif()
if("profiler_panel" IN_LIST origoAppComponents AND NOT "graph_inspector" IN_LIST origoAppComponents)
    list(APPEND origoAppComponents graph_inspector)
endif()
if("app_imgui" IN_LIST origoAppComponents)
    list(APPEND origoAppComponents app imgui_input)
endif()
# app_input is the original UI bridge. It never selects a second event consumer.
if("app_input" IN_LIST origoAppComponents)
    list(APPEND origoAppComponents imgui_input)
endif()
if("app" IN_LIST origoAppComponents)
    if(NOT origoWin32Surface OR NOT TARGET origo_rhi)
        message(FATAL_ERROR "origo::app requires ORIGO_RHI_WINDOW=WIN32 and an RHI backend")
    endif()
endif()
if("app" IN_LIST origoAppComponents OR "imgui_input" IN_LIST origoAppComponents)
    list(APPEND origoAppComponents platform)
endif()
list(REMOVE_DUPLICATES origoAppComponents)
if("platform" IN_LIST origoAppComponents)
    if(NOT WIN32)
        message(FATAL_ERROR "platform, imgui_input and app_input require Windows")
    endif()
    add_subdirectory(src/platform)
    list(REMOVE_ITEM origoAppComponents platform)
elseif(WIN32 AND TARGET origo_rhi_window_test_support)
    add_subdirectory(src/platform EXCLUDE_FROM_ALL)
else()
    origo_exclude_sources(src/platform/include/origo/platform/ConsoleInput.h
        src/platform/win32/ConsoleInput.cpp
        src/platform/win32/EventWait.h
        src/platform/include/origo/platform/Win32Window.h
        src/platform/include/origo/platform/WindowEvent.h
        src/platform/win32/Win32Window.cpp)
endif()
# Integration checks need only a graph backend and a host shader compiler.
set(origoGraphChecks)
if(PROJECT_IS_TOP_LEVEL AND BUILD_TESTING AND NOT CMAKE_CROSSCOMPILING AND TARGET origo_rendergraph
   AND TARGET origo_rhi AND (ORIGO_BUILD_SHADERC OR ORIGO_SHADERC_EXECUTABLE))
    get_property(graphCheckProfiles TARGET origo_shader PROPERTY ORIGO_SHADER_PROFILES)
    origo_get_shader_backends(origoGraphChecks "${graphCheckProfiles}")
endif()
option(ORIGO_BUILD_COMPOSITION_TESTS "Build ImGui composition tests without a windowed application" OFF)
if(ORIGO_BUILD_COMPOSITION_TESTS AND NOT origoGraphChecks)
    message(WARNING "ORIGO_BUILD_COMPOSITION_TESTS is ON but no composition tests will be built. "
        "Use a native top-level build with BUILD_TESTING, ORIGO_BUILD_RENDERGRAPH, an enabled RHI "
        "backend with a matching shader profile, and ORIGO_BUILD_SHADERC or ORIGO_SHADERC_EXECUTABLE.")
endif()
option(ORIGO_BUILD_APP_PACING "Build the frame pacer without a windowed Viewer" OFF)
if(ORIGO_BUILD_VIEWER OR ORIGO_BUILD_FOUNDRY_WINDOW OR origoGraphChecks)
    list(APPEND origoAppComponents app_entry)
endif()
if(ORIGO_BUILD_VIEWER OR origoGraphChecks)
    if(TARGET origo_profiling AND ORIGO_ENABLE_PROFILING)
        list(APPEND origoAppComponents graph_profile)
        if(ORIGO_BUILD_VIEWER)
            list(APPEND origoAppComponents measurement_report)
        endif()
    endif()
endif()
if(ORIGO_BUILD_CAPTURE AND (ORIGO_BUILD_VIEWER_WINDOW OR origoGraphChecks))
    list(APPEND origoAppComponents graph_capture)
    if("graph_profile" IN_LIST origoAppComponents)
        list(APPEND origoAppComponents profile_projection)
    endif()
endif()
if(NOT "${origoAppComponents}" STREQUAL "" OR ORIGO_BUILD_APP_PACING)
    add_subdirectory(src/app)
endif()

if(ORIGO_BUILD_VIEWER)
    if(NOT WIN32)
        message(FATAL_ERROR "ORIGO_BUILD_VIEWER currently requires Windows")
    endif()
    if(NOT TARGET origo_rhi OR NOT TARGET origo_render OR NOT TARGET origo_rendergraph)
        message(FATAL_ERROR "ORIGO_BUILD_VIEWER requires a graphics backend, ORIGO_BUILD_RENDER and ORIGO_BUILD_RENDERGRAPH")
    endif()
    if(NOT TARGET origo_render_session)
        message(FATAL_ERROR "ORIGO_BUILD_VIEWER requires scene shaders; enable ORIGO_BUILD_SHADERC or set ORIGO_SHADERC_EXECUTABLE")
    endif()
    get_property(viewerProfiles TARGET origo_shader PROPERTY ORIGO_SHADER_PROFILES)
    origo_get_shader_backends(viewerShaderBackends "${viewerProfiles}")
    if((ORIGO_ENABLE_VULKAN AND NOT "vulkan" IN_LIST viewerShaderBackends) OR
       (ORIGO_ENABLE_D3D12 AND NOT "d3d12" IN_LIST viewerShaderBackends))
        message(FATAL_ERROR "ORIGO_BUILD_VIEWER requires spirv_1_6 for Vulkan and sm_6_6 for D3D12; set ORIGO_SHADER_PROFILES accordingly or leave it empty")
    endif()
endif()

# Headless Viewer tests use profile inspection without the ImGui renderer.
if("imgui_input" IN_LIST origoAppComponents OR "graph_inspector" IN_LIST origoAppComponents
   OR (origoGraphChecks AND ORIGO_BUILD_COMPOSITION_TESTS) OR
   (ORIGO_BUILD_VIEWER AND PROJECT_IS_TOP_LEVEL AND BUILD_TESTING AND TARGET origo_profiling AND ORIGO_ENABLE_PROFILING))
    add_subdirectory(src/devtools)
endif()
if(ORIGO_BUILD_FOUNDRY)
    add_subdirectory(apps/geometry-foundry)
endif()
if(ORIGO_BUILD_VIEWER)
    set(viewerEngine "${CMAKE_CURRENT_SOURCE_DIR}")
    add_subdirectory(apps/viewer)
endif()

# Register the optional cross-process handoff test only when its producer exists.
add_subdirectory(src/devtools/capture)

if(PROJECT_IS_TOP_LEVEL AND BUILD_TESTING AND WIN32 AND NOT CMAKE_CROSSCOMPILING
    AND (ORIGO_BUILD_VIEWER_WINDOW OR TARGET origo_rhi_window_test_support))
    add_executable(origo-win32-event-wait-tests src/platform/tests/EventWaitTests.cpp)
    target_link_libraries(origo-win32-event-wait-tests PRIVATE origo::core)
    origo_set_msvc_options(origo-win32-event-wait-tests)
    set_property(TARGET origo-win32-event-wait-tests PROPERTY FOLDER "Tests/Platform")
    origo_source_tree(origo-win32-event-wait-tests src/platform/tests)
    add_test(NAME origo-win32-event-wait COMMAND origo-win32-event-wait-tests)
    set_tests_properties(origo-win32-event-wait PROPERTIES LABELS "core;platform" TIMEOUT 15)

    find_package(Python3 3.8 REQUIRED COMPONENTS Interpreter)
    add_test(NAME origo-win32-window-tools
        COMMAND "${Python3_EXECUTABLE}" -B -E -S -m unittest tools.tests.test_win32_window
        WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}")
    set_tests_properties(origo-win32-window-tools PROPERTIES LABELS "core;tools" TIMEOUT 60)
    add_custom_target(origo-win32-window-tests
        COMMAND "${CMAKE_CTEST_COMMAND}" -C "$<CONFIG>" --output-on-failure --no-tests=error
            -R "^origo-win32-window-tools$"
        SOURCES tools/win32_window.py tools/window_checks.py tools/window_lifecycle.py tools/tests/test_win32_window.py
        VERBATIM)
    set_property(TARGET origo-win32-window-tests PROPERTY FOLDER "Tests/Tools")
    origo_source_tree(origo-win32-window-tests tools/tests)
else()
    origo_exclude_sources(src/platform/tests/EventWaitTests.cpp)
endif()

if(PROJECT_IS_TOP_LEVEL AND BUILD_TESTING AND NOT CMAKE_CROSSCOMPILING
    AND (TARGET origo_app_pacing OR TARGET origo_app_entry))
    add_subdirectory(src/app/tests)
else()
    origo_exclude_sources(src/app/tests/FramePacerTests.cpp src/app/tests/RunTests.cpp)
endif()

add_subdirectory(src/app/tests/graphs)
if(PROJECT_IS_TOP_LEVEL AND BUILD_TESTING AND NOT CMAKE_CROSSCOMPILING
    AND TARGET origo-capture AND TARGET origo-rhi-readback-tests)
    add_subdirectory(tools/capture)
endif()

if(ORIGO_BUILD_HUB)
    add_subdirectory(apps/hub)
    if(PROJECT_IS_TOP_LEVEL AND BUILD_TESTING AND NOT CMAKE_CROSSCOMPILING)
        get_target_property(viewerChecks origo-viewer ORIGO_VIEWER_CHECKS)
        add_test(NAME origo-hub-window-runners COMMAND "${Python3_EXECUTABLE}" -B -I -S
            "${viewerChecks}/check_window_runners.py" "${PROJECT_SOURCE_DIR}/tools"
            --hub "${PROJECT_SOURCE_DIR}/apps/hub/tests")
        set_tests_properties(origo-hub-window-runners PROPERTIES LABELS "core;hub;tools" TIMEOUT 60)
    endif()
    set_property(DIRECTORY PROPERTY VS_STARTUP_PROJECT origo-hub)
elseif(ORIGO_BUILD_VIEWER)
    set_property(DIRECTORY PROPERTY VS_STARTUP_PROJECT origo-viewer)
elseif(ORIGO_BUILD_FOUNDRY_WINDOW)
    set_property(DIRECTORY PROPERTY VS_STARTUP_PROJECT origo-foundry)
endif()

if(PROJECT_IS_TOP_LEVEL)
    include(cmake/ModuleBoundaries.cmake)
    foreach(library IN ITEMS origo_core origo_math origo_platform origo_platform_process)
        if(TARGET ${library})
            set_property(TARGET ${library} PROPERTY FOLDER "Engine/Foundation")
        endif()
    endforeach()
    set_property(TARGET origo_shader PROPERTY FOLDER "Engine/Shader")
    foreach(library IN ITEMS origo_render origo_render_session)
        if(TARGET ${library})
            set_property(TARGET ${library} PROPERTY FOLDER "Engine/Render")
        endif()
    endforeach()
    if(TARGET origo_rendergraph)
        set_property(TARGET origo_rendergraph PROPERTY FOLDER "Engine/RenderGraph")
    endif()
    foreach(library IN ITEMS origo_rhi origo_rhi_vulkan origo_rhi_d3d12)
        if(TARGET ${library})
            set_property(TARGET ${library} PROPERTY FOLDER "Engine/RHI")
        endif()
    endforeach()
endif()

# Check platform sources on Windows, where the Win32 file lists are active.
if(PROJECT_IS_TOP_LEVEL AND WIN32)
    if(NOT TARGET origo_platform_process)
        origo_exclude_sources(src/platform/include/origo/platform/ExecutableDirectory.h
            src/platform/process/Win32ExecutableDirectory.cpp
            src/platform/process/LinuxExecutableDirectory.cpp
            src/platform/process/UnsupportedExecutableDirectory.cpp)
    endif()
    if(NOT TARGET origo_platform_file_version)
        origo_exclude_sources(src/platform/include/origo/platform/Win32FileVersion.h
            src/platform/file_version/Win32FileVersion.cpp)
    endif()
    origo_check_source_trees()
endif()
