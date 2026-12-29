option(ORIGO_BUILD_BINDLESS_ABI_PROBE "Check the Windows bindless ABI through the RHI" OFF)

set(shaderAbiHeaders shaders/BindlessProbeShared.h shaders/ReverseZShared.h)
set(rhiSources BindlessAbiProbe.cpp BindlessAbiProbe.h
               BindlessRhiProbe.cpp BindlessRhiProbe.h BindlessVersionProbe.cpp
               PipelineCreationProbe.cpp MeshIndirectProbe.cpp PipelineBindingsProbe.cpp DrawProbe.cpp DepthAttachmentChecks.cpp
               GeneratedVerticesProbe.cpp DrawProbeSupport.h ReverseZProbe.cpp
               DualStageSamplingProbe.cpp DrawBindingReplacementProbe.cpp AttachmentBlendProbe.cpp
               check_bindless_artifact.py check_mesh_indirect.py)
set(vulkanRhiSource VulkanBindlessRhiProbe.cpp VulkanPipelineChecks.cpp)
set(d3d12RhiSource D3D12BindlessRhiProbe.cpp)
if(NOT ORIGO_BUILD_BINDLESS_ABI_PROBE)
    origo_exclude_sources(${rhiSources} ${vulkanRhiSource} ${d3d12RhiSource} ${shaderAbiHeaders})
    return()
endif()

if(NOT origoWin32Surface)
    message(FATAL_ERROR "ORIGO_BUILD_BINDLESS_ABI_PROBE requires ORIGO_RHI_WINDOW=WIN32")
endif()
if(NOT WIN32 OR CMAKE_CROSSCOMPILING OR NOT CMAKE_SYSTEM_PROCESSOR MATCHES "^(AMD64|amd64|x86_64)$"
   OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8 OR CMAKE_GENERATOR_PLATFORM MATCHES "^[Aa][Rr][Mm]")
    message(FATAL_ERROR "The bindless ABI tests require the Windows x64 shader tools")
endif()

get_property(shaderProfiles TARGET origo_shader PROPERTY ORIGO_SHADER_PROFILES)
origo_get_shader_backends(shaderBackends "${shaderProfiles}")
if(ORIGO_ENABLE_VULKAN AND NOT "vulkan" IN_LIST shaderBackends)
    message(FATAL_ERROR "The Vulkan bindless probe requires spirv_1_6 in ORIGO_SHADER_PROFILES.")
endif()
if(ORIGO_ENABLE_D3D12 AND NOT "d3d12" IN_LIST shaderBackends)
    message(FATAL_ERROR "The D3D12 bindless probe requires sm_6_6 in ORIGO_SHADER_PROFILES.")
endif()

if(NOT ORIGO_SHADERC_EXECUTABLE)
    origo_enable_shaderc()
endif()
origo_enable_math()
set(shaderDeploy "${CMAKE_CURRENT_BINARY_DIR}/DeviceShaders/$<CONFIG>")
set(container "${shaderDeploy}/BindlessProbe/ReadBindings.orsc")
add_library(origo-rhi-bindless-shaders INTERFACE ${shaderAbiHeaders})
origo_add_shaders(origo-rhi-bindless-shaders MANIFEST shaders/programs.json
    DEPLOY_DIRECTORY "${shaderDeploy}")
origo_source_tree(origo-rhi-bindless-shaders .)
set_property(TARGET origo-rhi-bindless-shaders PROPERTY FOLDER "Build Infrastructure/Shaders")

function(add_bindless_device_test target scope scenario shader)
    # Preserve native paths in the Windows command line for graphics drivers.
    add_test(NAME ${target}-${scenario} COMMAND "${CMAKE_COMMAND}" -E env --
        "$<SHELL_PATH:$<TARGET_FILE:${target}>>"
        "$<SHELL_PATH:${shaderDeploy}/BindlessProbe/${shader}.orsc>" "--${scenario}")
    set_tests_properties(${target}-${scenario} PROPERTIES LABELS "${scope}")
    list(APPEND probeTests ${target}-${scenario})
    set(probeTests "${probeTests}" PARENT_SCOPE)
endfunction()

function(add_bindless_probe backend)
    set(target origo-rhi-bindless-${backend}-device)
    add_executable(${target} ${rhiSources} ${ARGN} "${origo_rhi_test_access}")
    target_link_libraries(${target} PRIVATE origo::core origo::math origo::shader user32
        origo::rhi origo_rhi_result_test_support origo-rhi-bindless-shaders)
    target_include_directories(${target} PRIVATE .. ../.. ../../${backend})
    if(backend STREQUAL "vulkan")
        target_include_directories(${target} SYSTEM PRIVATE "${origo_vma_SOURCE_DIR}/include")
        target_link_libraries(${target} PRIVATE origo_vulkan_loader)
    else()
        target_include_directories(${target} SYSTEM PRIVATE "${origo_d3d12ma_SOURCE_DIR}/include")
        origo_deploy_agility_sdk(${target})
    endif()
    target_compile_features(${target} PRIVATE cxx_std_20)
    origo_set_msvc_options(${target})
    set_property(TARGET ${target} PROPERTY FOLDER "Tests/RHI")
    origo_source_tree(${target} .)

    if(NOT BUILD_TESTING)
        return()
    endif()
    cmake_path(RELATIVE_PATH container BASE_DIRECTORY "${PROJECT_BINARY_DIR}"
        OUTPUT_VARIABLE shaderArgument)
    add_test(NAME ${target} COMMAND ${target} "${shaderArgument}")
    add_test(NAME ${target}-default-capacity COMMAND ${target} "${shaderArgument}" --default-capacity)
    set_tests_properties(${target} PROPERTIES LABELS core)
    set_tests_properties(${target}-default-capacity PROPERTIES LABELS extended)
    set(probeTests ${target} ${target}-default-capacity)
    add_bindless_device_test(${target} extended pipeline-bindings PipelineBindings)
    add_bindless_device_test(${target} extended draw-vertex-counts DrawVertexCounts)
    add_bindless_device_test(${target} extended color-attachment-lifetime DrawVertexCounts)
    add_bindless_device_test(${target} extended draw-system-values DrawSystemValues)
    add_bindless_device_test(${target} extended generated-vertices DrawGeneratedVertices)
    add_bindless_device_test(${target} extended vertex-pulling DrawGeneratedVertices)
    add_bindless_device_test(${target} extended reverse-z ReverseZ)
    add_bindless_device_test(${target} core dual-stage-sampling DualStageSampling)
    add_bindless_device_test(${target} extended draw-binding-replacement PipelineBindings)
    add_bindless_device_test(${target} extended attachment-blend AttachmentBlend)
    add_bindless_device_test(${target} extended depth-attachments DrawVertexCounts)
    if(backend STREQUAL "vulkan")
        add_bindless_device_test(${target} extended depth-attachment-rollback DrawVertexCounts)
        set_tests_properties(${probeTests} PROPERTIES
            ENVIRONMENT "VK_LOADER_LAYERS_ENABLE=VK_LAYER_KHRONOS_validation;VK_LOADER_DEBUG=layer;VK_KHRONOS_VALIDATION_VALIDATE_SYNC=true;VK_KHRONOS_VALIDATION_REPORT_FLAGS=info,warn,perf,error;VK_KHRONOS_VALIDATION_DEBUG_ACTION=VK_DBG_LAYER_ACTION_LOG_MSG"
            FAIL_REGULAR_EXPRESSION "VUID-|SYNC-HAZARD|Validation (Error|Warning)")
    else()
        set_tests_properties(${probeTests} PROPERTIES
            FAIL_REGULAR_EXPRESSION "ORIGO_D3D12_VALIDATION .* failed:")
        if(ORIGO_DEPLOY_D3D12_DEBUG_LAYER)
            set_tests_properties(${probeTests} PROPERTIES ENVIRONMENT "ORIGO_D3D12_DEBUG_LAYER=1")
        endif()
    endif()
    set_tests_properties(${probeTests} PROPERTIES SKIP_RETURN_CODE ${origoNoAdapterExitCode}
        TIMEOUT 45 WORKING_DIRECTORY "${PROJECT_BINARY_DIR}")
endfunction()

if(ORIGO_ENABLE_VULKAN)
    add_bindless_probe(vulkan ${vulkanRhiSource})
else()
    origo_exclude_sources(${vulkanRhiSource})
endif()
if(ORIGO_ENABLE_D3D12)
    add_bindless_probe(d3d12 ${d3d12RhiSource})
else()
    origo_exclude_sources(${d3d12RhiSource})
endif()

if(BUILD_TESTING)
    get_target_property(shaderc origo-rhi-bindless-shaders ORIGO_SHADERC_COMMAND)
    find_package(Python3 3.8 REQUIRED COMPONENTS Interpreter)
    set(validationOptions)
    if("spirv_1_6" IN_LIST shaderProfiles)
        list(APPEND validationOptions --spirv)
        find_program(spirvValidator spirv-val HINTS "$ENV{VULKAN_SDK}/Bin")
        find_program(spirvDisassembler spirv-dis HINTS "$ENV{VULKAN_SDK}/Bin")
        if(spirvValidator AND spirvDisassembler)
            list(APPEND validationOptions --spirv-tools "${spirvValidator}" "${spirvDisassembler}")
        endif()
    endif()
    if("sm_6_6" IN_LIST shaderProfiles)
        include("${PROJECT_SOURCE_DIR}/cmake/Dxc.cmake")
        list(APPEND validationOptions --dxc-tools "${ORIGO_DXC_BIN}/dxc.exe" "${ORIGO_DXC_BIN}/dxv.exe")
    endif()
    add_test(NAME origo-rhi-bindless-artifact
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/check_bindless_artifact.py"
            --shaderc "${shaderc}" --container "${container}" --scratch "${CMAKE_CURRENT_BINARY_DIR}"
            --include "${PROJECT_SOURCE_DIR}/src/shader/include" ${validationOptions})
    set_tests_properties(origo-rhi-bindless-artifact PROPERTIES LABELS extended)
endif()
