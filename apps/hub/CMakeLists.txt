add_library(origo-hub-launch STATIC Console.h Console.cpp Launch.h Launch.cpp Settings.h Settings.cpp)
if(WIN32)
    target_sources(origo-hub-launch PRIVATE win32/Command.cpp)
endif()
target_link_libraries(origo-hub-launch PUBLIC origo::app_entry origo::rhi
    PRIVATE origo::platform origo::viewer origo::sandbox nlohmann_json::nlohmann_json)
if(ORIGO_BUILD_SANDBOX_OVERLAY AND TARGET origo_profiler_panel)
    target_compile_definitions(origo-hub-launch PRIVATE ORIGO_HUB_MENU_PROFILING=1)
else()
    target_compile_definitions(origo-hub-launch PRIVATE ORIGO_HUB_MENU_PROFILING=0)
endif()
origo_set_msvc_options(origo-hub-launch)
set_property(TARGET origo-hub-launch PROPERTY FOLDER "Apps/Hub")
origo_source_tree(origo-hub-launch .)

add_executable(origo-hub Main.cpp Dispatch.cpp Dispatch.h HubFrame.cpp HubFrame.h HubUi.cpp HubUi.h)
target_link_libraries(origo-hub PRIVATE origo::app_imgui origo::platform_process
    origo-hub-launch)
origo_set_msvc_options(origo-hub)
set_property(TARGET origo-hub PROPERTY FOLDER "Apps/Hub")
# Deploy the same shaders and standalone entry points as a direct build of either app.
add_dependencies(origo-hub origo-imgui-runtime-shader origo-viewer origo-sandbox)
if(ORIGO_ENABLE_D3D12)
    origo_deploy_agility_sdk(origo-hub)
endif()
origo_source_tree(origo-hub .)

if(PROJECT_IS_TOP_LEVEL AND BUILD_TESTING AND TARGET origo_rhi_test_support
    AND "spirv_1_6" IN_LIST viewerProfiles AND NOT CMAKE_CROSSCOMPILING)
    add_executable(origo-hub-frame-tests tests/HubFrameTests.cpp HubFrame.cpp HubFrame.h
        HubUi.cpp HubUi.h)
    target_link_libraries(origo-hub-frame-tests PRIVATE origo-hub-launch origo::app_imgui origo_rhi_test_support)
    origo_set_msvc_options(origo-hub-frame-tests)
    set_property(TARGET origo-hub-frame-tests PROPERTY FOLDER "Tests/Hub")
    origo_source_tree(origo-hub-frame-tests .)
    add_dependencies(origo-hub-frame-tests origo-imgui-runtime-shader)
    add_test(NAME origo-hub-frame COMMAND origo-hub-frame-tests
        "$<TARGET_FILE_DIR:origo-hub-frame-tests>/shaders/DevtoolsOverlay/ImGui.orsc")
    set_tests_properties(origo-hub-frame PROPERTIES LABELS "core;hub" TIMEOUT 15)
else()
    origo_exclude_sources(tests/HubFrameTests.cpp)
endif()

if(PROJECT_IS_TOP_LEVEL AND BUILD_TESTING AND NOT CMAKE_CROSSCOMPILING)
    find_package(Python3 3.8 REQUIRED COMPONENTS Interpreter)
    add_test(NAME origo-hub-console COMMAND "${Python3_EXECUTABLE}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_console.py" "$<TARGET_FILE:origo-hub>")
    set_tests_properties(origo-hub-console PROPERTIES LABELS "extended;hub" TIMEOUT 40)
    add_executable(origo-hub-dispatch-tests tests/DispatchTests.cpp Dispatch.cpp Dispatch.h
        tests/run_profile_handoff.py)
    target_link_libraries(origo-hub-dispatch-tests PRIVATE origo-hub-launch)
    target_compile_definitions(origo-hub-dispatch-tests PRIVATE
        ORIGO_HUB_TEST_OVERLAY=$<BOOL:${ORIGO_BUILD_SANDBOX_OVERLAY}>)
    origo_set_msvc_options(origo-hub-dispatch-tests)
    set_property(TARGET origo-hub-dispatch-tests PROPERTY FOLDER "Tests/Hub")
    origo_source_tree(origo-hub-dispatch-tests .)
    add_test(NAME origo-hub-dispatch COMMAND origo-hub-dispatch-tests)
    set_tests_properties(origo-hub-dispatch PROPERTIES LABELS "core;hub" TIMEOUT 10)
else()
    origo_exclude_sources(tests/DispatchTests.cpp)
endif()
