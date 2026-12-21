set(runDirectory "${CMAKE_CURRENT_BINARY_DIR}/run/$<CONFIG>")

add_library(origo-toolchain-sample-shaders INTERFACE
    shaders/SharedLayout.h
    shaders/sample_boost.slangh
    shaders/sample_value.slang
    shaders/sample_constants.slangh
)
origo_add_shaders(origo-toolchain-sample-shaders MANIFEST shaders/programs.json
    DEPLOY_DIRECTORY "${runDirectory}/shaders")
origo_source_tree(origo-toolchain-sample-shaders .)
set_property(TARGET origo-toolchain-sample-shaders PROPERTY FOLDER "Build Infrastructure/Shaders")

# Consumers share the project runtime directory. Keep one writer for the deployed container.
function(origo_deploy_sample_triangle target)
    if(NOT TARGET origo-triangle-runtime-shader)
        get_target_property(sampleShaders origo-toolchain-sample-shaders ORIGO_SHADER_DEPLOY_DIRECTORY)
        add_custom_target(origo-triangle-runtime-shader
            COMMAND "${CMAKE_COMMAND}"
                "-DINPUT=${sampleShaders}/ToolchainSample/DrawTriangle.orsc"
                "-DOUTPUT=$<TARGET_FILE_DIR:${target}>/shaders/ToolchainSample/DrawTriangle.orsc"
                -P "${PROJECT_SOURCE_DIR}/cmake/DeployShader.cmake"
            VERBATIM)
        set_property(TARGET origo-triangle-runtime-shader PROPERTY FOLDER "Build Infrastructure/Shaders")
        add_dependencies(origo-triangle-runtime-shader origo-toolchain-sample-shaders)
    endif()
    add_dependencies(${target} origo-triangle-runtime-shader)
endfunction()

add_executable(origo-shader-sample Main.cpp)
target_compile_features(origo-shader-sample PRIVATE cxx_std_20)
get_property(shaderProfiles TARGET origo_shader PROPERTY ORIGO_SHADER_PROFILES)
target_compile_definitions(origo-shader-sample PRIVATE
    "ORIGO_SHADER_SAMPLE_SPIRV=$<IN_LIST:spirv_1_6,${shaderProfiles}>"
    "ORIGO_SHADER_SAMPLE_DXIL=$<IN_LIST:sm_6_6,${shaderProfiles}>"
)
target_link_libraries(origo-shader-sample PRIVATE origo::core origo::shader
    origo-toolchain-sample-shaders)
origo_set_msvc_options(origo-shader-sample)
set_target_properties(origo-shader-sample PROPERTIES
    FOLDER "Apps/Shader Sample"
    RUNTIME_OUTPUT_DIRECTORY "${runDirectory}"
)
foreach(config IN LISTS CMAKE_CONFIGURATION_TYPES)
    string(TOUPPER "${config}" configUpper)
    set_property(TARGET origo-shader-sample PROPERTY "RUNTIME_OUTPUT_DIRECTORY_${configUpper}"
        "${runDirectory}")
endforeach()
origo_exclude_sources(tests/consumer/Reader.cpp tests/consumer/Rhi.cpp
                      tests/consumer/ShadercFixture.cpp)
origo_source_tree(origo-shader-sample .)
if(BUILD_TESTING)
    add_test(NAME origo-shader-sample COMMAND origo-shader-sample)
    set_tests_properties(origo-shader-sample PROPERTIES LABELS core)
    find_package(Python3 3.8 REQUIRED COMPONENTS Interpreter)
    get_property(shaderc TARGET origo-toolchain-sample-shaders PROPERTY ORIGO_SHADERC_COMMAND)
    get_property(shaderDirectory TARGET origo-toolchain-sample-shaders PROPERTY ORIGO_SHADER_GENERATED_DIRECTORY)
    get_property(deployDirectory TARGET origo-toolchain-sample-shaders PROPERTY ORIGO_SHADER_DEPLOY_DIRECTORY)
    set(layoutProfiles)
    if("spirv_1_6" IN_LIST shaderProfiles)
        list(APPEND layoutProfiles --spirv)
        add_test(NAME origo-shader-spirv-debug-info
            COMMAND "${Python3_EXECUTABLE}" -B
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/verify_spirv_debug_info.py"
                "${shaderc}" "${deployDirectory}/ToolchainSample/WriteBuffer.orsc" "$<CONFIG>"
        )
        set_tests_properties(origo-shader-spirv-debug-info PROPERTIES LABELS core)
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
    set_tests_properties(origo-shader-shared-layout PROPERTIES LABELS extended)
endif()

origo_get_shader_backends(shaderBackends "${shaderProfiles}")
if(WIN32 AND BUILD_TESTING AND shaderBackends)
    origo_enable_math()
    add_executable(origo-write-buffer-readback tests/WriteBufferReadback.cpp)
    target_link_libraries(origo-write-buffer-readback PRIVATE origo::math origo::rhi origo::shader
        origo-toolchain-sample-shaders origo_rhi_result_test_support)
    target_compile_definitions(origo-write-buffer-readback PRIVATE
        ORIGO_WRITE_BUFFER_HAS_RENDERGRAPH=$<TARGET_EXISTS:origo_rendergraph>)
    if(TARGET origo_rendergraph)
        target_link_libraries(origo-write-buffer-readback PRIVATE origo::rendergraph)
    endif()
    origo_set_msvc_options(origo-write-buffer-readback)
    set_property(TARGET origo-write-buffer-readback PROPERTY FOLDER "Tests/Shader")
    if("d3d12" IN_LIST shaderBackends)
        origo_deploy_agility_sdk(origo-write-buffer-readback)
    endif()
    origo_source_tree(origo-write-buffer-readback .)

    foreach(backend IN LISTS shaderBackends)
        set(testName "origo-shader-write-buffer-${backend}")
        add_test(NAME ${testName} COMMAND origo-write-buffer-readback ${backend}
            "${deployDirectory}/ToolchainSample/WriteBuffer.orsc")
        set_tests_properties(${testName} PROPERTIES LABELS core)
        set(testNames ${testName})
        if(TARGET origo_rendergraph)
            if(backend STREQUAL "d3d12")
                # Launch with native paths for the D3D12 driver's process inspection.
                add_test(NAME ${testName}-graph COMMAND "${CMAKE_COMMAND}" -E env --
                    "$<SHELL_PATH:$<TARGET_FILE:origo-write-buffer-readback>>" ${backend}
                    "$<SHELL_PATH:${deployDirectory}/ToolchainSample/WriteBuffer.orsc>" --graph)
            else()
                add_test(NAME ${testName}-graph COMMAND origo-write-buffer-readback ${backend}
                    "${deployDirectory}/ToolchainSample/WriteBuffer.orsc" --graph)
            endif()
            set_tests_properties(${testName}-graph PROPERTIES LABELS extended)
            list(APPEND testNames ${testName}-graph)
        endif()
        set_tests_properties(${testNames} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 45)
        if(backend STREQUAL "vulkan")
            set_tests_properties(${testNames} PROPERTIES
                ENVIRONMENT "VK_LOADER_LAYERS_ENABLE=VK_LAYER_KHRONOS_validation;VK_KHRONOS_VALIDATION_VALIDATE_SYNC=true;VK_KHRONOS_VALIDATION_REPORT_FLAGS=info,warn,perf,error;VK_KHRONOS_VALIDATION_DEBUG_ACTION=VK_DBG_LAYER_ACTION_LOG_MSG"
                FAIL_REGULAR_EXPRESSION "VUID-|SYNC-HAZARD|Validation (Error|Warning)")
        elseif(ORIGO_DEPLOY_D3D12_DEBUG_LAYER)
            set_tests_properties(${testNames} PROPERTIES
                ENVIRONMENT "ORIGO_D3D12_DEBUG_LAYER=1"
                FAIL_REGULAR_EXPRESSION "ORIGO_D3D12_VALIDATION .* failed:")
        endif()
    endforeach()
else()
    origo_exclude_sources(tests/WriteBufferReadback.cpp)
endif()
