set(inspectors OFF)
if(ORIGO_BUILD_VIEWER_WINDOW OR (origoGraphChecks AND ORIGO_BUILD_COMPOSITION_TESTS))
    set(inspectors ON)
endif()
if((ORIGO_BUILD_VIEWER OR inspectors OR "profiler_panel" IN_LIST origoAppComponents)
   AND TARGET origo_profiling AND ORIGO_ENABLE_PROFILING)
    add_library(origo_profile_inspection STATIC ProfileInspection.cpp)
    add_library(origo::profile_inspection ALIAS origo_profile_inspection)
    target_sources(origo_profile_inspection PUBLIC FILE_SET HEADERS BASE_DIRS include
        FILES include/origo/devtools/ProfileInspection.h)
    target_link_libraries(origo_profile_inspection PUBLIC origo::profiling origo::rendergraph)
    origo_set_msvc_options(origo_profile_inspection)
    set_property(TARGET origo_profile_inspection PROPERTY FOLDER "Engine/DevTools")
    origo_source_tree(origo_profile_inspection .)
    origo_verify_interface_headers(origo_profile_inspection)
else()
    origo_exclude_sources(ProfileInspection.cpp include/origo/devtools/ProfileInspection.h)
endif()

if(TARGET origo_profile_inspection AND TARGET origo_rhi_test_support AND NOT CMAKE_CROSSCOMPILING)
    add_executable(origo-devtools-profile-tests tests/ProfileInspectionTests.cpp)
    target_link_libraries(origo-devtools-profile-tests PRIVATE origo::profile_inspection
        origo_rhi_test_support)
    origo_set_msvc_options(origo-devtools-profile-tests)
    set_property(TARGET origo-devtools-profile-tests PROPERTY FOLDER "Tests/DevTools")
    origo_source_tree(origo-devtools-profile-tests .)
    add_test(NAME origo-devtools-profile-inspection COMMAND origo-devtools-profile-tests)
    set_tests_properties(origo-devtools-profile-inspection PROPERTIES LABELS core)
else()
    origo_exclude_sources(tests/ProfileInspectionTests.cpp)
endif()

set(panelSources ProfilerHistory.cpp ProfilerHistory.h ProfilerPanel.cpp MeasurementPanel.cpp
    ProfilerDetails.cpp ProfilerDetails.h ProfileBreakdown.cpp ProfilePass.cpp ProfileGraph.cpp)
set(panelHeader include/origo/devtools/ProfilerPanel.h include/origo/devtools/MeasurementPanel.h)
if(inspectors OR "imgui_input" IN_LIST origoAppComponents OR "graph_inspector" IN_LIST origoAppComponents)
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
    target_sources(origo_imgui PUBLIC FILE_SET HEADERS BASE_DIRS include
        FILES include/origo/devtools/ImGuiInput.h)
    origo_source_tree(origo_imgui .)
else()
    origo_exclude_sources(include/origo/devtools/ImGuiInput.h)
endif()

if(inspectors OR "app_imgui" IN_LIST origoAppComponents)
    add_library(origo_imgui_renderer STATIC)
    add_library(origo::imgui_renderer ALIAS origo_imgui_renderer)
    target_link_libraries(origo_imgui_renderer PUBLIC origo::rendergraph origo_imgui
        PRIVATE origo::shader)
    origo_set_msvc_options(origo_imgui_renderer)
    target_sources(origo_imgui_renderer PRIVATE ImGuiRenderer.cpp shaders/ImGuiAbi.h)
    target_sources(origo_imgui_renderer PUBLIC
        FILE_SET HEADERS BASE_DIRS include
        FILES include/origo/devtools/ImGuiRenderer.h)
    origo_add_shaders(origo_imgui_renderer MANIFEST shaders/programs.json
        DEPLOY_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/shaders/$<CONFIG>")
    set_property(TARGET origo_imgui_renderer PROPERTY ORIGO_IMGUI_PROGRAM "DevtoolsOverlay/ImGui.orsc")
    origo_source_tree(origo_imgui_renderer .)
    origo_verify_interface_headers(origo_imgui_renderer)
    set_property(TARGET origo_imgui_renderer PROPERTY FOLDER "Engine/DevTools")
else()
    origo_exclude_sources(ImGuiRenderer.cpp shaders/ImGuiAbi.h include/origo/devtools/ImGuiRenderer.h)
endif()

if(NOT inspectors AND NOT "graph_inspector" IN_LIST origoAppComponents)
    origo_exclude_sources(${panelSources} ${panelHeader} tests/ProfilerPanelTests.cpp tests/HistoryReads.h
        tests/ProfilerDetailsTests.cpp GraphInspector.cpp include/origo/devtools/GraphInspector.h
        tests/GraphInspectorTests.cpp)
    return()
endif()

if(TARGET origo_profile_inspection AND (inspectors OR "profiler_panel" IN_LIST origoAppComponents))
    add_library(origo_profiler_panel STATIC ${panelSources})
    add_library(origo::profiler_panel ALIAS origo_profiler_panel)
    target_sources(origo_profiler_panel PUBLIC FILE_SET HEADERS BASE_DIRS include FILES ${panelHeader})
    target_link_libraries(origo_profiler_panel PUBLIC origo::profile_inspection origo_imgui
        PRIVATE origo::graph_inspector)
    origo_set_msvc_options(origo_profiler_panel)
    set_property(TARGET origo_profiler_panel PROPERTY FOLDER "Engine/DevTools")
    origo_source_tree(origo_profiler_panel .)
    origo_verify_interface_headers(origo_profiler_panel)
else()
    origo_exclude_sources(${panelSources} ${panelHeader})
endif()

if(TARGET origo_profiler_panel AND PROJECT_IS_TOP_LEVEL AND BUILD_TESTING AND NOT CMAKE_CROSSCOMPILING)
    add_executable(origo-devtools-profiler-panel-tests tests/ProfilerPanelTests.cpp tests/HistoryReads.h)
    target_link_libraries(origo-devtools-profiler-panel-tests PRIVATE origo::profiler_panel)
    origo_set_msvc_options(origo-devtools-profiler-panel-tests)
    set_property(TARGET origo-devtools-profiler-panel-tests PROPERTY FOLDER "Tests/DevTools")
    origo_source_tree(origo-devtools-profiler-panel-tests .)
    add_test(NAME origo-devtools-profiler-panel COMMAND origo-devtools-profiler-panel-tests)
    set_tests_properties(origo-devtools-profiler-panel PROPERTIES LABELS core)

    add_executable(origo-devtools-profiler-details-tests tests/ProfilerDetailsTests.cpp tests/HistoryReads.h)
    target_link_libraries(origo-devtools-profiler-details-tests PRIVATE origo::profiler_panel)
    origo_set_msvc_options(origo-devtools-profiler-details-tests)
    set_property(TARGET origo-devtools-profiler-details-tests PROPERTY FOLDER "Tests/DevTools")
    origo_source_tree(origo-devtools-profiler-details-tests .)
    add_test(NAME origo-devtools-profiler-details COMMAND origo-devtools-profiler-details-tests)
    set_tests_properties(origo-devtools-profiler-details PROPERTIES LABELS core)
else()
    origo_exclude_sources(tests/ProfilerPanelTests.cpp tests/ProfilerDetailsTests.cpp tests/HistoryReads.h)
endif()

add_library(origo_graph_inspector STATIC)
add_library(origo::graph_inspector ALIAS origo_graph_inspector)
target_link_libraries(origo_graph_inspector PUBLIC origo::rendergraph origo_imgui)
origo_set_msvc_options(origo_graph_inspector)
target_sources(origo_graph_inspector PRIVATE GraphInspector.cpp)
target_sources(origo_graph_inspector PUBLIC
    FILE_SET HEADERS BASE_DIRS include FILES include/origo/devtools/GraphInspector.h)
origo_source_tree(origo_graph_inspector .)
set_property(TARGET origo_graph_inspector PROPERTY FOLDER "Engine/DevTools")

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
