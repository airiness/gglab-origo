cmake_minimum_required(VERSION 3.24)
project(OrigoRenderGraphConsumer LANGUAGES CXX)
enable_testing()

set(ORIGO_BUILD_RENDERGRAPH ON)
add_subdirectory(../../../.. origo)
add_executable(consumer Main.cpp)
target_link_libraries(consumer PRIVATE origo::rendergraph)
target_compile_definitions(consumer PRIVATE
    ORIGO_CONSUMER_EXPECT_VULKAN=$<BOOL:${ORIGO_ENABLE_VULKAN}>
    ORIGO_CONSUMER_EXPECT_D3D12=$<BOOL:${ORIGO_ENABLE_D3D12}>)
add_test(NAME use-rendergraph COMMAND consumer)
