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

if(WIN32 AND BUILD_TESTING AND
   ((ORIGO_ENABLE_VULKAN AND "spirv_1_6" IN_LIST shaderProfiles) OR
    (ORIGO_ENABLE_D3D12 AND "sm_6_6" IN_LIST shaderProfiles)))
    origo_enable_math()
    set(writeBufferSources tests/WriteBufferReadback.cpp tests/WriteBufferReadback.h)
    add_executable(origo-write-buffer-readback ${writeBufferSources})
    target_link_libraries(origo-write-buffer-readback PRIVATE origo::math origo::rhi origo::shader)
    target_include_directories(origo-write-buffer-readback PRIVATE "${shaderDirectory}" shaders)
    add_dependencies(origo-write-buffer-readback origo-shader-sample-deploy)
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
            set(writeBufferTests ${testName})
            set(nativeProbe origo-rhi-bindless-${backend}-device)
            if(TARGET ${nativeProbe})
                target_sources(${nativeProbe} PRIVATE ${writeBufferSources})
                target_compile_definitions(${nativeProbe} PRIVATE ORIGO_BINDLESS_WRITE_BUFFER_PROBE)
                target_include_directories(${nativeProbe} PRIVATE "${shaderDirectory}"
                    "${CMAKE_CURRENT_SOURCE_DIR}/shaders" "${CMAKE_CURRENT_SOURCE_DIR}/tests")
                target_link_libraries(${nativeProbe} PRIVATE origo::math)
                add_dependencies(${nativeProbe} origo-shader-sample-deploy)
                origo_source_tree(${nativeProbe} "${PROJECT_SOURCE_DIR}/src/rhi/tests/bindless")
                add_test(NAME ${testName}-retirement
                    COMMAND ${nativeProbe} --write-buffer
                        "${deployDirectory}/ToolchainSample/WriteBuffer.orsc")
                list(APPEND writeBufferTests ${testName}-retirement)
            endif()
            set_tests_properties(${writeBufferTests} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 45)
            if(backend STREQUAL "vulkan")
                set_tests_properties(${writeBufferTests} PROPERTIES
                    ENVIRONMENT "VK_LOADER_LAYERS_ENABLE=VK_LAYER_KHRONOS_validation;VK_KHRONOS_VALIDATION_VALIDATE_SYNC=true;VK_KHRONOS_VALIDATION_REPORT_FLAGS=info,warn,perf,error;VK_KHRONOS_VALIDATION_DEBUG_ACTION=VK_DBG_LAYER_ACTION_LOG_MSG"
                    FAIL_REGULAR_EXPRESSION "VUID-|SYNC-HAZARD|Validation (Error|Warning)")
            elseif(ORIGO_DEPLOY_D3D12_DEBUG_LAYER)
                set_tests_properties(${writeBufferTests} PROPERTIES
                    ENVIRONMENT "ORIGO_D3D12_DEBUG_LAYER=1"
                    FAIL_REGULAR_EXPRESSION "ORIGO_D3D12_VALIDATION .* failed:")
            endif()
        endif()
    endforeach()
else()
    origo_exclude_sources(tests/WriteBufferReadback.cpp tests/WriteBufferReadback.h)
endif()
