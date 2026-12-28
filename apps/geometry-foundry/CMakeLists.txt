add_library(origo-foundry-simulation STATIC World.h World.cpp Replay.h Replay.cpp)
target_link_libraries(origo-foundry-simulation PUBLIC origo::math)
origo_set_msvc_options(origo-foundry-simulation)
set_property(TARGET origo-foundry-simulation PROPERTY FOLDER "Apps/Geometry Foundry")
origo_source_tree(origo-foundry-simulation .)

add_executable(origo-foundry-replay Main.cpp
    recipes/one-tick-lifetime.txt recipes/last-slot.txt recipes/rain.txt)
target_link_libraries(origo-foundry-replay PRIVATE origo-foundry-simulation origo::geometry)
origo_set_msvc_options(origo-foundry-replay)
set_property(TARGET origo-foundry-replay PROPERTY FOLDER "Apps/Geometry Foundry")
origo_source_tree(origo-foundry-replay .)

if(PROJECT_IS_TOP_LEVEL AND BUILD_TESTING)
    add_executable(origo-foundry-tests tests/SimulationTests.cpp tests/Reference.cpp tests/Reference.h
        tests/CheckReplayFiles.cmake)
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
    add_test(NAME origo-foundry-replay COMMAND origo-foundry-replay
        "${CMAKE_CURRENT_SOURCE_DIR}/recipes/last-slot.txt")
    add_test(NAME origo-foundry-replay-files COMMAND "${CMAKE_COMMAND}"
        "-DREPLAY=$<TARGET_FILE:origo-foundry-replay>" "-DTESTS=$<TARGET_FILE:origo-foundry-tests>"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/CheckReplayFiles.cmake")
    set_tests_properties(origo-foundry-replay-files PROPERTIES LABELS core)
    set_tests_properties(origo-foundry-replay PROPERTIES LABELS core
        PASS_REGULAR_EXPRESSION "ticks 122 births 1025 rejected 0 deaths 1 live 1024 sections 6144")
else()
    origo_exclude_sources(tests/SimulationTests.cpp tests/Reference.cpp tests/Reference.h)
endif()
