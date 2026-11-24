set(shaderSource "${CMAKE_CURRENT_SOURCE_DIR}/shaders/WriteBuffer.slang")
set(shaderDirectory "${CMAKE_CURRENT_BINARY_DIR}/generated/$<CONFIG>")
set(runDirectory "${CMAKE_CURRENT_BINARY_DIR}/run/$<CONFIG>")
set(deployDirectory "${runDirectory}/shaders")
set(shaderStamp "${shaderDirectory}/WriteBuffer.stamp")
set(container "${shaderDirectory}/WriteBuffer.orsc")
set(deployedContainer "${deployDirectory}/WriteBuffer.orsc")
set(deployScript "${PROJECT_SOURCE_DIR}/cmake/DeployShader.cmake")
set(compilerArguments)
set(compilerDependencies)
if(ORIGO_ENABLE_VULKAN)
    list(APPEND compilerArguments --spirv)
endif()
if(ORIGO_ENABLE_D3D12)
    list(APPEND compilerArguments --dxil "${ORIGO_DXC_BIN}")
    list(APPEND compilerDependencies "${ORIGO_DXC_BIN}/dxcompiler.dll" "${ORIGO_DXC_BIN}/dxil.dll")
endif()
add_custom_command(
    OUTPUT "${shaderStamp}"
    BYPRODUCTS "${shaderDirectory}/WriteBuffer.h" "${container}"
    COMMAND origo-shaderc --source "${shaderSource}" --output-directory "${shaderDirectory}"
        --stamp "${shaderStamp}" --configuration "$<CONFIG>"
        --program-id 0x179489426b4ad526 --layout-signature 0x2bcf0f14bb8396fa ${compilerArguments}
    COMMAND ${CMAKE_COMMAND} -E touch "${shaderStamp}"
    DEPENDS origo-shaderc "${shaderSource}" ${compilerDependencies}
    DEPFILE "${shaderDirectory}/WriteBuffer.d"
    COMMENT "Compiling WriteBuffer shader"
    VERBATIM
)
add_custom_target(origo-shader-sample-bytecode DEPENDS "${shaderStamp}")
set_property(TARGET origo-shader-sample-bytecode PROPERTY FOLDER "Apps")

add_custom_command(
    OUTPUT "${deployedContainer}"
    COMMAND ${CMAKE_COMMAND} "-DINPUT=${container}" "-DOUTPUT=${deployedContainer}" -P "${deployScript}"
    DEPENDS "${container}" "${deployScript}"
    COMMENT "Deploying WriteBuffer.orsc"
    VERBATIM
)
add_custom_target(origo-shader-sample-deploy DEPENDS "${deployedContainer}")
add_dependencies(origo-shader-sample-deploy origo-shader-sample-bytecode)
set_property(TARGET origo-shader-sample-deploy PROPERTY FOLDER "Apps")

add_executable(origo-shader-sample
    Main.cpp
    shaders/WriteBuffer.slang
    shaders/sample_value.slang
    shaders/sample_constants.slangh
)
target_compile_features(origo-shader-sample PRIVATE cxx_std_20)
target_compile_definitions(origo-shader-sample PRIVATE
    ORIGO_SHADER_SAMPLE_SPIRV=$<BOOL:${ORIGO_ENABLE_VULKAN}>
    ORIGO_SHADER_SAMPLE_DXIL=$<BOOL:${ORIGO_ENABLE_D3D12}>
)
target_include_directories(origo-shader-sample PRIVATE "${shaderDirectory}")
target_link_libraries(origo-shader-sample PRIVATE origo::shader)
origo_set_msvc_options(origo-shader-sample)
origo_source_tree(origo-shader-sample .)
set_target_properties(origo-shader-sample PROPERTIES
    FOLDER "Apps"
    RUNTIME_OUTPUT_DIRECTORY "${runDirectory}"
)
foreach(config IN LISTS CMAKE_CONFIGURATION_TYPES)
    string(TOUPPER "${config}" configUpper)
    set_property(TARGET origo-shader-sample PROPERTY "RUNTIME_OUTPUT_DIRECTORY_${configUpper}"
        "${runDirectory}")
endforeach()
add_dependencies(origo-shader-sample origo-shader-sample-deploy)
