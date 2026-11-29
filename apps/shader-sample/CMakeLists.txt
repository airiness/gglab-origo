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
set_property(TARGET origo-toolchain-sample-shaders origo-toolchain-sample-shaders-shader-output-check
    origo-toolchain-sample-shaders-bytecode origo-toolchain-sample-shaders-deploy PROPERTY FOLDER "Apps")

add_executable(origo-shader-sample Main.cpp)
target_compile_features(origo-shader-sample PRIVATE cxx_std_20)
get_property(shaderProfiles TARGET origo_shader PROPERTY ORIGO_SHADER_PROFILES)
target_compile_definitions(origo-shader-sample PRIVATE
    "ORIGO_SHADER_SAMPLE_SPIRV=$<IN_LIST:spirv_1_6,${shaderProfiles}>"
    "ORIGO_SHADER_SAMPLE_DXIL=$<IN_LIST:sm_6_6,${shaderProfiles}>"
)
target_link_libraries(origo-shader-sample PRIVATE origo::shader origo-toolchain-sample-shaders)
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
origo_exclude_sources(tests/consumer/Reader.cpp tests/consumer/Rhi.cpp
                      tests/consumer/ShadercFixture.cpp)
origo_source_tree(origo-shader-sample .)
if(BUILD_TESTING)
    add_test(NAME origo-shader-sample COMMAND origo-shader-sample)
    find_package(Python3 3.8 REQUIRED COMPONENTS Interpreter)
    get_property(shaderc TARGET origo-toolchain-sample-shaders PROPERTY ORIGO_SHADERC_COMMAND)
    get_property(shaderDirectory TARGET origo-toolchain-sample-shaders PROPERTY ORIGO_SHADER_GENERATED_DIRECTORY)
    get_property(deployDirectory TARGET origo-toolchain-sample-shaders PROPERTY ORIGO_SHADER_DEPLOY_DIRECTORY)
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

if(WIN32 AND BUILD_TESTING AND
   ((ORIGO_ENABLE_VULKAN AND "spirv_1_6" IN_LIST shaderProfiles) OR
    (ORIGO_ENABLE_D3D12 AND "sm_6_6" IN_LIST shaderProfiles)))
    origo_enable_math()
    add_executable(origo-write-buffer-readback tests/WriteBufferReadback.cpp)
    target_link_libraries(origo-write-buffer-readback PRIVATE origo::math origo::rhi origo::shader
        origo-toolchain-sample-shaders)
    target_compile_definitions(origo-write-buffer-readback PRIVATE
        ORIGO_WRITE_BUFFER_HAS_RENDERGRAPH=$<TARGET_EXISTS:origo_rendergraph>)
    if(TARGET origo_rendergraph)
        target_link_libraries(origo-write-buffer-readback PRIVATE origo::rendergraph)
    endif()
    if(TARGET origo_rendergraph AND TARGET origo-rhi-bindless-shaders)
        add_executable(origo-graph-pass-tests tests/GraphPasses.cpp)
        target_link_libraries(origo-graph-pass-tests PRIVATE origo::rendergraph origo::rhi
            origo::shader origo-rhi-bindless-shaders)
        target_include_directories(origo-graph-pass-tests PRIVATE "${PROJECT_SOURCE_DIR}/src/rhi/tests/bindless")
        origo_set_msvc_options(origo-graph-pass-tests)
        set_property(TARGET origo-graph-pass-tests PROPERTY FOLDER "Tests")
        if(ORIGO_ENABLE_D3D12)
            origo_deploy_agility_sdk(origo-graph-pass-tests)
        endif()
        origo_source_tree(origo-graph-pass-tests .)
        get_target_property(graphShaders origo-rhi-bindless-shaders ORIGO_SHADER_DEPLOY_DIRECTORY)
    else()
        origo_exclude_sources(tests/GraphPasses.cpp)
    endif()
    origo_set_msvc_options(origo-write-buffer-readback)
    set_property(TARGET origo-write-buffer-readback PROPERTY FOLDER "Tests")
    if(ORIGO_ENABLE_D3D12 AND "sm_6_6" IN_LIST shaderProfiles)
        origo_deploy_agility_sdk(origo-write-buffer-readback)
    endif()
    origo_source_tree(origo-write-buffer-readback .)

    foreach(backend IN ITEMS vulkan d3d12)
        if((backend STREQUAL "vulkan" AND ORIGO_ENABLE_VULKAN AND "spirv_1_6" IN_LIST shaderProfiles) OR
           (backend STREQUAL "d3d12" AND ORIGO_ENABLE_D3D12 AND "sm_6_6" IN_LIST shaderProfiles))
            set(testName "origo-shader-write-buffer-${backend}")
            add_test(NAME ${testName} COMMAND origo-write-buffer-readback ${backend}
                "${deployDirectory}/ToolchainSample/WriteBuffer.orsc")
            set(testNames ${testName})
            if(TARGET origo_rendergraph)
                add_test(NAME ${testName}-graph COMMAND origo-write-buffer-readback ${backend}
                    "${deployDirectory}/ToolchainSample/WriteBuffer.orsc" --graph)
                list(APPEND testNames ${testName}-graph)
            endif()
            if(TARGET origo-graph-pass-tests)
                add_test(NAME origo-rendergraph-passes-${backend} COMMAND origo-graph-pass-tests
                    ${backend} "${graphShaders}/BindlessProbe")
                list(APPEND testNames origo-rendergraph-passes-${backend})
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
        endif()
    endforeach()
else()
    origo_exclude_sources(tests/WriteBufferReadback.cpp tests/GraphPasses.cpp)
endif()
