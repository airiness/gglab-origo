cmake_minimum_required(VERSION 3.24)
project(OrigoRenderConsumer LANGUAGES CXX)
enable_testing()

add_subdirectory(../../../.. origo)
if(TARGET origo_rhi)
    message(FATAL_ERROR "The RenderScene consumer test requires Vulkan and D3D12 to be disabled")
endif()

add_executable(render-consumer Main.cpp)
target_link_libraries(render-consumer PRIVATE origo::render)
origo_set_msvc_options(render-consumer)
origo_source_tree(render-consumer .)
add_test(NAME use-render-scene COMMAND render-consumer)
