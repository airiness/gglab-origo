include("${CMAKE_CURRENT_LIST_DIR}/ShaderVersions.cmake")

function(origo_get_backend_shader_profile backend outProfile)
    if(backend STREQUAL "vulkan")
        set(profile spirv_1_6)
    elseif(backend STREQUAL "d3d12")
        set(profile sm_6_6)
    else()
        message(FATAL_ERROR "Unknown RHI backend '${backend}'.")
    endif()
    set(${outProfile} "${profile}" PARENT_SCOPE)
endfunction()

# Return enabled backends with a matching shader profile in backend order, not profile order.
function(origo_get_shader_backends outBackends profiles)
    set(backends)
    foreach(backend IN ITEMS vulkan d3d12)
        string(TOUPPER "${backend}" backendUpper)
        origo_get_backend_shader_profile("${backend}" profile)
        if(ORIGO_ENABLE_${backendUpper} AND profile IN_LIST profiles)
            list(APPEND backends "${backend}")
        endif()
    endforeach()
    set(${outBackends} "${backends}" PARENT_SCOPE)
endfunction()

function(origo_configure_shader_profiles)
    set(supportedProfiles spirv_1_6 sm_6_6)
    set(profiles "${ORIGO_SHADER_PROFILES}")
    if("${profiles}" STREQUAL "")
        origo_get_shader_backends(backends "${supportedProfiles}")
        foreach(backend IN LISTS backends)
            origo_get_backend_shader_profile("${backend}" profile)
            list(APPEND profiles "${profile}")
        endforeach()
    endif()
    foreach(profile IN LISTS profiles)
        if(NOT profile IN_LIST supportedProfiles)
            message(FATAL_ERROR "Unsupported ORIGO_SHADER_PROFILES entry '${profile}'. "
                                "Use spirv_1_6, sm_6_6, or a list of both.")
        endif()
    endforeach()
    list(REMOVE_DUPLICATES profiles)
    set_property(TARGET origo_shader PROPERTY ORIGO_SHADER_PROFILES "${profiles}")
endfunction()

function(origo_enable_shaderc)
    if(TARGET origo-shaderc)
        return()
    endif()
    get_property(profiles TARGET origo_shader PROPERTY ORIGO_SHADER_PROFILES)
    if(NOT profiles)
        message(FATAL_ERROR "Building origo-shaderc requires at least one shader profile. "
                            "Set ORIGO_SHADER_PROFILES or enable an RHI backend.")
    endif()
    if(NOT WIN32 OR CMAKE_CROSSCOMPILING OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8
       OR NOT CMAKE_SYSTEM_PROCESSOR MATCHES "^(AMD64|amd64|x86_64)$"
       OR CMAKE_GENERATOR_PLATFORM MATCHES "^[Aa][Rr][Mm]")
        message(FATAL_ERROR "The in-tree shaderc requires a native Windows x64 build. "
                            "Set ORIGO_SHADERC_EXECUTABLE to a compatible host tool.")
    endif()
    get_target_property(buildRoot origo_shader ORIGO_SHADERC_BUILD_ROOT)
    # A call from a consumer directory still uses Origo's own artifact paths.
    foreach(config IN LISTS CMAKE_CONFIGURATION_TYPES ITEMS "${CMAKE_BUILD_TYPE}")
        string(TOUPPER "${config}" configUpper)
        foreach(kind IN ITEMS ARCHIVE RUNTIME)
            set(property "${kind}_OUTPUT_DIRECTORY_${configUpper}")
            get_property(CMAKE_${property} TARGET origo_shader PROPERTY "${property}")
        endforeach()
    endforeach()
    foreach(kind IN ITEMS ARCHIVE RUNTIME)
        get_property(CMAKE_${kind}_OUTPUT_DIRECTORY
                     TARGET origo_shader PROPERTY "${kind}_OUTPUT_DIRECTORY")
    endforeach()
    add_subdirectory("${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../tools/shaderc"
                     "${buildRoot}/tools/shaderc")
endfunction()

function(origo_check_shaderc executable)
    origo_get_shader_versions(expectedProtocol expectedContainer)
    string(JOIN ", " requestedProfiles ${ARGN})
    set(context "ORIGO_SHADERC_EXECUTABLE '${executable}' (requested profiles: ${requestedProfiles})")
    if(NOT EXISTS "${executable}" OR IS_DIRECTORY "${executable}")
        message(FATAL_ERROR "${context}: host executable does not exist")
    endif()
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${executable}")
    execute_process(COMMAND "${executable}" --version
        RESULT_VARIABLE status OUTPUT_VARIABLE version ERROR_VARIABLE diagnostic
        OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_STRIP_TRAILING_WHITESPACE TIMEOUT 20)
    if(NOT "${status}" STREQUAL "0")
        message(FATAL_ERROR "${context}: --version failed (${status})\n${version}\n${diagnostic}")
    endif()
    if(NOT version MATCHES "^origo-shaderc protocol=([0-9]+) container=([0-9]+)$")
        message(FATAL_ERROR "${context}: invalid --version response '${version}'; expected "
                            "'origo-shaderc protocol=${expectedProtocol} container=${expectedContainer}'")
    endif()
    set(protocol "${CMAKE_MATCH_1}")
    set(container "${CMAKE_MATCH_2}")
    if(NOT "${protocol}" STREQUAL "${expectedProtocol}")
        message(FATAL_ERROR "${context}: shaderc tool protocol mismatch "
                            "(expected ${expectedProtocol}, actual ${protocol})")
    endif()
    if(NOT "${container}" STREQUAL "${expectedContainer}")
        message(FATAL_ERROR "${context}: shader container format mismatch "
                            "(expected ${expectedContainer}, actual ${container})")
    endif()
    foreach(profile IN LISTS ARGN)
        execute_process(COMMAND "${executable}" --check-profile "${profile}"
            RESULT_VARIABLE status OUTPUT_VARIABLE output ERROR_VARIABLE diagnostic
            OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_STRIP_TRAILING_WHITESPACE TIMEOUT 20)
        if(NOT "${status}" STREQUAL "0")
            message(FATAL_ERROR "${context}: profile '${profile}' check failed (${status})\n"
                                "${output}\n${diagnostic}")
        endif()
        message(STATUS "Shader compiler '${executable}' supports ${profile}\n${output}")
    endforeach()
endfunction()

function(origo_add_shaders target)
    cmake_parse_arguments(PARSE_ARGV 1 args "" "MANIFEST;DEPLOY_DIRECTORY" "")
    if(args_UNPARSED_ARGUMENTS OR args_KEYWORDS_MISSING_VALUES OR NOT args_MANIFEST)
        message(FATAL_ERROR "Usage: origo_add_shaders(<target> MANIFEST <file> [DEPLOY_DIRECTORY <dir>])")
    endif()
    if(NOT TARGET "${target}")
        message(FATAL_ERROR "origo_add_shaders: unknown target '${target}'")
    endif()
    get_target_property(targetType "${target}" TYPE)
    get_target_property(aliasedTarget "${target}" ALIASED_TARGET)
    get_target_property(importedTarget "${target}" IMPORTED)
    if(aliasedTarget OR importedTarget OR NOT targetType MATCHES "^(EXECUTABLE|STATIC_LIBRARY|SHARED_LIBRARY|MODULE_LIBRARY|OBJECT_LIBRARY|INTERFACE_LIBRARY)$")
        message(FATAL_ERROR "origo_add_shaders: '${target}' must be a local executable or library")
    endif()
    get_target_property(generated "${target}" ORIGO_SHADER_GENERATED_DIRECTORY)
    if(generated)
        message(FATAL_ERROR "origo_add_shaders: '${target}' already has a shader manifest")
    endif()

    set(manifest "${args_MANIFEST}")
    cmake_path(ABSOLUTE_PATH manifest NORMALIZE)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${manifest}")
    file(READ "${manifest}" json)
    string(JSON shaderNamespace GET "${json}" namespace)
    if(NOT shaderNamespace MATCHES "^[A-Z][A-Za-z0-9_]*(::[A-Z][A-Za-z0-9_]*)*$"
       OR shaderNamespace MATCHES "__")
        message(FATAL_ERROR "${manifest}: invalid shader namespace '${shaderNamespace}'")
    endif()
    string(REPLACE "::" "/" namespacePath "${shaderNamespace}")
    get_filename_component(manifestDirectory "${manifest}" DIRECTORY)
    string(JSON programCount LENGTH "${json}" programs)

    get_target_property(targetBinaryDir "${target}" BINARY_DIR)
    set(shaderDirectory "${targetBinaryDir}/generated/${target}/$<CONFIG>")
    set(digestDirectory "${targetBinaryDir}/shader-digests/${target}/$<CONFIG>")
    set(deployDirectory "${args_DEPLOY_DIRECTORY}")
    if(NOT deployDirectory)
        set(deployDirectory "${targetBinaryDir}")
        get_property(multiConfig GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
        if(multiConfig)
            set(deployDirectory "${deployDirectory}/$<CONFIG>")
        endif()
    endif()
    cmake_path(ABSOLUTE_PATH deployDirectory BASE_DIRECTORY "${targetBinaryDir}" NORMALIZE)
    set_target_properties("${target}" PROPERTIES
        ORIGO_SHADER_GENERATED_DIRECTORY "${shaderDirectory}"
        ORIGO_SHADER_DIGEST_DIRECTORY "${digestDirectory}"
        ORIGO_SHADER_DEPLOY_DIRECTORY "${deployDirectory}"
    )
    target_sources("${target}" PRIVATE "${manifest}")
    # Interface owners share the generated headers and their build dependency with consumers.
    set(includeScope PRIVATE)
    if(targetType STREQUAL "INTERFACE_LIBRARY")
        set(includeScope INTERFACE)
    endif()
    target_include_directories("${target}" ${includeScope} "${shaderDirectory}" "${manifestDirectory}")
    if(programCount EQUAL 0)
        return()
    endif()

    get_property(profiles TARGET origo_shader PROPERTY ORIGO_SHADER_PROFILES)
    if(NOT profiles)
        message(FATAL_ERROR "origo_add_shaders(${target}): no shader profile is enabled for '${manifest}'. "
                            "Set ORIGO_SHADER_PROFILES or enable an RHI backend.")
    endif()
    set(compilerArguments)
    if("spirv_1_6" IN_LIST profiles)
        list(APPEND compilerArguments --spirv)
    endif()
    if("sm_6_6" IN_LIST profiles)
        list(APPEND compilerArguments --dxil)
    endif()
    if(ORIGO_SHADERC_EXECUTABLE)
        set(shaderc "${ORIGO_SHADERC_EXECUTABLE}")
        cmake_path(ABSOLUTE_PATH shaderc NORMALIZE)
        origo_check_shaderc("${shaderc}" ${profiles})
        set(compilerDependencies "${shaderc}")
    else()
        origo_enable_shaderc()
        set(shaderc "$<TARGET_FILE:origo-shaderc>")
        set(compilerDependencies origo-shaderc)
        get_property(components TARGET origo-shaderc PROPERTY ORIGO_SHADERC_COMPONENTS)
        list(APPEND compilerDependencies ${components})
    endif()
    set_property(TARGET "${target}" PROPERTY ORIGO_SHADERC_COMMAND "${shaderc}")

    set(outputDirectory "${shaderDirectory}/${namespacePath}")
    set(digests "${digestDirectory}/${namespacePath}")
    set(recordScript "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/RecordShaderOutputs.cmake")
    set(checkScript "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/CheckShaderOutputs.cmake")
    set(guards)
    set(deployScript "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/DeployShader.cmake")
    set(artifactNames)
    set(programNames)
    set(stamps)
    set(deployedContainers)
    math(EXPR lastProgram "${programCount} - 1")
    foreach(index RANGE ${lastProgram})
        string(JSON program GET "${json}" programs ${index} name)
        string(JSON shaderSource GET "${json}" programs ${index} source)
        if(NOT program MATCHES "^[A-Z][A-Za-z0-9_]*$" OR program MATCHES "__")
            message(FATAL_ERROR "${manifest}: invalid shader program name '${program}'")
        endif()
        if(IS_ABSOLUTE "${shaderSource}" OR shaderSource MATCHES "[\":;\\\\]"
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
        list(APPEND programNames "${program}")
        cmake_path(ABSOLUTE_PATH shaderSource BASE_DIRECTORY "${manifestDirectory}" NORMALIZE)
        target_sources("${target}" PRIVATE "${shaderSource}")
        set(stamp "${outputDirectory}/${program}.stamp")
        set(container "${outputDirectory}/${program}.orsc")
        set(pending "${outputDirectory}/pending/${program}")
        set(digest "${digests}/${program}.sha256")
        set(guard "${digests}/${program}.check")
        list(APPEND guards "${guard}")
        set(deployedContainer "${deployDirectory}/${namespacePath}/${program}.orsc")
        add_custom_command(
            OUTPUT "${stamp}"
            BYPRODUCTS "${outputDirectory}/${program}.h" "${container}" "${digest}"
            # A failed compiler must leave no completion mark or reusable staged bytes.
            COMMAND "${CMAKE_COMMAND}" -E rm -f "${stamp}" "${digest}"
                "${pending}.h" "${pending}.d" "${pending}.orsc"
            COMMAND "${shaderc}" ${compilerArguments} --manifest "${manifest}"
                --include-directory "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../src/shader/include"
                --program "${qualifiedName}" --output-directory "${outputDirectory}/pending"
                --stamp "${stamp}" --configuration "$<CONFIG>"
            COMMAND "${CMAKE_COMMAND}" "-DOUTPUT_DIRECTORY=${outputDirectory}"
                "-DDIGEST_DIRECTORY=${digests}" "-DPROGRAM=${program}" -P "${recordScript}"
            DEPENDS ${compilerDependencies} "${shaderSource}" "${manifest}" "${guard}" "${recordScript}"
            DEPFILE "${outputDirectory}/${program}.d"
            COMMENT "Compiling ${qualifiedName} shader"
            VERBATIM
        )
        add_custom_command(
            OUTPUT "${deployedContainer}"
            COMMAND "${CMAKE_COMMAND}" "-DINPUT=${container}" "-DOUTPUT=${deployedContainer}"
                "-DDIGEST=${digest}" -P "${deployScript}"
            DEPENDS "${container}" "${digest}" "${deployScript}"
            COMMENT "Deploying ${qualifiedName}.orsc"
            VERBATIM
        )
        list(APPEND stamps "${stamp}")
        list(APPEND deployedContainers "${deployedContainer}")
    endforeach()
    # Run before timestamp checks. A changed per-program input also invalidates a
    # Ninja edge that was initially clean. Leave all other check files untouched.
    add_custom_target("${target}-shader-output-check"
        COMMAND "${CMAKE_COMMAND}" "-DOUTPUT_DIRECTORY=${outputDirectory}"
            "-DDIGEST_DIRECTORY=${digests}" "-DPROGRAMS=${programNames}" -P "${checkScript}"
        BYPRODUCTS ${guards}
        DEPENDS "${checkScript}"
        VERBATIM
    )
    # Consumers may depend directly on bytecode without building the module deployment.
    add_custom_target("${target}-bytecode"
        COMMAND "${CMAKE_COMMAND}" "-DOUTPUT_DIRECTORY=${outputDirectory}" "-DVERIFY_ONLY=ON"
            "-DDIGEST_DIRECTORY=${digests}" "-DPROGRAMS=${programNames}" -P "${checkScript}"
        DEPENDS ${stamps}
        SOURCES "${recordScript}" "${checkScript}"
        VERBATIM
    )
    add_custom_target("${target}-deploy" DEPENDS ${deployedContainers})
    get_property(origoTopLevel TARGET origo_shader PROPERTY ORIGO_IS_TOP_LEVEL)
    if(origoTopLevel)
        set_property(TARGET "${target}-shader-output-check" "${target}-bytecode" "${target}-deploy"
            PROPERTY FOLDER "Build Infrastructure/Shaders")
    endif()
    add_dependencies("${target}-bytecode" "${target}-shader-output-check")
    add_dependencies("${target}-deploy" "${target}-bytecode")
    add_dependencies("${target}" "${target}-deploy")
endfunction()
