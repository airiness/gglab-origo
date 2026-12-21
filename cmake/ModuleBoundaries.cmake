# Check configured targets, including private links of static libraries. The include
# checker separately covers source files omitted by the current build options.
function(origo_check_links target)
    if(NOT TARGET ${target})
        return()
    endif()
    cmake_parse_arguments(PARSE_ARGV 1 allow "" "" "PUBLIC;PRIVATE")
    foreach(property IN ITEMS LINK_LIBRARIES INTERFACE_LINK_LIBRARIES)
        get_property(links TARGET ${target} PROPERTY ${property})
        foreach(link IN LISTS links)
            # Static libraries forward private links solely for final linkage.
            set(allowed ${allow_PUBLIC})
            if(property STREQUAL "LINK_LIBRARIES")
                list(APPEND allowed ${allow_PRIVATE})
            elseif(link MATCHES "^\\$<LINK_ONLY:([^>]+)>$")
                set(link "${CMAKE_MATCH_1}")
                list(APPEND allowed ${allow_PRIVATE})
            endif()
            if(TARGET "${link}")
                get_target_property(link "${link}" NAME)
            endif()
            if(NOT link IN_LIST allowed)
                message(FATAL_ERROR "Unexpected dependency of ${target} in ${property}: ${link}")
            endif()
        endforeach()
    endforeach()
endfunction()

origo_check_links(origo_core)
origo_check_links(origo_math PUBLIC origo_core)
origo_check_links(origo_shader PRIVATE origo_core)
origo_check_links(origo_profiling_api PUBLIC origo_core)
origo_check_links(origo_profiling PUBLIC origo_profiling_api PRIVATE origo_core)
origo_check_links(origo_rhi PUBLIC origo_core PRIVATE origo_rhi_vulkan origo_rhi_d3d12)
origo_check_links(origo_rendergraph PUBLIC origo_core origo_rhi origo_profiling_api)
origo_check_links(origo_render PUBLIC origo_core origo_math PRIVATE origo_shader origo_rendergraph)
origo_check_links(origo_render_session PUBLIC origo_render origo_rhi origo_rendergraph
    PRIVATE origo_shader)
origo_check_links(origo_profile_inspection PUBLIC origo_profiling origo_rendergraph)
origo_check_links(origo_profiler_panel PUBLIC origo_profile_inspection origo_imgui
    PRIVATE origo_graph_inspector)
origo_check_links(origo_graph_profile PUBLIC origo_profiling origo_rendergraph PRIVATE origo_core)
origo_check_links(origo_measurement_report PUBLIC origo_profiling nlohmann_json
    nlohmann_json::nlohmann_json PRIVATE origo_core)

# White-box tests may link these runtimes and their own fixtures. The runtimes expose
# no test dependencies, and a headless Viewer cannot acquire the window stack.
set(viewerOptionalLinks)
set(overlayProfileLinks)
if(ORIGO_ENABLE_PROFILING AND TARGET origo_profiling)
    set(viewerOptionalLinks origo_profiling origo_graph_profile origo_measurement_report)
    set(overlayProfileLinks origo_app_entry origo_profiler_panel origo_graph_profile origo_measurement_report)
    if(ORIGO_BUILD_VIEWER_WINDOW)
        list(APPEND viewerOptionalLinks origo_profiler_panel)
    endif()
endif()
if(ORIGO_BUILD_VIEWER_WINDOW)
    list(APPEND viewerOptionalLinks origo_app_imgui origo_graph_inspector)
endif()
origo_check_links(origo-viewer-runtime PUBLIC origo_app_entry PRIVATE origo_render_session
    origo_platform_process origo_viewer_geometry nlohmann_json nlohmann_json::nlohmann_json
    ${viewerOptionalLinks})
origo_check_links(origo-hub-launch PUBLIC origo_app_entry origo_rhi
    PRIVATE origo_platform origo-viewer-runtime nlohmann_json nlohmann_json::nlohmann_json)
origo_check_links(origo-hub PRIVATE origo_app_imgui origo_platform_process origo-hub-launch)
origo_check_links(origo-sandbox-overlay PUBLIC origo_imgui_renderer origo_graph_inspector
    origo-sandbox-cases origo_app_input PRIVATE ${overlayProfileLinks})

if(BUILD_TESTING)
    foreach(target IN ITEMS origo_profiling_api origo_profiling origo_graph_profile
            origo_measurement_report origo_profile_inspection origo_profiler_panel)
        if(TARGET ${target})
            set_property(TARGET ${target} PROPERTY VERIFY_INTERFACE_HEADER_SETS ON)
        endif()
    endforeach()
endif()
