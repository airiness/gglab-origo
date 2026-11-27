set(runDirectory "${CMAKE_CURRENT_BINARY_DIR}/run/$<CONFIG>")

add_executable(origo-shader-sample
    Main.cpp
    shaders/SharedLayout.h
    shaders/sample_boost.slangh
    shaders/sample_value.slang
    shaders/sample_constants.slangh
)
target_compile_features(origo-shader-sample PRIVATE cxx_std_20)
get_property(shaderProfiles TARGET origo_shader PROPERTY ORIGO_SHADER_PROFILES)
target_compile_definitions(origo-shader-sample PRIVATE
    "ORIGO_SHADER_SAMPLE_SPIRV=$<IN_LIST:spirv_1_6,${shaderProfiles}>"
    "ORIGO_SHADER_SAMPLE_DXIL=$<IN_LIST:sm_6_6,${shaderProfiles}>"
)
target_link_libraries(origo-shader-sample PRIVATE origo::shader)
origo_set_msvc_options(origo-shader-sample)
set_target_properties(origo-shader-sample PROPERTIES
    FOLDER "Apps"
    RUNTIME_OUTPUT_DIRECTORY "${runDirectory}"
)
foreach(config IN LISTS CMAKE_CONFIGURATION_TYPES)
    string(TOUPPER "${config}" configUpper)
    set_property(TARGET origo-shader-sample PROPERTY "RUNTIME_OUTPUT_DIRECTORY_${configUpper}"
        "${runDirectory}")
endforeach()
origo_add_shaders(origo-shader-sample MANIFEST shaders/programs.json
    DEPLOY_DIRECTORY "${runDirectory}/shaders")
origo_exclude_sources(tests/consumer/Reader.cpp tests/consumer/Rhi.cpp
                      tests/consumer/ShadercFixture.cpp)
origo_source_tree(origo-shader-sample .)
foreach(shaderTarget IN ITEMS origo-shader-sample-shader-output-check
                              origo-shader-sample-bytecode origo-shader-sample-deploy)
    set_property(TARGET ${shaderTarget} PROPERTY FOLDER "Apps")
endforeach()
if(BUILD_TESTING)
    add_test(NAME origo-shader-sample COMMAND origo-shader-sample)
    find_package(Python3 3.8 REQUIRED COMPONENTS Interpreter)
    get_property(shaderc TARGET origo-shader-sample PROPERTY ORIGO_SHADERC_COMMAND)
    get_property(shaderDirectory TARGET origo-shader-sample PROPERTY ORIGO_SHADER_GENERATED_DIRECTORY)
    get_property(deployDirectory TARGET origo-shader-sample PROPERTY ORIGO_SHADER_DEPLOY_DIRECTORY)
    set(layoutProfiles)
    if("spirv_1_6" IN_LIST shaderProfiles)
        list(APPEND layoutProfiles --spirv)
    endif()
    if("sm_6_6" IN_LIST shaderProfiles)
        list(APPEND layoutProfiles --dxil)
    endif()
    add_test(NAME origo-shader-shared-layout
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/verify_shared_layout.py"
            --shaderc "${shaderc}"
            --sample "$<TARGET_FILE:origo-shader-sample>"
            --source "${CMAKE_CURRENT_SOURCE_DIR}/shaders"
            --generated "${shaderDirectory}"
            --deployment "${deployDirectory}/ToolchainSample"
            --shader-include "${PROJECT_SOURCE_DIR}/src/shader/include"
            --cmake "${CMAKE_COMMAND}" --generator "${CMAKE_GENERATOR}"
            --platform "${CMAKE_GENERATOR_PLATFORM}" --toolset "${CMAKE_GENERATOR_TOOLSET}"
            --configuration "$<CONFIG>" --scratch "${CMAKE_CURRENT_BINARY_DIR}"
            ${layoutProfiles}
    )
endif()
