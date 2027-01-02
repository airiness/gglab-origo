function(origo_get_shader_versions protocol container)
    # The tool protocol covers CLI, manifests, generated headers, IDs and layout signatures.
    set(${protocol} 6 PARENT_SCOPE)
    # Report the newest supported format. Programs without mesh still use the original format.
    set(${container} 2 PARENT_SCOPE)
endfunction()

function(origo_configure_shader_versions target)
    origo_get_shader_versions(toolProtocolVersion containerFormatVersion)
    set(generated "${CMAKE_CURRENT_BINARY_DIR}/generated/${target}")
    configure_file("${CMAKE_CURRENT_FUNCTION_LIST_DIR}/ShaderVersions.h.in"
                   "${generated}/ShaderVersions.h" @ONLY)
    target_include_directories(${target} PRIVATE "${generated}")
endfunction()
