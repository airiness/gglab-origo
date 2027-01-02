# These sources are built by the external consumer projects only.
origo_exclude_sources(consumer/Reader.cpp consumer/Rhi.cpp consumer/ShadercFixture.cpp)
if(NOT TARGET origo-write-buffer-shaders)
    origo_exclude_sources(ToolchainTests.cpp WriteBufferReadback.cpp shaders/SharedLayout.h)
    return()
endif()

add_executable(origo-shader-toolchain-tests ToolchainTests.cpp
    verify_shared_layout.py verify_spirv_debug_info.py verify_incremental_recovery.py verify_mesh.py)
target_link_libraries(origo-shader-toolchain-tests PRIVATE origo::core origo::shader
    origo-write-buffer-shaders origo-triangle-shaders)
get_property(shaderProfiles TARGET origo_shader PROPERTY ORIGO_SHADER_PROFILES)
target_compile_definitions(origo-shader-toolchain-tests PRIVATE
    "ORIGO_TOOLCHAIN_SPIRV=$<IN_LIST:spirv_1_6,${shaderProfiles}>"
    "ORIGO_TOOLCHAIN_DXIL=$<IN_LIST:sm_6_6,${shaderProfiles}>")
origo_set_msvc_options(origo-shader-toolchain-tests)
set_property(TARGET origo-shader-toolchain-tests PROPERTY FOLDER "Tests/Shader")
origo_source_tree(origo-shader-toolchain-tests .)

find_package(Python3 3.8 REQUIRED COMPONENTS Interpreter)
get_property(shaderc TARGET origo-write-buffer-shaders PROPERTY ORIGO_SHADERC_COMMAND)
get_property(shaderDirectory TARGET origo-write-buffer-shaders PROPERTY ORIGO_SHADER_GENERATED_DIRECTORY)
get_property(deployDirectory TARGET origo-write-buffer-shaders PROPERTY ORIGO_SHADER_DEPLOY_DIRECTORY)
set(layoutProfiles)
if("spirv_1_6" IN_LIST shaderProfiles)
    list(APPEND layoutProfiles --spirv)
    add_test(NAME origo-shader-spirv-debug-info
        COMMAND "${Python3_EXECUTABLE}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/verify_spirv_debug_info.py"
            "${shaderc}" "${deployDirectory}/ToolchainSample/WriteBuffer.orsc" "$<CONFIG>"
    )
    set_tests_properties(origo-shader-spirv-debug-info PROPERTIES LABELS core)
endif()
if("sm_6_6" IN_LIST shaderProfiles)
    list(APPEND layoutProfiles --dxil)
endif()
add_test(NAME origo-shader-shared-layout
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/verify_shared_layout.py"
        --shaderc "${shaderc}"
        --host "$<TARGET_FILE:origo-shader-toolchain-tests>"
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
add_test(NAME origo-shader-mesh
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/verify_mesh.py"
        --shaderc "${shaderc}" --source "${CMAKE_CURRENT_SOURCE_DIR}/shaders"
        --shader-include "${PROJECT_SOURCE_DIR}/src/shader/include"
        --configuration "$<CONFIG>" --scratch "${CMAKE_CURRENT_BINARY_DIR}"
        ${layoutProfiles}
)
set_tests_properties(origo-shader-mesh PROPERTIES LABELS extended)
add_test(NAME origo-shader-toolchain COMMAND origo-shader-toolchain-tests
    "${deployDirectory}/ToolchainSample/WriteBuffer.orsc"
    "${deployDirectory}/ToolchainSample/DrawTriangle.orsc")
set_tests_properties(origo-shader-toolchain PROPERTIES LABELS core)

# Keep the recovery runner independent of the generator's output layout.
get_property(triangleDirectory TARGET origo-triangle-shaders PROPERTY ORIGO_SHADER_GENERATED_DIRECTORY)
file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/recovery-$<CONFIG>.txt" CONTENT
"$<TARGET_FILE:origo-shader-toolchain-tests>
${shaderDirectory}/ToolchainSample
${triangleDirectory}/ToolchainSample
${deployDirectory}/ToolchainSample
${shaderc}
${CMAKE_GENERATOR}
${CMAKE_GENERATOR_PLATFORM}
${shaderProfiles}
")

origo_get_shader_backends(shaderBackends "${shaderProfiles}")
if(shaderBackends AND TARGET origo_math)
    add_executable(origo-write-buffer-readback WriteBufferReadback.cpp)
    target_link_libraries(origo-write-buffer-readback PRIVATE origo::math origo::rhi origo::shader
        origo-write-buffer-shaders origo_rhi_result_test_support)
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
    origo_exclude_sources(WriteBufferReadback.cpp)
endif()
