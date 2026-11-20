cmake_minimum_required(VERSION 3.24)
project(Origo LANGUAGES CXX)

find_package(Vulkan 1.4 REQUIRED)

function(origo_set_msvc_options target)
    if(CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
        target_compile_options(${target} PRIVATE /W4 /utf-8 /Zc:__cplusplus)
        set_property(TARGET ${target} PROPERTY COMPILE_WARNING_AS_ERROR ON)
    endif()
endfunction()

add_library(origo_core INTERFACE)
add_library(origo::core ALIAS origo_core)
target_sources(origo_core PUBLIC
    FILE_SET HEADERS
    BASE_DIRS src/core/include
    FILES src/core/include/origo/core/DevAssert.h
)
target_compile_definitions(origo_core INTERFACE "ORIGO_DEVELOPMENT_BUILD=$<CONFIG:Debug,Develop>")

add_library(origo_rhi STATIC
    src/rhi/vulkan/EnumerateAdapters.cpp
    src/rhi/vulkan/OffscreenDevice.cpp
    src/rhi/vulkan/OffscreenTarget.cpp
    src/rhi/vulkan/OffscreenTarget.h
    src/rhi/vulkan/VulkanAdapters.h
    src/rhi/vulkan/VulkanGraphics.cpp
    src/rhi/vulkan/VulkanGraphics.h
)
add_library(origo::rhi ALIAS origo_rhi)
origo_set_msvc_options(origo_rhi)
target_compile_features(origo_rhi PUBLIC cxx_std_20)
target_sources(origo_rhi PUBLIC
    FILE_SET HEADERS
    BASE_DIRS src/rhi/include
    FILES
        src/rhi/include/origo/rhi/AdapterInfo.h
        src/rhi/include/origo/rhi/OffscreenDevice.h
)
target_link_libraries(origo_rhi PRIVATE origo::core Vulkan::Vulkan)
if(WIN32)
    target_sources(origo_rhi PRIVATE
        src/rhi/vulkan/Swapchain.cpp
        src/rhi/vulkan/Swapchain.h
        src/rhi/vulkan/WindowDevice.cpp
    )
    target_sources(origo_rhi PUBLIC
        FILE_SET HEADERS FILES src/rhi/include/origo/rhi/WindowDevice.h
    )
endif()

option(ORIGO_BUILD_SANDBOX "Build the Origo sandbox application" ${PROJECT_IS_TOP_LEVEL})
if(ORIGO_BUILD_SANDBOX)
    if(NOT TARGET nlohmann_json::nlohmann_json)
        include(FetchContent)
        FetchContent_Declare(nlohmann_json
            URL https://github.com/nlohmann/json/releases/download/v3.12.0/json.tar.xz
            URL_HASH SHA256=42f6e95cad6ec532fd372391373363b62a14af6d771056dbfc86160e6dfff7aa
        )
        FetchContent_MakeAvailable(nlohmann_json)
    endif()

    add_executable(origo-sandbox
        apps/sandbox/Main.cpp
        apps/sandbox/ClearCapture.cpp
        apps/sandbox/CommandLine.cpp
    )
    target_compile_definitions(origo-sandbox PRIVATE ORIGO_BUILD_CONFIGURATION="$<CONFIG>")
    origo_set_msvc_options(origo-sandbox)
    target_link_libraries(origo-sandbox PRIVATE origo::core origo::rhi nlohmann_json::nlohmann_json)
    if(WIN32)
        target_sources(origo-sandbox PRIVATE
            apps/sandbox/WindowHost.cpp
            apps/sandbox/WindowHostSupport.h
            apps/sandbox/tests/WindowTests.cpp
            apps/sandbox/tests/WindowTests.h
        )
        target_link_libraries(origo-sandbox PRIVATE user32)
    endif()
    set_property(DIRECTORY PROPERTY VS_STARTUP_PROJECT origo-sandbox)
    set_property(TARGET origo-sandbox PROPERTY VS_DEBUGGER_COMMAND_ARGUMENTS "--list-adapters")
endif()
