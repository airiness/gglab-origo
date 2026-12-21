cmake_minimum_required(VERSION 3.24)
project(Origo LANGUAGES CXX)

include(cmake/CompilerOptions.cmake)
include(cmake/OutputDirectories.cmake)
include(cmake/SourceTree.cmake)
include(cmake/OrigoShaders.cmake)

option(ORIGO_ENABLE_VULKAN "Build the Vulkan RHI backend" ON)
option(ORIGO_ENABLE_D3D12 "Build the D3D12 RHI backend" ${WIN32})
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
    option(ORIGO_BUILD_SHADER_SAMPLE "Build the offline shader toolchain sample" OFF)
    if(ORIGO_BUILD_SHADER_SAMPLE)
        add_subdirectory(apps/shader-sample)
    endif()
    # Compose the triangle tests only after both the RHI and the sample profiles are known.
    add_subdirectory(src/rhi/tests/triangle)
endif()

set(origoSandboxDefault OFF)
if(PROJECT_IS_TOP_LEVEL AND TARGET origo_rhi)
    set(origoSandboxDefault ON)
endif()
option(ORIGO_BUILD_SANDBOX "Build the Origo sandbox application" ${origoSandboxDefault})
option(ORIGO_BUILD_SANDBOX_OVERLAY "Build the sandbox RenderGraph debug overlay" OFF)
option(ORIGO_BUILD_VIEWER "Build the standalone Origo reference viewer" OFF)
include(CMakeDependentOption)
cmake_dependent_option(ORIGO_BUILD_VIEWER_WINDOW "Include the interactive Viewer and its UI"
    ON "ORIGO_BUILD_VIEWER" OFF)
option(ORIGO_BUILD_HUB "Build the Origo developer hub" OFF)
if(ORIGO_BUILD_HUB AND (NOT WIN32 OR NOT ORIGO_BUILD_VIEWER_WINDOW OR NOT ORIGO_BUILD_SANDBOX))
    message(FATAL_ERROR "ORIGO_BUILD_HUB requires Windows, the windowed Viewer and ORIGO_BUILD_SANDBOX")
endif()
if(TARGET origo_render AND (ORIGO_BUILD_VIEWER OR (PROJECT_IS_TOP_LEVEL AND BUILD_TESTING)))
    add_subdirectory(apps/viewer/geometry)
endif()
if(WIN32 AND (ORIGO_BUILD_SANDBOX OR ORIGO_BUILD_VIEWER_WINDOW))
    add_subdirectory(src/platform)
elseif(WIN32 AND TARGET origo_rhi_window_test_support)
    add_subdirectory(src/platform EXCLUDE_FROM_ALL)
else()
    origo_exclude_sources(src/platform/include/origo/platform/ConsoleInput.h
        src/platform/win32/ConsoleInput.cpp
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
if(ORIGO_BUILD_SANDBOX OR ORIGO_BUILD_VIEWER OR origoGraphChecks)
    add_subdirectory(src/app)
endif()
if(ORIGO_BUILD_SANDBOX)
    if(NOT TARGET origo_rhi)
        message(FATAL_ERROR "ORIGO_BUILD_SANDBOX requires a graphics backend. "
                            "Enable ORIGO_ENABLE_VULKAN or ORIGO_ENABLE_D3D12.")
    endif()
    if(ORIGO_BUILD_SANDBOX_OVERLAY)
        if(NOT WIN32 OR NOT TARGET origo_rendergraph OR NOT TARGET origo-toolchain-sample-shaders)
            message(FATAL_ERROR "The sandbox overlay requires Windows, RenderGraph and the shader sample")
        endif()
        add_subdirectory(src/devtools)
    endif()
    add_subdirectory(apps/sandbox)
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
    if(NOT TARGET origo_imgui_renderer AND (ORIGO_BUILD_VIEWER_WINDOW OR
       (PROJECT_IS_TOP_LEVEL AND BUILD_TESTING AND TARGET origo_profiling AND ORIGO_ENABLE_PROFILING)))
        add_subdirectory(src/devtools)
    endif()
    add_subdirectory(apps/viewer)
endif()

if(PROJECT_IS_TOP_LEVEL AND BUILD_TESTING AND WIN32 AND NOT CMAKE_CROSSCOMPILING
    AND ORIGO_BUILD_VIEWER_WINDOW)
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
endif()

if(PROJECT_IS_TOP_LEVEL AND BUILD_TESTING AND NOT CMAKE_CROSSCOMPILING
    AND ORIGO_BUILD_VIEWER_WINDOW AND TARGET origo::sandbox)
    add_subdirectory(src/app/tests)
else()
    origo_exclude_sources(src/app/tests/RunTests.cpp)
endif()

if(origoGraphChecks AND ORIGO_BUILD_COMPOSITION_TESTS AND NOT TARGET origo_imgui_renderer)
    add_subdirectory(src/devtools)
endif()
add_subdirectory(src/app/tests/graphs)

if(TARGET origo_imgui_renderer AND (ORIGO_BUILD_VIEWER_WINDOW OR TARGET origo-sandbox-overlay-runtime))
    # Both applications inherit the same per-configuration runtime directory.
    set(imguiRuntimeApp origo-viewer)
    if(TARGET origo-sandbox-overlay-runtime)
        set(imguiRuntimeApp origo-sandbox)
    endif()
    get_target_property(imguiShaders origo_imgui_renderer ORIGO_SHADER_DEPLOY_DIRECTORY)
    add_custom_target(origo-imgui-runtime-shader
        COMMAND "${CMAKE_COMMAND}"
            "-DINPUT=${imguiShaders}/DevtoolsOverlay/ImGui.orsc"
            "-DOUTPUT=$<TARGET_FILE_DIR:${imguiRuntimeApp}>/shaders/DevtoolsOverlay/ImGui.orsc"
            -P "${PROJECT_SOURCE_DIR}/cmake/DeployShader.cmake"
        VERBATIM)
    set_property(TARGET origo-imgui-runtime-shader PROPERTY FOLDER "Build Infrastructure/Shaders")
    add_dependencies(origo-imgui-runtime-shader origo_imgui_renderer-deploy)
    if(TARGET origo-sandbox-overlay-runtime)
        add_dependencies(origo-sandbox-overlay-runtime origo-imgui-runtime-shader)
    endif()
    if(ORIGO_BUILD_VIEWER_WINDOW)
        add_dependencies(origo-viewer-shaders origo-imgui-runtime-shader)
    endif()
endif()

if(ORIGO_BUILD_HUB)
    add_subdirectory(apps/hub)
    set_property(DIRECTORY PROPERTY VS_STARTUP_PROJECT origo-hub)
elseif(ORIGO_BUILD_SANDBOX)
    set_property(DIRECTORY PROPERTY VS_STARTUP_PROJECT origo-sandbox)
elseif(ORIGO_BUILD_VIEWER AND NOT TARGET origo-sandbox)
    set_property(DIRECTORY PROPERTY VS_STARTUP_PROJECT origo-viewer)
endif()

if(PROJECT_IS_TOP_LEVEL)
    include(cmake/ModuleBoundaries.cmake)
    if(TARGET origo-sandbox)
        set_property(TARGET origo-sandbox PROPERTY FOLDER "Apps/Sandbox")
    endif()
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
