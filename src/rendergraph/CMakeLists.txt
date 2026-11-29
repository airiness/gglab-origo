add_library(origo_rendergraph STATIC
    Compile.cpp
    Graph.cpp
    GraphDump.cpp
    ResourceRange.cpp
    ResourceRange.h
)
add_library(origo::rendergraph ALIAS origo_rendergraph)
origo_set_msvc_options(origo_rendergraph)
target_link_libraries(origo_rendergraph PUBLIC origo::core)
# Compilation uses public RHI value types and does not require a backend target.
target_include_directories(origo_rendergraph PUBLIC "$<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/src/rhi/include>")
target_sources(origo_rendergraph PUBLIC
    FILE_SET HEADERS BASE_DIRS include FILES
        include/origo/rendergraph/Graph.h
)
origo_source_tree(origo_rendergraph .)

origo_exclude_sources(tests/consumer/Main.cpp)
if(PROJECT_IS_TOP_LEVEL AND BUILD_TESTING)
    add_executable(origo-rendergraph-tests tests/GraphTests.cpp)
    target_link_libraries(origo-rendergraph-tests PRIVATE origo::rendergraph)
    origo_set_msvc_options(origo-rendergraph-tests)
    set_property(TARGET origo-rendergraph-tests PROPERTY FOLDER "Tests")
    origo_source_tree(origo-rendergraph-tests .)
    add_test(NAME origo-rendergraph COMMAND origo-rendergraph-tests)
else()
    origo_exclude_sources(tests/GraphTests.cpp)
endif()

if(PROJECT_IS_TOP_LEVEL)
    file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/public_headers/Graph.cpp"
        CONTENT "#include <origo/rendergraph/Graph.h>\n")
    add_library(origo_rendergraph_public_headers OBJECT "${CMAKE_CURRENT_BINARY_DIR}/public_headers/Graph.cpp")
    target_link_libraries(origo_rendergraph_public_headers PRIVATE origo::rendergraph)
    origo_set_msvc_options(origo_rendergraph_public_headers)
    set_property(TARGET origo_rendergraph_public_headers PROPERTY FOLDER "Checks")
endif()
