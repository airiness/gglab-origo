option(ORIGO_BUILD_BINDLESS_ABI_PROBE "Build the native Windows bindless ABI probe" OFF)

set(commonSources BindlessAbiProbe.cpp BindlessAbiProbe.h BindlessAbiProbe.slang)
set(vulkanSource VulkanBindlessAbiProbe.cpp)
set(d3d12Source D3D12BindlessAbiProbe.cpp)
if(NOT ORIGO_BUILD_BINDLESS_ABI_PROBE)
    origo_exclude_sources(${commonSources} ${vulkanSource} ${d3d12Source})
    return()
endif()

if(NOT WIN32 OR CMAKE_CROSSCOMPILING OR NOT CMAKE_SYSTEM_PROCESSOR MATCHES "^(AMD64|amd64|x86_64)$"
   OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8 OR CMAKE_GENERATOR_PLATFORM MATCHES "^[Aa][Rr][Mm]")
    message(FATAL_ERROR "The native bindless ABI probe uses the locked Windows x64 shader tools")
endif()

include("${PROJECT_SOURCE_DIR}/cmake/Slang.cmake")
set(slangc "${origo_slang_SOURCE_DIR}/bin/slangc.exe")
set(shaderSource "${CMAKE_CURRENT_SOURCE_DIR}/BindlessAbiProbe.slang")

function(add_bindless_probe backend source bytecode)
    set(target "origo-rhi-bindless-${backend}-probe")
    add_executable(${target} ${commonSources} ${source} "${bytecode}")
    target_compile_features(${target} PRIVATE cxx_std_20)
    origo_set_msvc_options(${target})
    set_property(TARGET ${target} PROPERTY FOLDER "Tests")
    if(BUILD_TESTING)
        add_test(NAME ${target} COMMAND ${target} "${bytecode}")
        add_test(NAME ${target}-default-capacity COMMAND ${target} "${bytecode}" --default-capacity)
        set_tests_properties(${target} ${target}-default-capacity PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 45
            WORKING_DIRECTORY "${PROJECT_BINARY_DIR}")
    endif()
endfunction()

if(ORIGO_ENABLE_VULKAN)
    set(spirv "${CMAKE_CURRENT_BINARY_DIR}/BindlessAbiProbe.spv")
    add_custom_command(OUTPUT "${spirv}"
        COMMAND "${slangc}" "${shaderSource}" -entry main -target spirv -profile spirv_1_6
                -emit-spirv-directly -bindless-space-index 0 -O3 -o "${spirv}"
        DEPENDS "${shaderSource}" "${slangc}" VERBATIM)
    add_bindless_probe(vulkan ${vulkanSource} "${spirv}")
    target_link_libraries(origo-rhi-bindless-vulkan-probe PRIVATE origo_vulkan_loader)
    origo_source_tree(origo-rhi-bindless-vulkan-probe .)
else()
    origo_exclude_sources(${vulkanSource})
endif()

if(ORIGO_ENABLE_D3D12)
    include("${PROJECT_SOURCE_DIR}/cmake/Dxc.cmake")
    set(dxil "${CMAKE_CURRENT_BINARY_DIR}/BindlessAbiProbe.dxil")
    add_custom_command(OUTPUT "${dxil}"
        COMMAND "${slangc}" "${shaderSource}" -entry main -target dxil -profile sm_6_6
                -dxc-path "${ORIGO_DXC_BIN}" -O3 -o "${dxil}"
        COMMAND "${ORIGO_DXC_BIN}/dxv.exe" "${dxil}"
        DEPENDS "${shaderSource}" "${slangc}" "${ORIGO_DXC_BIN}/dxcompiler.dll"
                "${ORIGO_DXC_BIN}/dxil.dll" "${ORIGO_DXC_BIN}/dxv.exe" VERBATIM)
    add_bindless_probe(d3d12 ${d3d12Source} "${dxil}")
    target_link_libraries(origo-rhi-bindless-d3d12-probe PRIVATE d3d12 dxgi dxguid)
    origo_deploy_agility_sdk(origo-rhi-bindless-d3d12-probe)
    origo_source_tree(origo-rhi-bindless-d3d12-probe .)
    if(BUILD_TESTING AND ORIGO_DEPLOY_D3D12_DEBUG_LAYER)
        set_tests_properties(origo-rhi-bindless-d3d12-probe
            origo-rhi-bindless-d3d12-probe-default-capacity PROPERTIES
            ENVIRONMENT "ORIGO_D3D12_DEBUG_LAYER=1")
    endif()
else()
    origo_exclude_sources(${d3d12Source})
endif()
