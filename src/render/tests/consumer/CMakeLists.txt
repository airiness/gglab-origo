cmake_minimum_required(VERSION 3.24)
project(OrigoRenderConsumer LANGUAGES CXX)
enable_testing()

set(ORIGO_BUILD_RENDER ON)
add_subdirectory(../../../.. origo)
if(TARGET origo_rhi)
    message(FATAL_ERROR "The RenderScene consumer test requires Vulkan and D3D12 to be disabled")
endif()

add_subdirectory(.. scene-tests)
