cmake_minimum_required(VERSION 3.24)
project(AgilityConsumer LANGUAGES CXX)
enable_testing()

set(ORIGO_SOURCE_DIR "" CACHE PATH "Origo source checkout")
if(NOT WIN32 OR NOT IS_ABSOLUTE "${ORIGO_SOURCE_DIR}")
    message(FATAL_ERROR "Use Windows and set ORIGO_SOURCE_DIR to an absolute Origo source path")
endif()

set(BUILD_TESTING OFF)
set(ORIGO_BUILD_VIEWER OFF)
set(ORIGO_BUILD_HUB OFF)
set(ORIGO_ENABLE_VULKAN OFF)
set(ORIGO_ENABLE_D3D12 ON)
add_subdirectory("${ORIGO_SOURCE_DIR}" origo EXCLUDE_FROM_ALL)

foreach(target IN ITEMS client peer separate)
    add_executable(${target} Main.cpp)
    target_link_libraries(${target} PRIVATE origo::rhi)
    origo_deploy_agility_sdk(${target})
    origo_source_tree(${target} .)
    add_test(NAME ${target} COMMAND ${target} "$<BOOL:${ORIGO_DEPLOY_D3D12_DEBUG_LAYER}>")
    set_tests_properties(${target} PROPERTIES WORKING_DIRECTORY "$<TARGET_FILE_DIR:${target}>")
endforeach()

# Set this after deployment registration to exercise the final target directory.
set_property(TARGET separate PROPERTY RUNTIME_OUTPUT_DIRECTORY "other runtime/$<CONFIG>")
