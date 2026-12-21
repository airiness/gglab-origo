set(origoRoot "${CMAKE_CURRENT_SOURCE_DIR}/../..")
include("${origoRoot}/cmake/Json.cmake")
include("${origoRoot}/cmake/Slang.cmake")
get_property(slangLibrary TARGET origo_slang_compiler PROPERTY IMPORTED_LOCATION)
set(compilerComponents "${slangLibrary}")
get_property(shaderProfiles TARGET origo_shader PROPERTY ORIGO_SHADER_PROFILES)
if("spirv_1_6" IN_LIST shaderProfiles)
    list(APPEND compilerComponents "${ORIGO_SLANG_SPIRV_OPTIMIZER}")
endif()
if("sm_6_6" IN_LIST shaderProfiles)
    include("${origoRoot}/cmake/Dxc.cmake")
    list(APPEND compilerComponents "${ORIGO_DXC_BIN}/dxcompiler.dll" "${ORIGO_DXC_BIN}/dxil.dll")
endif()

add_library(origo_shader_manifest STATIC Manifest.cpp Manifest.h)
origo_set_msvc_options(origo_shader_manifest)
target_compile_features(origo_shader_manifest PUBLIC cxx_std_23)
target_link_libraries(origo_shader_manifest PRIVATE origo::core nlohmann_json::nlohmann_json)
origo_source_tree(origo_shader_manifest .)
set_property(TARGET origo_shader_manifest PROPERTY FOLDER "Tools")

add_executable(origo-shaderc
    BindlessLayout.cpp
    BindlessLayout.h
    BindlessResources.cpp
    BindlessResources.h
    ContainerFiles.cpp
    ContainerFiles.h
    Main.cpp
    PathEncoding.h
    ProgramArtifacts.cpp
    ProgramArtifacts.h
    ShaderCompiler.cpp
    ShaderCompiler.h
    SharedLayout.cpp
    SharedLayout.h
    SharedLayoutAssertions.cpp
    SpirvDebugInfo.cpp
    SpirvDebugInfo.h
)
if(WIN32)
    origo_enable_platform_process()
    origo_enable_platform_file_version()
    target_sources(origo-shaderc PRIVATE CompilerLibraries.cpp CompilerLibraries.h)
    target_link_libraries(origo-shaderc PRIVATE origo::platform_file_version origo::platform_process)
endif()
origo_set_msvc_options(origo-shaderc)
origo_configure_shader_versions(origo-shaderc)
target_compile_features(origo-shaderc PRIVATE cxx_std_23)
target_compile_definitions(origo-shaderc PRIVATE ORIGO_SLANG_VERSION="${ORIGO_SLANG_VERSION}")
target_link_libraries(origo-shaderc PRIVATE
    origo_slang_compiler origo::core origo::shader origo_shader_manifest)
set_property(TARGET origo-shaderc PROPERTY FOLDER "Tools")
origo_source_tree(origo-shaderc .)

add_custom_target(origo-shaderc-components
    COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:origo-shaderc>"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        ${compilerComponents} "$<TARGET_FILE_DIR:origo-shaderc>"
    DEPENDS ${compilerComponents}
    VERBATIM
)
add_dependencies(origo-shaderc origo-shaderc-components)
set_property(TARGET origo-shaderc-components PROPERTY FOLDER "Build Infrastructure/Shaders")
set_property(TARGET origo-shaderc PROPERTY ORIGO_SHADERC_COMPONENTS "${compilerComponents}")

get_property(origoTopLevel TARGET origo_shader PROPERTY ORIGO_IS_TOP_LEVEL)
if(origoTopLevel AND BUILD_TESTING)
    add_executable(origo-shader-manifest-tests tests/ManifestTests.cpp)
    target_include_directories(origo-shader-manifest-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
    target_link_libraries(origo-shader-manifest-tests PRIVATE origo::core origo_shader_manifest)
    origo_set_msvc_options(origo-shader-manifest-tests)
    origo_source_tree(origo-shader-manifest-tests tests)
    set_property(TARGET origo-shader-manifest-tests PROPERTY FOLDER "Tests/Shader")
    add_test(NAME origo-shader-manifest COMMAND origo-shader-manifest-tests)
    set_tests_properties(origo-shader-manifest PROPERTIES LABELS core)
else()
    origo_exclude_sources(tests/ManifestTests.cpp)
endif()
