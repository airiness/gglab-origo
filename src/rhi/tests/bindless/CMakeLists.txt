option(ORIGO_BUILD_BINDLESS_ABI_PROBE "Build the Windows bindless ABI and Device probes" OFF)

set(commonSources BindlessAbiProbe.cpp BindlessAbiProbe.h BindlessAbiProbe.slang)
set(vulkanSource VulkanBindlessAbiProbe.cpp)
set(d3d12Source D3D12BindlessAbiProbe.cpp)
set(shaderAbiHeaders shaders/BindlessProbeShared.h shaders/ReverseZShared.h)
set(rhiSources BindlessRhiProbe.cpp BindlessRhiProbe.h BindlessVersionProbe.cpp
               PipelineCreationProbe.cpp PipelineBindingsProbe.cpp DrawProbe.cpp DepthAttachmentChecks.cpp
               GeneratedVerticesProbe.cpp DrawProbeSupport.h ReverseZProbe.cpp
               DualStageSamplingProbe.cpp DrawBindingReplacementProbe.cpp AttachmentBlendProbe.cpp
               check_bindless_artifact.py)
set(vulkanRhiSource VulkanBindlessRhiProbe.cpp VulkanPipelineChecks.cpp)
set(d3d12RhiSource D3D12BindlessRhiProbe.cpp)
if(NOT ORIGO_BUILD_BINDLESS_ABI_PROBE)
    origo_exclude_sources(${commonSources} ${vulkanSource} ${d3d12Source}
                          ${rhiSources} ${vulkanRhiSource} ${d3d12RhiSource} ${shaderAbiHeaders})
    return()
endif()

if(NOT WIN32 OR CMAKE_CROSSCOMPILING OR NOT CMAKE_SYSTEM_PROCESSOR MATCHES "^(AMD64|amd64|x86_64)$"
   OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8 OR CMAKE_GENERATOR_PLATFORM MATCHES "^[Aa][Rr][Mm]")
    message(FATAL_ERROR "The native bindless ABI probe uses the locked Windows x64 shader tools")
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
include("${PROJECT_SOURCE_DIR}/cmake/Slang.cmake")
if(ORIGO_ENABLE_D3D12 OR (BUILD_TESTING AND "sm_6_6" IN_LIST shaderProfiles))
    include("${PROJECT_SOURCE_DIR}/cmake/Dxc.cmake")
endif()
set(slangc "${origo_slang_SOURCE_DIR}/bin/slangc.exe")
set(shaderSource "${CMAKE_CURRENT_SOURCE_DIR}/BindlessAbiProbe.slang")
set(shaderDeploy "${CMAKE_CURRENT_BINARY_DIR}/DeviceShaders/$<CONFIG>")
set(container "${shaderDeploy}/BindlessProbe/ReadBindings.orsc")
set(pipelineBindings "${shaderDeploy}/BindlessProbe/PipelineBindings.orsc")
set(drawVertexCounts "${shaderDeploy}/BindlessProbe/DrawVertexCounts.orsc")
set(drawSystemValues "${shaderDeploy}/BindlessProbe/DrawSystemValues.orsc")
set(drawGeneratedVertices "${shaderDeploy}/BindlessProbe/DrawGeneratedVertices.orsc")
set(reverseZ "${shaderDeploy}/BindlessProbe/ReverseZ.orsc")
set(dualStageSampling "${shaderDeploy}/BindlessProbe/DualStageSampling.orsc")
set(attachmentBlend "${shaderDeploy}/BindlessProbe/AttachmentBlend.orsc")
set(rhiProbes)

function(add_bindless_device_test target scenario shader)
    # Invoke the probe with native paths even when CTest normalizes the test executable.
    # Unquoted forward-slash paths in the Windows command line can trip the graphics driver.
    add_test(NAME ${target}-${scenario} COMMAND "${CMAKE_COMMAND}" -E env --
        "$<SHELL_PATH:$<TARGET_FILE:${target}>>" "$<SHELL_PATH:${shader}>" "--${scenario}")
endfunction()

function(add_bindless_probe target source bytecode)
    add_executable(${target} ${commonSources} ${source} ${ARGN})
    target_link_libraries(${target} PRIVATE origo::core)
    set(shaderArgument "${bytecode}")
    if(bytecode STREQUAL container)
        target_compile_definitions(${target} PRIVATE ORIGO_BINDLESS_DEVICE_PROBE)
        target_link_libraries(${target} PRIVATE origo::math origo::shader user32)
        cmake_path(RELATIVE_PATH bytecode BASE_DIRECTORY "${PROJECT_BINARY_DIR}"
            OUTPUT_VARIABLE shaderArgument)
    else()
        target_sources(${target} PRIVATE "${bytecode}")
    endif()
    target_compile_features(${target} PRIVATE cxx_std_20)
    origo_set_msvc_options(${target})
    set_property(TARGET ${target} PROPERTY FOLDER "Tests/RHI")
    if(BUILD_TESTING)
        add_test(NAME ${target} COMMAND ${target} "${shaderArgument}")
        add_test(NAME ${target}-default-capacity COMMAND ${target} "${shaderArgument}" --default-capacity)
        set(probeTests ${target} ${target}-default-capacity)
        if(bytecode STREQUAL container)
            add_bindless_device_test(${target} pipeline-bindings "${pipelineBindings}")
            add_bindless_device_test(${target} draw-vertex-counts "${drawVertexCounts}")
            add_bindless_device_test(${target} color-attachment-lifetime "${drawVertexCounts}")
            add_bindless_device_test(${target} draw-system-values "${drawSystemValues}")
            add_bindless_device_test(${target} generated-vertices "${drawGeneratedVertices}")
            add_bindless_device_test(${target} vertex-pulling "${drawGeneratedVertices}")
            add_bindless_device_test(${target} reverse-z "${reverseZ}")
            add_bindless_device_test(${target} dual-stage-sampling "${dualStageSampling}")
            add_bindless_device_test(${target} draw-binding-replacement "${pipelineBindings}")
            add_bindless_device_test(${target} attachment-blend "${attachmentBlend}")
            add_bindless_device_test(${target} depth-attachments "${drawVertexCounts}")
            list(APPEND probeTests ${target}-pipeline-bindings ${target}-draw-vertex-counts
                ${target}-color-attachment-lifetime ${target}-draw-system-values
                ${target}-generated-vertices ${target}-vertex-pulling ${target}-reverse-z
                ${target}-dual-stage-sampling ${target}-draw-binding-replacement
                ${target}-depth-attachments ${target}-attachment-blend)
        endif()
        set_tests_properties(${probeTests} PROPERTIES SKIP_RETURN_CODE ${origoNoAdapterExitCode} TIMEOUT 45
            WORKING_DIRECTORY "${PROJECT_BINARY_DIR}")
    endif()
endfunction()

if(ORIGO_ENABLE_VULKAN)
    set(spirv "${CMAKE_CURRENT_BINARY_DIR}/BindlessAbiProbe.spv")
    add_custom_command(OUTPUT "${spirv}"
        COMMAND "${slangc}" "${shaderSource}" -entry main -target spirv -profile spirv_1_6
                -emit-spirv-directly -bindless-space-index 0 -O3 -o "${spirv}"
        DEPENDS "${shaderSource}" "${slangc}" VERBATIM)
    add_bindless_probe(origo-rhi-bindless-vulkan-probe ${vulkanSource} "${spirv}")
    target_link_libraries(origo-rhi-bindless-vulkan-probe PRIVATE origo_vulkan_loader)
    origo_source_tree(origo-rhi-bindless-vulkan-probe .)
    set(rhiProbe origo-rhi-bindless-vulkan-device)
    add_bindless_probe(${rhiProbe} "${vulkanRhiSource}" "${container}" ${rhiSources}
        "${origo_rhi_test_access}")
    list(APPEND rhiProbes ${rhiProbe})
    target_include_directories(${rhiProbe} PRIVATE .. ../.. ../../vulkan)
    target_include_directories(${rhiProbe} SYSTEM PRIVATE "${origo_vma_SOURCE_DIR}/include")
    target_link_libraries(${rhiProbe} PRIVATE origo::rhi origo_vulkan_loader origo_rhi_result_test_support)
    if(BUILD_TESTING)
        add_test(NAME ${rhiProbe}-depth-attachment-rollback COMMAND ${rhiProbe}
            "${drawVertexCounts}" --depth-attachment-rollback)
        set_tests_properties(${rhiProbe}-depth-attachment-rollback PROPERTIES
            SKIP_RETURN_CODE ${origoNoAdapterExitCode} TIMEOUT 45
            WORKING_DIRECTORY "${PROJECT_BINARY_DIR}")
        set_tests_properties(${rhiProbe} ${rhiProbe}-default-capacity ${rhiProbe}-pipeline-bindings
            ${rhiProbe}-draw-vertex-counts ${rhiProbe}-color-attachment-lifetime
            ${rhiProbe}-draw-system-values ${rhiProbe}-generated-vertices ${rhiProbe}-vertex-pulling
            ${rhiProbe}-reverse-z ${rhiProbe}-dual-stage-sampling ${rhiProbe}-depth-attachments
            ${rhiProbe}-attachment-blend
            ${rhiProbe}-draw-binding-replacement ${rhiProbe}-depth-attachment-rollback PROPERTIES
            ENVIRONMENT "VK_LOADER_LAYERS_ENABLE=VK_LAYER_KHRONOS_validation;VK_LOADER_DEBUG=layer;VK_KHRONOS_VALIDATION_VALIDATE_SYNC=true;VK_KHRONOS_VALIDATION_REPORT_FLAGS=info,warn,perf,error;VK_KHRONOS_VALIDATION_DEBUG_ACTION=VK_DBG_LAYER_ACTION_LOG_MSG"
            FAIL_REGULAR_EXPRESSION "VUID-|SYNC-HAZARD|Validation (Error|Warning)")
    endif()
else()
    origo_exclude_sources(${vulkanSource} ${vulkanRhiSource})
endif()

if(ORIGO_ENABLE_D3D12)
    set(dxil "${CMAKE_CURRENT_BINARY_DIR}/BindlessAbiProbe.dxil")
    add_custom_command(OUTPUT "${dxil}"
        COMMAND "${slangc}" "${shaderSource}" -entry main -target dxil -profile sm_6_6
                -dxc-path "${ORIGO_DXC_BIN}" -O3 -o "${dxil}"
        COMMAND "${ORIGO_DXC_BIN}/dxv.exe" "${dxil}"
        DEPENDS "${shaderSource}" "${slangc}" "${ORIGO_DXC_BIN}/dxcompiler.dll"
                "${ORIGO_DXC_BIN}/dxil.dll" "${ORIGO_DXC_BIN}/dxv.exe" VERBATIM)
    add_bindless_probe(origo-rhi-bindless-d3d12-probe ${d3d12Source} "${dxil}")
    target_link_libraries(origo-rhi-bindless-d3d12-probe PRIVATE d3d12 dxgi dxguid)
    origo_deploy_agility_sdk(origo-rhi-bindless-d3d12-probe)
    origo_source_tree(origo-rhi-bindless-d3d12-probe .)
    set(rhiProbe origo-rhi-bindless-d3d12-device)
    add_bindless_probe(${rhiProbe} ${d3d12RhiSource} "${container}" ${rhiSources}
        "${origo_rhi_test_access}")
    list(APPEND rhiProbes ${rhiProbe})
    target_include_directories(${rhiProbe} PRIVATE .. ../.. ../../d3d12)
    target_include_directories(${rhiProbe} SYSTEM PRIVATE "${origo_d3d12ma_SOURCE_DIR}/include")
    target_link_libraries(${rhiProbe} PRIVATE origo::rhi origo_rhi_result_test_support)
    origo_deploy_agility_sdk(${rhiProbe})
    if(BUILD_TESTING)
        set_tests_properties(${rhiProbe} ${rhiProbe}-default-capacity ${rhiProbe}-pipeline-bindings
            ${rhiProbe}-draw-vertex-counts ${rhiProbe}-color-attachment-lifetime
            ${rhiProbe}-draw-system-values ${rhiProbe}-generated-vertices ${rhiProbe}-vertex-pulling
            ${rhiProbe}-reverse-z ${rhiProbe}-dual-stage-sampling ${rhiProbe}-depth-attachments
            ${rhiProbe}-attachment-blend
            ${rhiProbe}-draw-binding-replacement PROPERTIES
            FAIL_REGULAR_EXPRESSION "ORIGO_D3D12_VALIDATION .* failed:")
    endif()
    if(BUILD_TESTING AND ORIGO_DEPLOY_D3D12_DEBUG_LAYER)
        set_tests_properties(origo-rhi-bindless-d3d12-probe
            origo-rhi-bindless-d3d12-probe-default-capacity ${rhiProbe} ${rhiProbe}-default-capacity
            ${rhiProbe}-pipeline-bindings ${rhiProbe}-draw-vertex-counts
            ${rhiProbe}-color-attachment-lifetime ${rhiProbe}-draw-system-values
            ${rhiProbe}-generated-vertices ${rhiProbe}-vertex-pulling ${rhiProbe}-reverse-z
            ${rhiProbe}-dual-stage-sampling ${rhiProbe}-depth-attachments
            ${rhiProbe}-attachment-blend ${rhiProbe}-draw-binding-replacement PROPERTIES
            ENVIRONMENT "ORIGO_D3D12_DEBUG_LAYER=1")
    endif()
else()
    origo_exclude_sources(${d3d12Source} ${d3d12RhiSource})
endif()

if(rhiProbes)
    add_library(origo-rhi-bindless-shaders INTERFACE ${shaderAbiHeaders})
    origo_add_shaders(origo-rhi-bindless-shaders MANIFEST shaders/programs.json
        DEPLOY_DIRECTORY "${shaderDeploy}")
    origo_source_tree(origo-rhi-bindless-shaders .)
    set_property(TARGET origo-rhi-bindless-shaders PROPERTY FOLDER "Build Infrastructure/Shaders")
    foreach(probe IN LISTS rhiProbes)
        target_link_libraries(${probe} PRIVATE origo-rhi-bindless-shaders)
        origo_source_tree(${probe} .)
    endforeach()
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
            list(APPEND validationOptions --dxc-tools "${ORIGO_DXC_BIN}/dxc.exe" "${ORIGO_DXC_BIN}/dxv.exe")
        endif()
        add_test(NAME origo-rhi-bindless-artifact
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/check_bindless_artifact.py"
                --shaderc "${shaderc}" --container "${container}" --scratch "${CMAKE_CURRENT_BINARY_DIR}"
                --include "${PROJECT_SOURCE_DIR}/src/shader/include" ${validationOptions})
    endif()
endif()
