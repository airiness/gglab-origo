include("${PROJECT_SOURCE_DIR}/cmake/Json.cmake")

add_executable(origo-viewer
    Courtyard.cpp
    CourtyardShot.h
    Main.cpp
    OffscreenCheck.cpp
    OffscreenCheck.h
    OrbitCamera.cpp
    OrbitCamera.h
    ViewerDiagnostics.cpp
    ViewerDiagnostics.h
    ViewerError.h
    ViewerScene.cpp
    ViewerScene.h
    SceneShaders.cpp
    SceneShaders.h
    WindowOutput.cpp
    WindowOutput.h
)
if(WIN32)
    target_sources(origo-viewer PRIVATE
        win32/ExecutableDirectory.cpp
        win32/ExecutableDirectory.h
        win32/WindowHost.cpp
        win32/WindowHost.h
    )
endif()
target_link_libraries(origo-viewer PRIVATE origo::render_session origo::platform
    origo::imgui_renderer origo::graph_inspector origo_viewer_geometry nlohmann_json::nlohmann_json)
target_compile_definitions(origo-viewer PRIVATE ORIGO_VIEWER_BUILD_CONFIGURATION="$<CONFIG>")
origo_set_msvc_options(origo-viewer)
set_property(TARGET origo-viewer PROPERTY FOLDER "Apps/Viewer")
origo_source_tree(origo-viewer .)

get_target_property(sceneShaders origo_render ORIGO_SHADER_DEPLOY_DIRECTORY)
set(deployCommands)
foreach(program IN ITEMS ClearSceneTable ScatterSceneTable ProbeScene Geometry Composite)
    list(APPEND deployCommands COMMAND "${CMAKE_COMMAND}"
        "-DINPUT=${sceneShaders}/SceneShaders/${program}.orsc"
        "-DOUTPUT=$<TARGET_FILE_DIR:origo-viewer>/shaders/SceneShaders/${program}.orsc"
        -P "${PROJECT_SOURCE_DIR}/cmake/DeployShader.cmake")
endforeach()
add_custom_target(origo-viewer-shaders ${deployCommands} VERBATIM)
set_property(TARGET origo-viewer-shaders PROPERTY FOLDER "Build Infrastructure/Shaders")
add_dependencies(origo-viewer-shaders origo_render-deploy)
add_dependencies(origo-viewer origo-viewer-shaders)
if(ORIGO_ENABLE_D3D12)
    origo_deploy_agility_sdk(origo-viewer)
endif()

if(PROJECT_IS_TOP_LEVEL AND BUILD_TESTING AND NOT CMAKE_CROSSCOMPILING)
    find_package(Python3 3.8 REQUIRED COMPONENTS Interpreter)
    foreach(backend IN ITEMS Vulkan D3D12)
        string(TOUPPER "${backend}" backendUpper)
        if(ORIGO_ENABLE_${backendUpper})
            string(TOLOWER "${backend}" backendName)
            set(testName "origo-viewer-offscreen-${backendName}")
            add_test(NAME ${testName} COMMAND "${Python3_EXECUTABLE}" -B
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_offscreen_check.py"
                --viewer "$<TARGET_FILE:origo-viewer>" --backend "${backendName}")
            set_tests_properties(${testName} PROPERTIES LABELS "gpu;viewer" SKIP_RETURN_CODE 77 TIMEOUT 50)
            set(worldTestName "origo-viewer-world-${backendName}")
            add_test(NAME ${worldTestName} COMMAND "${Python3_EXECUTABLE}" -B
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_offscreen_check.py"
                --viewer "$<TARGET_FILE:origo-viewer>" --backend "${backendName}" --world)
            set_tests_properties(${worldTestName} PROPERTIES LABELS "gpu;viewer"
                SKIP_RETURN_CODE 77 TIMEOUT 50)
            set(captureTestName "origo-viewer-courtyard-capture-${backendName}")
            add_test(NAME ${captureTestName} COMMAND "${Python3_EXECUTABLE}" -B
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_courtyard_capture.py"
                --viewer "$<TARGET_FILE:origo-viewer>" --backend "${backendName}" --offscreen-only)
            set_tests_properties(${captureTestName} PROPERTIES LABELS "gpu;viewer"
                SKIP_RETURN_CODE 77 TIMEOUT 60)
        endif()
    endforeach()
endif()

if(PROJECT_IS_TOP_LEVEL AND BUILD_TESTING AND TARGET origo_rhi_test_support
    AND "spirv_1_6" IN_LIST viewerProfiles AND NOT CMAKE_CROSSCOMPILING)
    add_executable(origo-viewer-window-tests tests/WindowOutputTests.cpp
        Courtyard.cpp SceneShaders.cpp SceneShaders.h ViewerScene.cpp ViewerScene.h
        ViewerError.h WindowOutput.cpp WindowOutput.h)
    target_link_libraries(origo-viewer-window-tests PRIVATE origo::render_session
        origo::imgui_renderer origo_rhi_test_support origo_viewer_geometry)
    origo_set_msvc_options(origo-viewer-window-tests)
    set_property(TARGET origo-viewer-window-tests PROPERTY FOLDER "Tests/Viewer")
    origo_source_tree(origo-viewer-window-tests .)
    add_dependencies(origo-viewer-window-tests origo-viewer-shaders)
    add_test(NAME origo-viewer-window-settlement COMMAND origo-viewer-window-tests
        "$<TARGET_FILE_DIR:origo-viewer>/shaders/SceneShaders")
    add_test(NAME origo-viewer-instance-identity COMMAND origo-viewer-window-tests --instance-identity)
    add_test(NAME origo-viewer-courtyard-assembly COMMAND origo-viewer-window-tests --courtyard-assembly)
    add_test(NAME origo-viewer-courtyard-animation COMMAND origo-viewer-window-tests --courtyard-animation)
    set_tests_properties(origo-viewer-window-settlement origo-viewer-instance-identity
        origo-viewer-courtyard-assembly origo-viewer-courtyard-animation
        PROPERTIES LABELS "viewer" TIMEOUT 15)
else()
    origo_exclude_sources(tests/WindowOutputTests.cpp)
endif()

if(WIN32 AND PROJECT_IS_TOP_LEVEL AND BUILD_TESTING AND NOT CMAKE_CROSSCOMPILING)
    add_executable(origo-viewer-window-input-tests)
    target_sources(origo-viewer-window-input-tests PRIVATE tests/win32/WindowInputTests.cpp)
    target_link_libraries(origo-viewer-window-input-tests PRIVATE
        origo::platform origo::imgui_renderer origo::render_session user32)
    origo_set_msvc_options(origo-viewer-window-input-tests)
    set_property(TARGET origo-viewer-window-input-tests PROPERTY FOLDER "Tests/Viewer")
    origo_source_tree(origo-viewer-window-input-tests .)
    add_test(NAME origo-viewer-window-wheel-input COMMAND origo-viewer-window-input-tests)
    set_tests_properties(origo-viewer-window-wheel-input PROPERTIES LABELS "viewer" TIMEOUT 15)
else()
    origo_exclude_sources(tests/win32/WindowInputTests.cpp)
endif()
