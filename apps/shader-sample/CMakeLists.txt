set(shaderSource "${CMAKE_CURRENT_SOURCE_DIR}/shaders/WriteBuffer.slang")
set(shaderDirectory "${CMAKE_CURRENT_BINARY_DIR}/generated/$<CONFIG>")
set(runDirectory "${CMAKE_CURRENT_BINARY_DIR}/run/$<CONFIG>")
set(deployDirectory "${runDirectory}/shaders")
set(shaderStamp "${shaderDirectory}/WriteBuffer.stamp")
set(compilerArguments)
set(compilerDependencies)
set(extensions)
if(ORIGO_ENABLE_VULKAN)
    list(APPEND compilerArguments --spirv)
    list(APPEND extensions spv)
endif()
if(ORIGO_ENABLE_D3D12)
    list(APPEND compilerArguments --dxil "${ORIGO_DXC_BIN}")
    list(APPEND compilerDependencies "${ORIGO_DXC_BIN}/dxcompiler.dll" "${ORIGO_DXC_BIN}/dxil.dll")
    list(APPEND extensions dxil)
endif()
set(bytecode)
foreach(extension IN LISTS extensions)
    list(APPEND bytecode "${shaderDirectory}/WriteBuffer.${extension}")
endforeach()
add_custom_command(
    OUTPUT "${shaderStamp}"
    BYPRODUCTS "${shaderDirectory}/WriteBuffer.h" ${bytecode}
    COMMAND origo-shaderc --source "${shaderSource}" --output-directory "${shaderDirectory}"
        --stamp "${shaderStamp}" --configuration "$<CONFIG>" ${compilerArguments}
    COMMAND ${CMAKE_COMMAND} -E touch "${shaderStamp}"
    DEPENDS origo-shaderc "${shaderSource}" ${compilerDependencies}
    DEPFILE "${shaderDirectory}/WriteBuffer.d"
    COMMENT "Compiling WriteBuffer shader"
    VERBATIM
)
add_custom_target(origo-shader-sample-bytecode DEPENDS "${shaderStamp}")
set_property(TARGET origo-shader-sample-bytecode PROPERTY FOLDER "Apps")

set(deployedBytecode)
foreach(extension IN LISTS extensions)
    set(destination "${deployDirectory}/WriteBuffer.${extension}")
    add_custom_command(
        OUTPUT "${destination}"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${deployDirectory}"
        COMMAND ${CMAKE_COMMAND} -E copy "${shaderDirectory}/WriteBuffer.${extension}" "${destination}"
        DEPENDS "${shaderDirectory}/WriteBuffer.${extension}"
        COMMENT "Deploying WriteBuffer.${extension}"
        VERBATIM
    )
    list(APPEND deployedBytecode "${destination}")
endforeach()
add_custom_target(origo-shader-sample-deploy DEPENDS ${deployedBytecode})
add_dependencies(origo-shader-sample-deploy origo-shader-sample-bytecode)
set_property(TARGET origo-shader-sample-deploy PROPERTY FOLDER "Apps")

add_executable(origo-shader-sample
    Main.cpp
    shaders/WriteBuffer.slang
    shaders/sample_value.slang
    shaders/sample_constants.slangh
)
target_compile_features(origo-shader-sample PRIVATE cxx_std_20)
target_include_directories(origo-shader-sample PRIVATE "${shaderDirectory}")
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
