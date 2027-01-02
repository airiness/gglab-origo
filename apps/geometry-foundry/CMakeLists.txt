add_library(origo-foundry-simulation STATIC World.h World.cpp Replay.h Replay.cpp)
target_link_libraries(origo-foundry-simulation PUBLIC origo::math)
origo_set_msvc_options(origo-foundry-simulation)
set_property(TARGET origo-foundry-simulation PROPERTY FOLDER "Apps/Geometry Foundry")
origo_source_tree(origo-foundry-simulation .)

add_executable(origo-foundry-replay Main.cpp
    recipes/one-tick-lifetime.txt recipes/last-slot.txt recipes/rain.txt recipes/two-cubes.txt
    recipes/empty.txt recipes/outside.txt recipes/ten-cubes.txt recipes/constant-work.txt)
target_link_libraries(origo-foundry-replay PRIVATE origo-foundry-simulation origo::geometry)
origo_set_msvc_options(origo-foundry-replay)
set_property(TARGET origo-foundry-replay PROPERTY FOLDER "Apps/Geometry Foundry")
origo_source_tree(origo-foundry-replay .)
set(stormSources window/Storm.cpp window/Storm.h window/StormScene.cpp window/StormUi.cpp
    window/Win32Storm.cpp window/Pressure.cpp window/PressureUi.cpp window/Pressure.h
    window/Frustum.h window/Frustum.cpp window/FrustumUi.cpp
    window/Study.h window/Study.cpp window/StudyUi.cpp)
set(studyCapture window/Win32StudyPipe.cpp window/StudyPipe.h)
set(entryHeader include/origo/geometry-foundry/Run.h)
if(ORIGO_BUILD_FOUNDRY_WINDOW)
    include("${PROJECT_SOURCE_DIR}/cmake/Json.cmake")
    add_library(origo-foundry-window STATIC)
    target_sources(origo-foundry-window PUBLIC FILE_SET HEADERS BASE_DIRS include FILES ${entryHeader}
        PRIVATE ${stormSources})
    target_link_libraries(origo-foundry-window PUBLIC origo::app_entry PRIVATE origo-foundry-simulation
        origo::geometry origo::render_session origo::app_imgui origo::window_submission
        nlohmann_json::nlohmann_json bcrypt)
    if(ORIGO_BUILD_CAPTURE AND ORIGO_BUILD_CAPTURE_IO AND "graph_capture" IN_LIST ORIGO_APP_COMPONENTS)
        target_sources(origo-foundry-window PRIVATE Archive.h Archive.cpp ${studyCapture})
        target_link_libraries(origo-foundry-window PRIVATE origo::graph_capture origo::capture_io advapi32)
        target_compile_definitions(origo-foundry-window PRIVATE ORIGO_FOUNDRY_CAPTURE=1)
    else()
        target_compile_definitions(origo-foundry-window PRIVATE ORIGO_FOUNDRY_CAPTURE=0)
        origo_exclude_sources(${studyCapture})
    endif()
    target_include_directories(origo-foundry-window PRIVATE .)
    origo_set_msvc_options(origo-foundry-window)
    origo_source_tree(origo-foundry-window .)
    add_executable(origo-foundry window/Main.cpp DeployWork.cmake
        tools/compare_storm.py tools/pressure_window.py tests/storm_cases.py tests/check_storm.py
        tests/check_window_pressure.py tools/frustum_window.py tools/frustum_reference.py tests/frustum_cases.py
        tests/check_frustum.py tools/study_access.py tools/study_reference.py tools/constant_work.py
        tests/constant_cases.py tests/check_study.py)
    if(PROJECT_IS_TOP_LEVEL AND BUILD_TESTING)
        find_package(Python3 3.8 REQUIRED COMPONENTS Interpreter)
        get_property(pressureProfiles TARGET origo::shader PROPERTY ORIGO_SHADER_PROFILES)
        add_test(NAME origo-foundry-constant-work COMMAND "${Python3_EXECUTABLE}" -I -B -S
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/constant_cases.py")
        set_tests_properties(origo-foundry-constant-work PROPERTIES LABELS core)
        foreach(scope core extended)
            add_test(NAME origo-foundry-frustum-${scope} COMMAND "${Python3_EXECUTABLE}" -I -B -S
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/frustum_cases.py" ${scope})
            set_tests_properties(origo-foundry-frustum-${scope} PROPERTIES LABELS ${scope})
        endforeach()
    endif()
    target_link_libraries(origo-foundry PRIVATE origo-foundry-window)
    set_target_properties(origo-foundry origo-foundry-window PROPERTIES FOLDER "Apps/Geometry Foundry")
    origo_set_msvc_options(origo-foundry)
    origo_source_tree(origo-foundry .)
    if(ORIGO_ENABLE_D3D12)
        origo_deploy_agility_sdk(origo-foundry)
    endif()
    origo_deploy_scene_raster(origo-foundry)
    origo_deploy_imgui(origo-foundry)
    get_property(meshPrograms TARGET origo::render_session PROPERTY ORIGO_SCENE_MESH_PROGRAMS)
    get_property(rasterPrograms TARGET origo::render_session PROPERTY ORIGO_SCENE_RASTER_PROGRAMS)
    get_property(digests TARGET origo::render PROPERTY ORIGO_SHADER_DIGEST_DIRECTORY)
    get_property(root TARGET origo::render PROPERTY ORIGO_SHADER_GENERATED_DIRECTORY)
    if(NOT digests OR NOT meshPrograms OR NOT rasterPrograms)
        message(FATAL_ERROR "Foundry Mesh requires producer digests and both scene program lists")
    endif()
    set(directory "${CMAKE_CURRENT_BINARY_DIR}/storm-work/$<CONFIG>")
    set(manifest "${directory}/FoundryWorkPrograms.h")
    target_include_directories(origo-foundry-window PRIVATE "${directory}"
        "${CMAKE_CURRENT_BINARY_DIR}/origo-foundry-imgui/$<CONFIG>"
        "${CMAKE_CURRENT_BINARY_DIR}/origo-foundry-raster/$<CONFIG>")
    add_custom_target(origo-foundry-work
        COMMAND "${CMAKE_COMMAND}" "-DSOURCE=${root}/SceneShaders"
            "-DDESTINATION=$<TARGET_FILE_DIR:origo-foundry>/SceneShaders" "-DMANIFEST=${manifest}"
            "-DMESH_PROGRAMS=${meshPrograms}" "-DRASTER_PROGRAMS=${rasterPrograms}"
            "-DDIGESTS=${digests}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/DeployWork.cmake"
        BYPRODUCTS "${manifest}" VERBATIM)
    add_dependencies(origo-foundry-work origo_render-bytecode origo-foundry-scene-raster)
    add_dependencies(origo-foundry-window origo-foundry-work origo-foundry-imgui
        origo-foundry-scene-raster)
else()
    origo_exclude_sources(${studyCapture} ${stormSources} ${entryHeader} window/Main.cpp)
endif()

if(TARGET origo-foundry-window AND PROJECT_IS_TOP_LEVEL AND BUILD_TESTING AND
   TARGET origo_rhi_test_support AND Python3_Interpreter_FOUND AND NOT CMAKE_CROSSCOMPILING AND
   ORIGO_ENABLE_VULKAN AND "spirv_1_6" IN_LIST pressureProfiles)
    set(pressureTest origo-foundry-pressure-record)
    add_executable(${pressureTest} tests/PressureReplay.cpp tests/pressure_replay_cases.py)
    target_include_directories(${pressureTest} PRIVATE .)
    target_link_libraries(${pressureTest} PRIVATE origo-foundry-window origo-foundry-simulation
        origo::geometry origo::render_session origo::app_imgui origo::window_submission
        nlohmann_json::nlohmann_json origo_rhi_test_support)
    if(ORIGO_BUILD_CAPTURE AND ORIGO_BUILD_CAPTURE_IO AND "graph_capture" IN_LIST ORIGO_APP_COMPONENTS)
        target_compile_definitions(${pressureTest} PRIVATE ORIGO_FOUNDRY_CAPTURE=1)
        target_link_libraries(${pressureTest} PRIVATE origo::graph_capture origo::capture_io)
    else()
        target_compile_definitions(${pressureTest} PRIVATE ORIGO_FOUNDRY_CAPTURE=0)
    endif()
    add_dependencies(${pressureTest} origo-foundry)
    set_property(TARGET ${pressureTest} PROPERTY FOLDER "Tests/Geometry Foundry")
    origo_set_msvc_options(${pressureTest})
    origo_source_tree(${pressureTest} .)
    add_test(NAME origo-foundry-pressure-replay COMMAND "${Python3_EXECUTABLE}" -I -B -S
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/pressure_replay_cases.py" "$<TARGET_FILE:${pressureTest}>"
        "$<TARGET_FILE_DIR:origo-foundry>")
    set_tests_properties(origo-foundry-pressure-replay PROPERTIES LABELS core)
else()
    origo_exclude_sources(tests/PressureReplay.cpp)
endif()

if(PROJECT_IS_TOP_LEVEL AND BUILD_TESTING)
    add_executable(origo-foundry-tests tests/SimulationTests.cpp tests/Reference.cpp tests/Reference.h
        tests/CheckReplayFiles.cmake tests/CheckRecording.cmake
        tests/visibility_reference.py tests/visibility_cases.py
        tests/mesh_consumption.py tests/mesh_consumption_cases.py)
    target_link_libraries(origo-foundry-tests PRIVATE origo-foundry-simulation)
    target_include_directories(origo-foundry-tests PRIVATE .)
    origo_set_msvc_options(origo-foundry-tests)
    set_property(TARGET origo-foundry-tests PROPERTY FOLDER "Tests/Geometry Foundry")
    origo_source_tree(origo-foundry-tests .)

    add_test(NAME origo-foundry-simulation COMMAND origo-foundry-tests)
    add_test(NAME origo-foundry-turnover COMMAND origo-foundry-tests --turnover)
    set_tests_properties(origo-foundry-simulation origo-foundry-turnover
        PROPERTIES WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/recipes")
    set_tests_properties(origo-foundry-simulation PROPERTIES LABELS core)
    set_tests_properties(origo-foundry-turnover PROPERTIES LABELS extended)
    find_package(Python3 3.8 QUIET COMPONENTS Interpreter)
    if(Python3_Interpreter_FOUND)
        add_test(NAME origo-foundry-visibility COMMAND "${Python3_EXECUTABLE}" -I -B -S
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/visibility_cases.py")
        add_test(NAME origo-foundry-mesh-consumption COMMAND "${Python3_EXECUTABLE}" -I -B -S
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/mesh_consumption_cases.py")
        set_tests_properties(origo-foundry-visibility origo-foundry-mesh-consumption
            PROPERTIES LABELS core)
    else()
        message(STATUS "Foundry visibility and Mesh references omitted (requires Python 3.8+)")
    endif()
    add_test(NAME origo-foundry-replay COMMAND origo-foundry-replay
        "${CMAKE_CURRENT_SOURCE_DIR}/recipes/last-slot.txt")
    add_test(NAME origo-foundry-replay-files COMMAND "${CMAKE_COMMAND}"
        "-DREPLAY=$<TARGET_FILE:origo-foundry-replay>" "-DTESTS=$<TARGET_FILE:origo-foundry-tests>"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/CheckReplayFiles.cmake")
    add_test(NAME origo-foundry-recording COMMAND "${CMAKE_COMMAND}"
        "-DREPLAY=$<TARGET_FILE:origo-foundry-replay>"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/CheckRecording.cmake")
    set_tests_properties(origo-foundry-replay-files origo-foundry-recording PROPERTIES LABELS core)
    set_tests_properties(origo-foundry-replay PROPERTIES LABELS core
        PASS_REGULAR_EXPRESSION "ticks 122 births 1025 rejected 0 deaths 1 live 1024 sections 6144")
else()
    origo_exclude_sources(tests/SimulationTests.cpp tests/Reference.cpp tests/Reference.h)
endif()

set(offscreenSources Offscreen.cpp Offscreen.h SceneAdapter.cpp SceneAdapter.h
    Submission.h Output.cpp Output.h Win32Offscreen.h Win32Offscreen.cpp)
if(WIN32 AND TARGET origo::render_session AND "app_entry" IN_LIST ORIGO_APP_COMPONENTS)
    include("${PROJECT_SOURCE_DIR}/cmake/Json.cmake")
    set(host origo-foundry-offscreen)
    add_executable(${host} ${offscreenSources} tools/check_offscreen.py tools/check_pressure.py)
    target_link_libraries(${host} PRIVATE origo-foundry-simulation origo::geometry
        origo::render_session origo::app_entry origo::shader nlohmann_json::nlohmann_json bcrypt)
    set_target_properties(${host} PROPERTIES FOLDER "Apps/Geometry Foundry"
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/bin/$<CONFIG>")
    origo_set_msvc_options(${host})
    if(ORIGO_ENABLE_D3D12)
        origo_deploy_agility_sdk(${host})
    endif()
    origo_deploy_scene_raster(${host})
    target_sources(${host} PRIVATE DeployWork.cmake)
    get_property(meshPrograms TARGET origo::render_session PROPERTY ORIGO_SCENE_MESH_PROGRAMS)
    get_property(rasterPrograms TARGET origo::render_session PROPERTY ORIGO_SCENE_RASTER_PROGRAMS)
    get_property(digests TARGET origo::render PROPERTY ORIGO_SHADER_DIGEST_DIRECTORY)
    get_property(root TARGET origo::render PROPERTY ORIGO_SHADER_GENERATED_DIRECTORY)
    if(NOT digests OR NOT meshPrograms OR NOT rasterPrograms)
        message(FATAL_ERROR "Foundry Mesh requires producer digests and both scene program lists")
    endif()
    set(directory "${CMAKE_CURRENT_BINARY_DIR}/work/$<CONFIG>")
    set(manifest "${directory}/FoundryWorkPrograms.h")
    target_include_directories(${host} PRIVATE "${directory}")
    add_custom_target(${host}-work
        COMMAND "${CMAKE_COMMAND}" "-DSOURCE=${root}/SceneShaders"
            "-DDESTINATION=$<TARGET_FILE_DIR:${host}>/SceneShaders" "-DMANIFEST=${manifest}"
            "-DMESH_PROGRAMS=${meshPrograms}" "-DRASTER_PROGRAMS=${rasterPrograms}"
            "-DDIGESTS=${digests}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/DeployWork.cmake"
        BYPRODUCTS "${manifest}" VERBATIM)
    add_dependencies(${host}-work origo_render-bytecode ${host}-scene-raster)
    add_dependencies(${host} ${host}-work)
    if(ORIGO_BUILD_CAPTURE AND ORIGO_BUILD_CAPTURE_IO AND "graph_capture" IN_LIST ORIGO_APP_COMPONENTS)
        target_sources(${host} PRIVATE Archive.cpp Archive.h)
        target_link_libraries(${host} PRIVATE origo::graph_capture origo::capture_io)
        target_compile_definitions(${host} PRIVATE ORIGO_FOUNDRY_CAPTURE=1)
    else()
        target_compile_definitions(${host} PRIVATE ORIGO_FOUNDRY_CAPTURE=0)
        origo_exclude_sources(Archive.cpp Archive.h)
    endif()
    origo_source_tree(${host} .)
else()
    origo_exclude_sources(${offscreenSources} Archive.cpp Archive.h)
endif()

if(TARGET origo-foundry-offscreen AND PROJECT_IS_TOP_LEVEL AND BUILD_TESTING)
    find_package(Python3 3.8 REQUIRED COMPONENTS Interpreter)
    add_executable(origo-foundry-submission-tests tests/SubmissionTests.cpp tests/check_damage.py
        tests/check_attempts.py tests/pressure_cases.py tests/draw_reference.py)
    target_include_directories(origo-foundry-submission-tests PRIVATE .)
    target_link_libraries(origo-foundry-submission-tests PRIVATE origo::render_session)
    origo_set_msvc_options(origo-foundry-submission-tests)
    set_property(TARGET origo-foundry-submission-tests PROPERTY FOLDER "Tests/Geometry Foundry")
    origo_source_tree(origo-foundry-submission-tests .)
    add_test(NAME origo-foundry-submission COMMAND origo-foundry-submission-tests)
    add_test(NAME origo-foundry-attempts COMMAND "${Python3_EXECUTABLE}" -I -B -S
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_attempts.py")
    add_test(NAME origo-foundry-pressure COMMAND "${Python3_EXECUTABLE}" -I -B -S
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/pressure_cases.py")
    set_tests_properties(origo-foundry-submission origo-foundry-attempts origo-foundry-pressure
        PROPERTIES LABELS core)
    get_property(profiles TARGET origo::shader PROPERTY ORIGO_SHADER_PROFILES)
    if(TARGET origo_rhi_test_support AND NOT CMAKE_CROSSCOMPILING AND
       "spirv_1_6" IN_LIST profiles AND ORIGO_BUILD_CAPTURE AND ORIGO_BUILD_CAPTURE_IO AND
       "graph_capture" IN_LIST ORIGO_APP_COMPONENTS)
        set(record origo-foundry-mesh-record)
        add_executable(${record} tests/MeshReplay.cpp tests/mesh_replay.py tests/mesh_replay_cases.py
            tests/mesh_reader.py tests/mesh_submission.py tests/mesh_submission_cases.py
            tests/mesh_backend.py
            Offscreen.cpp Offscreen.h Win32Offscreen.h Archive.cpp Archive.h
            Output.cpp Output.h SceneAdapter.cpp SceneAdapter.h Submission.h)
        target_include_directories(${record} PRIVATE . "${directory}"
            "${CMAKE_CURRENT_BINARY_DIR}/origo-foundry-offscreen-raster/$<CONFIG>")
        target_link_libraries(${record} PRIVATE origo-foundry-simulation origo::geometry
            origo::render_session origo::app_entry origo::shader origo::graph_capture
            origo::capture_io origo_rhi_test_support nlohmann_json::nlohmann_json bcrypt)
        target_compile_definitions(${record} PRIVATE ORIGO_FOUNDRY_CAPTURE=1)
        set_property(TARGET ${record} PROPERTY FOLDER "Tests/Geometry Foundry")
        add_dependencies(${record} origo-foundry-offscreen origo-capture-reader)
        origo_set_msvc_options(${record})
        origo_source_tree(${record} .)
        add_test(NAME origo-foundry-mesh-replay COMMAND "${Python3_EXECUTABLE}" -I -B -S
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/mesh_replay_cases.py" "$<TARGET_FILE:${record}>"
            "$<TARGET_FILE_DIR:origo-foundry-offscreen>/SceneShaders"
            "${PROJECT_BINARY_DIR}/capture-reader.pyz")
        set_tests_properties(origo-foundry-mesh-replay PROPERTIES LABELS core)
    else()
        origo_exclude_sources(tests/MeshReplay.cpp)
    endif()
    if(TARGET origo::profiling AND ORIGO_ENABLE_PROFILING AND ORIGO_BUILD_CAPTURE AND
       ORIGO_BUILD_CAPTURE_IO AND "graph_capture" IN_LIST ORIGO_APP_COMPONENTS)
        # Share the manifests and runtime directory of the no-UI host.
        set(cycle origo-foundry-cycle)
        add_executable(${cycle} tests/Qualification.cpp tests/Cycle.cpp tests/Cycle.h
            tests/qualification.py tests/qualification_cases.py
            Offscreen.h Output.cpp Output.h SceneAdapter.cpp SceneAdapter.h Win32Offscreen.h)
        target_include_directories(${cycle} PRIVATE . "${directory}"
            "${CMAKE_CURRENT_BINARY_DIR}/origo-foundry-offscreen-raster/$<CONFIG>")
        target_link_libraries(${cycle} PRIVATE origo-foundry-simulation origo::geometry
            origo::render_session origo::app_entry origo::shader origo::profiling
            nlohmann_json::nlohmann_json bcrypt)
        target_compile_definitions(${cycle} PRIVATE ORIGO_FOUNDRY_CAPTURE=1)
        set_target_properties(${cycle} PROPERTIES FOLDER "Tests/Geometry Foundry"
            RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/bin/$<CONFIG>")
        add_dependencies(${cycle} origo-foundry-offscreen)
        origo_set_msvc_options(${cycle})
        origo_source_tree(${cycle} .)
        add_test(NAME origo-foundry-qualification COMMAND "${Python3_EXECUTABLE}" -I -B -S
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/qualification_cases.py")
        set_tests_properties(origo-foundry-qualification PROPERTIES LABELS core)
    else()
        origo_exclude_sources(tests/Qualification.cpp tests/Cycle.cpp tests/Cycle.h)
    endif()
else()
    origo_exclude_sources(tests/MeshReplay.cpp tests/SubmissionTests.cpp tests/Qualification.cpp tests/Cycle.cpp tests/Cycle.h)
endif()
