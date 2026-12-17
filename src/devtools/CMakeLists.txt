include(FetchContent)
FetchContent_Declare(origo_imgui
    URL https://codeload.github.com/ocornut/imgui/tar.gz/refs/tags/v1.91.9b
    URL_HASH SHA256=8e1bbc76c71d74fef2fb85db7e7ca8eba13d6a86623c54992b60162db554ffdb)
FetchContent_MakeAvailable(origo_imgui)
add_library(origo_imgui STATIC
    "${origo_imgui_SOURCE_DIR}/imgui.cpp"
    "${origo_imgui_SOURCE_DIR}/imgui_draw.cpp"
    "${origo_imgui_SOURCE_DIR}/imgui_tables.cpp"
    "${origo_imgui_SOURCE_DIR}/imgui_widgets.cpp")
target_include_directories(origo_imgui SYSTEM PUBLIC "${origo_imgui_SOURCE_DIR}")
set_property(TARGET origo_imgui PROPERTY FOLDER "ThirdParty")

add_library(origo_graph_inspector STATIC)
add_library(origo::graph_inspector ALIAS origo_graph_inspector)
target_link_libraries(origo_graph_inspector PUBLIC origo::rendergraph origo_imgui)
origo_set_msvc_options(origo_graph_inspector)
target_sources(origo_graph_inspector PRIVATE GraphInspector.cpp)
target_sources(origo_graph_inspector PUBLIC
    FILE_SET HEADERS BASE_DIRS include FILES include/origo/devtools/GraphInspector.h)
origo_source_tree(origo_graph_inspector .)

add_library(origo_imgui_renderer STATIC)
add_library(origo::imgui_renderer ALIAS origo_imgui_renderer)
target_link_libraries(origo_imgui_renderer PUBLIC origo::rendergraph origo_imgui
    PRIVATE origo::shader)
origo_set_msvc_options(origo_imgui_renderer)
target_sources(origo_imgui_renderer PRIVATE ImGuiRenderer.cpp shaders/ImGuiAbi.h)
target_sources(origo_imgui_renderer PUBLIC
    FILE_SET HEADERS BASE_DIRS include
    FILES include/origo/devtools/ImGuiInput.h include/origo/devtools/ImGuiRenderer.h)
origo_add_shaders(origo_imgui_renderer MANIFEST shaders/programs.json
    DEPLOY_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/shaders/$<CONFIG>")
origo_source_tree(origo_imgui_renderer .)
set_property(TARGET origo_graph_inspector origo_imgui_renderer PROPERTY FOLDER "Engine/DevTools")

if(PROJECT_IS_TOP_LEVEL AND BUILD_TESTING AND NOT CMAKE_CROSSCOMPILING)
    add_executable(origo-devtools-graph-inspector-tests tests/GraphInspectorTests.cpp)
    target_link_libraries(origo-devtools-graph-inspector-tests PRIVATE origo::graph_inspector)
    origo_set_msvc_options(origo-devtools-graph-inspector-tests)
    set_property(TARGET origo-devtools-graph-inspector-tests PROPERTY FOLDER "Tests/DevTools")
    origo_source_tree(origo-devtools-graph-inspector-tests .)
    add_test(NAME origo-devtools-graph-inspector COMMAND origo-devtools-graph-inspector-tests)
    set_tests_properties(origo-devtools-graph-inspector PROPERTIES LABELS core)
else()
    origo_exclude_sources(tests/GraphInspectorTests.cpp)
endif()
