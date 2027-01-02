# Save the target inventory even if the requested provider is missing.
set(report "${CMAKE_CURRENT_BINARY_DIR}/dependencies.txt")
file(WRITE "${report}" "request=${REQUEST}\nprovider=origo::${component}\n")
get_property(modules DIRECTORY "${ORIGO_SOURCE_DIR}" PROPERTY SUBDIRECTORIES)
file(APPEND "${report}" "modules=${modules}\n")
foreach(option IN ITEMS BUILD_TESTING ORIGO_BUILD_HUB ORIGO_BUILD_VIEWER ORIGO_BUILD_VIEWER_WINDOW
        ORIGO_ENABLE_VULKAN ORIGO_ENABLE_D3D12 ORIGO_RHI_WINDOW ORIGO_BUILD_APP_PACING ORIGO_APP_COMPONENTS ORIGO_BUILD_PROFILING
        ORIGO_ENABLE_PROFILING ORIGO_BUILD_CAPTURE ORIGO_BUILD_CAPTURE_IO ORIGO_BUILD_RENDER
        ORIGO_BUILD_RENDERGRAPH ORIGO_BUILD_SHADERC ORIGO_SHADERC_EXECUTABLE
        ORIGO_BUILD_MATH ORIGO_BUILD_PROFILING_API ORIGO_BUILD_COMPOSITION_TESTS)
    file(APPEND "${report}" "${option}=${${option}}\n")
endforeach()
if(COMMAND FetchContent_GetProperties)
    foreach(package IN ITEMS origo_vulkan_headers origo_vulkan_loader origo_vma origo_glm
            nlohmann_json origo_slang origo_dxc origo_imgui)
        FetchContent_GetProperties("${package}" POPULATED used SOURCE_DIR location)
        if(used)
            file(APPEND "${report}" "${package}=${location}\n")
        endif()
    endforeach()
endif()

set(components core shader math rhi rendergraph render render_session profiling_api profiling
        platform platform_process platform_file_version app_pacing app window_submission app_imgui imgui_input app_input app_entry
        graph_profile measurement_report capture capture_io graph_capture profile_projection
        imgui_renderer graph_inspector profile_inspection profiler_panel viewer "${component}")
list(REMOVE_DUPLICATES components)
foreach(name IN LISTS components)
    set(target "origo::${name}")
    if(TARGET "${target}")
        file(APPEND "${report}" "\n[${target}]\n")
        foreach(property IN ITEMS INTERFACE_HEADER_SETS HEADER_SET INTERFACE_INCLUDE_DIRECTORIES
                INTERFACE_LINK_LIBRARIES LINK_LIBRARIES ORIGO_SHADER_PROFILES
                ORIGO_SHADERC_COMMAND ORIGO_SHADER_DEPLOY_DIRECTORY ORIGO_SCENE_RASTER_PROGRAMS ORIGO_IMGUI_PROGRAM)
            get_property(value TARGET "${target}" PROPERTY "${property}")
            if(value)
                file(APPEND "${report}" "${property}=${value}\n")
            endif()
        endforeach()
    endif()
endforeach()

function(require_public_header target header)
    get_property(publicSets TARGET "${target}" PROPERTY INTERFACE_HEADER_SETS)
    get_property(files TARGET "${target}" PROPERTY HEADER_SET)
    get_property(roots TARGET "${target}" PROPERTY HEADER_DIRS)
    foreach(root IN LISTS roots)
        if("HEADERS" IN_LIST publicSets AND "${root}/${header}" IN_LIST files)
            set(check "${CMAKE_CURRENT_BINARY_DIR}/headers/${header}.cpp")
            file(CONFIGURE OUTPUT "${check}" CONTENT "#include <${header}>\n")
            target_sources(consumer PRIVATE "${check}")
            return()
        endif()
    endforeach()
    message(FATAL_ERROR "${header} is not declared by ${target} in FILE_SET HEADERS")
endfunction()
