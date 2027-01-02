add_executable(origo-graph-pass-tests)
target_sources(origo-graph-pass-tests PRIVATE GraphPasses.cpp)
target_link_libraries(origo-graph-pass-tests PRIVATE
    origo_rhi_result_test_support origo::rendergraph origo::rhi origo::shader origo-rhi-bindless-shaders)
origo_set_msvc_options(origo-graph-pass-tests)
set_property(TARGET origo-graph-pass-tests PROPERTY FOLDER "Tests/RenderGraph")
if(ORIGO_ENABLE_D3D12)
    origo_deploy_agility_sdk(origo-graph-pass-tests)
endif()
origo_source_tree(origo-graph-pass-tests .)

# The mesh probe consumes an external two-cube fixture and an explicit adapter.
add_executable(origo-graph-mesh-tests MeshIndirect.cpp)
target_link_libraries(origo-graph-mesh-tests PRIVATE
    origo_rhi_result_test_support origo::rendergraph origo::rhi origo::shader origo-rhi-bindless-shaders)
origo_set_msvc_options(origo-graph-mesh-tests)
set_property(TARGET origo-graph-mesh-tests PROPERTY FOLDER "Tests/RenderGraph")
if(ORIGO_ENABLE_D3D12)
    origo_deploy_agility_sdk(origo-graph-mesh-tests)
endif()
origo_source_tree(origo-graph-mesh-tests .)

get_property(shaderProfiles TARGET origo_shader PROPERTY ORIGO_SHADER_PROFILES)
get_target_property(graphShaders origo-rhi-bindless-shaders ORIGO_SHADER_DEPLOY_DIRECTORY)
origo_get_shader_backends(shaderBackends "${shaderProfiles}")
foreach(backend IN LISTS shaderBackends)
    set(testName "origo-rendergraph-passes-${backend}")
    add_test(NAME ${testName} COMMAND origo-graph-pass-tests ${backend}
        "${graphShaders}/BindlessProbe")
    set_tests_properties(${testName} PROPERTIES LABELS extended SKIP_RETURN_CODE 77 TIMEOUT 45)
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
