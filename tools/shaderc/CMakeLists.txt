include("${PROJECT_SOURCE_DIR}/cmake/Json.cmake")

add_library(origo_shader_manifest STATIC Manifest.cpp Manifest.h)
origo_set_msvc_options(origo_shader_manifest)
target_compile_features(origo_shader_manifest PUBLIC cxx_std_23)
target_link_libraries(origo_shader_manifest PRIVATE nlohmann_json::nlohmann_json)
origo_source_tree(origo_shader_manifest .)
set_property(TARGET origo_shader_manifest PROPERTY FOLDER "Tools")

add_executable(origo-shaderc
    ContainerFiles.cpp
    ContainerFiles.h
    Main.cpp
    SharedLayout.cpp
    SharedLayout.h
)
if(WIN32)
    target_sources(origo-shaderc PRIVATE DxcVersion.cpp DxcVersion.h)
    target_link_libraries(origo-shaderc PRIVATE version)
endif()
origo_set_msvc_options(origo-shaderc)
target_compile_features(origo-shaderc PRIVATE cxx_std_23)
target_compile_definitions(origo-shaderc PRIVATE ORIGO_SLANG_VERSION="${ORIGO_SLANG_VERSION}")
target_include_directories(origo-shaderc PRIVATE "${PROJECT_SOURCE_DIR}/src/shader")
target_link_libraries(origo-shaderc PRIVATE origo_slang_compiler origo::shader origo_shader_manifest)
set_property(TARGET origo-shaderc PROPERTY FOLDER "Tools")
origo_source_tree(origo-shaderc .)

add_custom_command(TARGET origo-shaderc POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "$<TARGET_FILE:origo_slang_compiler>" "${ORIGO_SLANG_SPIRV_OPTIMIZER}"
        "$<TARGET_FILE_DIR:origo-shaderc>"
    VERBATIM
)

if(BUILD_TESTING)
    add_executable(origo-shader-manifest-tests tests/ManifestTests.cpp)
    target_include_directories(origo-shader-manifest-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
    target_link_libraries(origo-shader-manifest-tests PRIVATE origo_shader_manifest)
    origo_set_msvc_options(origo-shader-manifest-tests)
    origo_source_tree(origo-shader-manifest-tests tests)
    set_property(TARGET origo-shader-manifest-tests PROPERTY FOLDER "Tests")
    add_test(NAME origo-shader-manifest COMMAND origo-shader-manifest-tests)
else()
    origo_exclude_sources(tests/ManifestTests.cpp)
endif()
