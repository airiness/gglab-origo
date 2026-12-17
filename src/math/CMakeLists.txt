include("${PROJECT_SOURCE_DIR}/cmake/MathDependencies.cmake")

add_library(origo_math INTERFACE)
add_library(origo::math ALIAS origo_math)
target_sources(origo_math PUBLIC
    FILE_SET HEADERS
    BASE_DIRS include
    FILES include/origo/math/Math.h
)
target_link_libraries(origo_math INTERFACE origo::core)
target_include_directories(origo_math SYSTEM INTERFACE "$<BUILD_INTERFACE:${origo_glm_SOURCE_DIR}>")
origo_source_tree(origo_math .)

if(PROJECT_IS_TOP_LEVEL AND BUILD_TESTING)
    add_executable(origo-math-tests tests/MathTests.cpp)
    target_link_libraries(origo-math-tests PRIVATE origo::math)
    origo_set_msvc_options(origo-math-tests)
    set_property(TARGET origo-math-tests PROPERTY FOLDER "Tests/Math")
    origo_source_tree(origo-math-tests .)
    add_test(NAME origo-math COMMAND origo-math-tests)
    set_tests_properties(origo-math PROPERTIES LABELS core)
else()
    origo_exclude_sources(tests/MathTests.cpp)
endif()
