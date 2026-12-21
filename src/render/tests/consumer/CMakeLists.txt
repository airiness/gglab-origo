cmake_minimum_required(VERSION 3.24)
project(OrigoRenderConsumer LANGUAGES CXX)
enable_testing()

set(ORIGO_BUILD_RENDER ON)
add_subdirectory(../../../.. origo)
if(TARGET origo_rhi)
    message(FATAL_ERROR "The RenderScene consumer test requires Vulkan and D3D12 to be disabled")
endif()

add_subdirectory(.. scene-tests)
# This sibling directory does not inherit the private scene layout from src/render.
if(NOT ORIGO_ENABLE_PROFILING)
    target_compile_definitions(render-scene-editing PRIVATE ORIGO_DISABLE_PROFILING)
endif()
