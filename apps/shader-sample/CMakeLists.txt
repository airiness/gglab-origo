set(manifests "${CMAKE_CURRENT_SOURCE_DIR}/shaders/programs.json")
set(shaderDirectory "${CMAKE_CURRENT_BINARY_DIR}/generated/$<CONFIG>")
set(runDirectory "${CMAKE_CURRENT_BINARY_DIR}/run/$<CONFIG>")
set(deployDirectory "${runDirectory}/shaders")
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
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${manifests})
foreach(manifest IN LISTS manifests)
    list(APPEND compilerArguments --manifest "${manifest}")
endforeach()

set(artifactNames)
set(shaderSources)
set(stamps)
set(deployedContainers)
foreach(manifest IN LISTS manifests)
    file(READ "${manifest}" json)
    string(JSON shaderNamespace GET "${json}" namespace)
    if(NOT shaderNamespace MATCHES "^[A-Z][A-Za-z0-9_]*(::[A-Z][A-Za-z0-9_]*)*$"
       OR shaderNamespace MATCHES "__")
        message(FATAL_ERROR "${manifest}: invalid shader namespace '${shaderNamespace}'")
    endif()
    string(REPLACE "::" "/" shaderNamespacePath "${shaderNamespace}")
    get_filename_component(manifestDirectory "${manifest}" DIRECTORY)
    string(JSON programCount LENGTH "${json}" programs)
    if(programCount EQUAL 0)
        continue()
    endif()
    math(EXPR lastProgram "${programCount} - 1")
    foreach(index RANGE ${lastProgram})
        string(JSON program GET "${json}" programs ${index} name)
        string(JSON shaderSource GET "${json}" programs ${index} source)
        if(NOT program MATCHES "^[A-Z][A-Za-z0-9_]*$" OR program MATCHES "__")
            message(FATAL_ERROR "${manifest}: invalid shader program name '${program}'")
        endif()
        if(IS_ABSOLUTE "${shaderSource}" OR shaderSource MATCHES "[:;\\\\]"
           OR shaderSource MATCHES [[\$<]] OR shaderSource MATCHES "(^|/)[.][.](/|$)"
           OR NOT shaderSource MATCHES "[.]slang$")
            message(FATAL_ERROR "${manifest}: program source must be a relative .slang path")
        endif()
        set(qualifiedName "${shaderNamespace}::${program}")
        string(TOLOWER "${qualifiedName}" artifactName)
        if(artifactName IN_LIST artifactNames)
            message(FATAL_ERROR "${manifest}: duplicate shader artifact for '${qualifiedName}'")
        endif()
        list(APPEND artifactNames "${artifactName}")
        cmake_path(ABSOLUTE_PATH shaderSource BASE_DIRECTORY "${manifestDirectory}" NORMALIZE)
        list(APPEND shaderSources "${shaderSource}")
        set(outputDirectory "${shaderDirectory}/${shaderNamespacePath}")
        set(stamp "${outputDirectory}/${program}.stamp")
        set(container "${outputDirectory}/${program}.orsc")
        set(deployedContainer "${deployDirectory}/${shaderNamespacePath}/${program}.orsc")
        add_custom_command(
            OUTPUT "${stamp}"
            BYPRODUCTS "${outputDirectory}/${program}.h" "${container}"
            COMMAND origo-shaderc --program "${qualifiedName}" --output-directory "${outputDirectory}"
                --stamp "${stamp}" --configuration "$<CONFIG>" ${compilerArguments}
            COMMAND ${CMAKE_COMMAND} -E touch "${stamp}"
            DEPENDS origo-shaderc "${shaderSource}" ${manifests} ${compilerDependencies}
            DEPFILE "${outputDirectory}/${program}.d"
            COMMENT "Compiling ${qualifiedName} shader"
            VERBATIM
        )
        add_custom_command(
            OUTPUT "${deployedContainer}"
            COMMAND ${CMAKE_COMMAND} "-DINPUT=${container}" "-DOUTPUT=${deployedContainer}"
                -P "${deployScript}"
            DEPENDS "${container}" "${deployScript}"
            COMMENT "Deploying ${qualifiedName}.orsc"
            VERBATIM
        )
        list(APPEND stamps "${stamp}")
        list(APPEND deployedContainers "${deployedContainer}")
    endforeach()
endforeach()
add_custom_target(origo-shader-sample-bytecode DEPENDS ${stamps})
set_property(TARGET origo-shader-sample-bytecode PROPERTY FOLDER "Apps")
add_custom_target(origo-shader-sample-deploy DEPENDS ${deployedContainers})
add_dependencies(origo-shader-sample-deploy origo-shader-sample-bytecode)
set_property(TARGET origo-shader-sample-deploy PROPERTY FOLDER "Apps")

add_executable(origo-shader-sample
    Main.cpp
    ${manifests}
    ${shaderSources}
    shaders/SharedLayout.h
    shaders/sample_boost.slangh
    shaders/sample_value.slang
    shaders/sample_constants.slangh
)
target_compile_features(origo-shader-sample PRIVATE cxx_std_20)
target_compile_definitions(origo-shader-sample PRIVATE
    ORIGO_SHADER_SAMPLE_SPIRV=$<BOOL:${ORIGO_ENABLE_VULKAN}>
    ORIGO_SHADER_SAMPLE_DXIL=$<BOOL:${ORIGO_ENABLE_D3D12}>
)
target_include_directories(origo-shader-sample PRIVATE "${shaderDirectory}" shaders)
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
if(BUILD_TESTING)
    add_test(NAME origo-shader-sample COMMAND origo-shader-sample)
    find_package(Python3 3.8 REQUIRED COMPONENTS Interpreter)
    set(layoutProfiles)
    if(ORIGO_ENABLE_VULKAN)
        list(APPEND layoutProfiles --spirv)
    endif()
    if(ORIGO_ENABLE_D3D12)
        list(APPEND layoutProfiles --dxc "${ORIGO_DXC_BIN}")
    endif()
    add_test(NAME origo-shader-shared-layout
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/verify_shared_layout.py"
            --shaderc "$<TARGET_FILE:origo-shaderc>"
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
