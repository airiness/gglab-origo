# The native probes reuse the sample's readback fixture and deployed shader container.
get_target_property(sampleSource origo-shader-sample SOURCE_DIR)
get_target_property(sampleBuild origo-shader-sample BINARY_DIR)
get_target_property(shaderDirectory origo-shader-sample ORIGO_SHADER_GENERATED_DIRECTORY)
get_target_property(deployDirectory origo-shader-sample ORIGO_SHADER_DEPLOY_DIRECTORY)

foreach(backend IN ITEMS vulkan d3d12)
    set(nativeProbe origo-rhi-bindless-${backend}-device)
    if(NOT TARGET ${nativeProbe})
        continue()
    endif()

    target_sources(${nativeProbe} PRIVATE
        "${sampleSource}/tests/WriteBufferReadback.cpp"
        "${sampleSource}/tests/WriteBufferReadback.h"
    )
    target_compile_definitions(${nativeProbe} PRIVATE ORIGO_BINDLESS_WRITE_BUFFER_PROBE)
    target_include_directories(${nativeProbe} PRIVATE "${shaderDirectory}"
        "${sampleSource}/shaders" "${sampleSource}/tests")
    add_dependencies(${nativeProbe} origo-shader-sample-deploy)
    origo_source_tree(${nativeProbe} ../bindless)

    set(testName "origo-shader-write-buffer-${backend}-retirement")
    add_test(NAME ${testName}
        COMMAND ${nativeProbe} --write-buffer "${deployDirectory}/ToolchainSample/WriteBuffer.orsc"
        WORKING_DIRECTORY "${sampleBuild}")
    set_tests_properties(${testName} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 45)
    if(backend STREQUAL "vulkan")
        set_tests_properties(${testName} PROPERTIES
            ENVIRONMENT "VK_LOADER_LAYERS_ENABLE=VK_LAYER_KHRONOS_validation;VK_KHRONOS_VALIDATION_VALIDATE_SYNC=true;VK_KHRONOS_VALIDATION_REPORT_FLAGS=info,warn,perf,error;VK_KHRONOS_VALIDATION_DEBUG_ACTION=VK_DBG_LAYER_ACTION_LOG_MSG"
            FAIL_REGULAR_EXPRESSION "VUID-|SYNC-HAZARD|Validation (Error|Warning)")
    elseif(ORIGO_DEPLOY_D3D12_DEBUG_LAYER)
        set_tests_properties(${testName} PROPERTIES
            ENVIRONMENT "ORIGO_D3D12_DEBUG_LAYER=1"
            FAIL_REGULAR_EXPRESSION "ORIGO_D3D12_VALIDATION .* failed:")
    endif()
endforeach()
