add_library(origo_rendergraph STATIC
    Capture.cpp
    Compile.cpp
    Graph.cpp
    GraphDump.cpp
    ResourceRange.cpp
    ResourceRange.h
    ResourceSpec.h
    Synchronization.cpp
)
add_library(origo::rendergraph ALIAS origo_rendergraph)
origo_set_msvc_options(origo_rendergraph)
target_link_libraries(origo_rendergraph PUBLIC origo::core)
target_sources(origo_rendergraph PUBLIC
    FILE_SET HEADERS BASE_DIRS include FILES
        include/origo/rendergraph/Capture.h
        include/origo/rendergraph/Graph.h
        include/origo/rendergraph/Synchronization.h
)
if(TARGET origo_rhi)
    target_sources(origo_rendergraph PRIVATE CaptureReadback.cpp Execution.cpp ExecutionBatch.cpp GpuTimings.cpp TimingSlot.h TransientPool.cpp)
    target_sources(origo_rendergraph PUBLIC FILE_SET HEADERS FILES
        include/origo/rendergraph/Execution.h include/origo/rendergraph/ExecutionObservation.h
        include/origo/rendergraph/GpuTimings.h include/origo/rendergraph/TransientPool.h)
    target_link_libraries(origo_rendergraph PUBLIC origo::rhi origo::profiling_api)
    if(NOT ORIGO_ENABLE_PROFILING)
        target_compile_definitions(origo_rendergraph PRIVATE ORIGO_DISABLE_PROFILING)
    endif()
else()
    # The compiler uses public RHI value types without a backend library.
    target_include_directories(origo_rendergraph PUBLIC "$<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/src/rhi/include>")
    origo_exclude_sources(CaptureReadback.cpp Execution.cpp ExecutionBatch.cpp GpuTimings.cpp TimingSlot.h TransientPool.cpp
        include/origo/rendergraph/Execution.h include/origo/rendergraph/ExecutionObservation.h
        include/origo/rendergraph/GpuTimings.h include/origo/rendergraph/TransientPool.h)
endif()
origo_source_tree(origo_rendergraph .)

origo_exclude_sources(tests/consumer/Main.cpp)
if(PROJECT_IS_TOP_LEVEL AND BUILD_TESTING)
    add_executable(origo-rendergraph-tests tests/GraphTests.cpp)
    target_link_libraries(origo-rendergraph-tests PRIVATE origo::rendergraph)
    origo_set_msvc_options(origo-rendergraph-tests)
    set_property(TARGET origo-rendergraph-tests PROPERTY FOLDER "Tests/RenderGraph")
    origo_source_tree(origo-rendergraph-tests .)
    add_test(NAME origo-rendergraph COMMAND origo-rendergraph-tests)
    set_tests_properties(origo-rendergraph PROPERTIES LABELS core)
else()
    origo_exclude_sources(tests/GraphTests.cpp)
endif()

if(PROJECT_IS_TOP_LEVEL AND BUILD_TESTING AND TARGET origo_rhi_test_support)
    add_executable(origo-rendergraph-timing-tests tests/GpuTimingTests.cpp)
    target_link_libraries(origo-rendergraph-timing-tests PRIVATE origo::rendergraph origo_rhi_test_support)
    origo_set_msvc_options(origo-rendergraph-timing-tests)
    set_property(TARGET origo-rendergraph-timing-tests PROPERTY FOLDER "Tests/RenderGraph")
    origo_source_tree(origo-rendergraph-timing-tests .)
    add_test(NAME origo-rendergraph-timing COMMAND origo-rendergraph-timing-tests)
    set_tests_properties(origo-rendergraph-timing PROPERTIES LABELS core)

    add_executable(origo-rendergraph-execution-tests tests/ExecutionTests.cpp)
    target_link_libraries(origo-rendergraph-execution-tests PRIVATE origo::rendergraph origo_rhi_test_support)
    target_compile_definitions(origo-rendergraph-execution-tests PRIVATE
        ORIGO_EXPECT_COMMAND_COUNTS=$<BOOL:${ORIGO_ENABLE_PROFILING}>)
    origo_set_msvc_options(origo-rendergraph-execution-tests)
    set_property(TARGET origo-rendergraph-execution-tests PROPERTY FOLDER "Tests/RenderGraph")
    origo_source_tree(origo-rendergraph-execution-tests .)
    add_test(NAME origo-rendergraph-execution COMMAND origo-rendergraph-execution-tests)
    set_tests_properties(origo-rendergraph-execution PROPERTIES LABELS core)
else()
    origo_exclude_sources(tests/ExecutionTests.cpp tests/GpuTimingTests.cpp)
endif()

if(PROJECT_IS_TOP_LEVEL AND WIN32 AND BUILD_TESTING AND TARGET origo-rhi-bindless-shaders)
    add_subdirectory(tests)
else()
    origo_exclude_sources(tests/GraphPasses.cpp tests/MeshIndirect.cpp)
endif()

if(PROJECT_IS_TOP_LEVEL)
    get_target_property(origo_graph_public_headers origo_rendergraph HEADER_SET)
    foreach(header IN LISTS origo_graph_public_headers)
        cmake_path(GET header STEM name)
        set(check "${CMAKE_CURRENT_BINARY_DIR}/public_headers/${name}.cpp")
        file(CONFIGURE OUTPUT "${check}" CONTENT "#include <origo/rendergraph/${name}.h>\n")
        list(APPEND origo_graph_header_checks "${check}")
    endforeach()
    add_library(origo_rendergraph_public_headers OBJECT ${origo_graph_header_checks})
    target_link_libraries(origo_rendergraph_public_headers PRIVATE origo::rendergraph)
    origo_set_msvc_options(origo_rendergraph_public_headers)
    set_property(TARGET origo_rendergraph_public_headers PROPERTY FOLDER "Build Infrastructure/Checks")
endif()
