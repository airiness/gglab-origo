add_executable(origo-graph-pass-tests)
target_sources(origo-graph-pass-tests PRIVATE GraphPasses.cpp)
target_link_libraries(origo-graph-pass-tests PRIVATE origo::rendergraph origo::rhi
    origo::shader origo-rhi-bindless-shaders)
origo_set_msvc_options(origo-graph-pass-tests)
set_property(TARGET origo-graph-pass-tests PROPERTY FOLDER "Tests/RenderGraph")
if(ORIGO_ENABLE_D3D12)
    origo_deploy_agility_sdk(origo-graph-pass-tests)
endif()
origo_source_tree(origo-graph-pass-tests .)

get_property(shaderProfiles TARGET origo_shader PROPERTY ORIGO_SHADER_PROFILES)
get_target_property(graphShaders origo-rhi-bindless-shaders ORIGO_SHADER_DEPLOY_DIRECTORY)
foreach(backend IN ITEMS vulkan d3d12)
    if((backend STREQUAL "vulkan" AND ORIGO_ENABLE_VULKAN AND "spirv_1_6" IN_LIST shaderProfiles) OR
       (backend STREQUAL "d3d12" AND ORIGO_ENABLE_D3D12 AND "sm_6_6" IN_LIST shaderProfiles))
        set(testName "origo-rendergraph-passes-${backend}")
        add_test(NAME ${testName} COMMAND origo-graph-pass-tests ${backend}
            "${graphShaders}/BindlessProbe")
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
    endif()
endforeach()
