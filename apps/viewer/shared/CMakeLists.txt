# The host has already selected the engine, backends and shader compiler.
if(TARGET origo-viewer-shared OR TARGET origo::viewer_shared)
    message(FATAL_ERROR "Duplicate shared Viewer target at ${CMAKE_CURRENT_SOURCE_DIR}")
endif()
foreach(component IN ITEMS render_session geometry)
    if(NOT TARGET origo::${component})
        message(FATAL_ERROR "Add Origo with origo::${component} before the shared Viewer")
    endif()
endforeach()

add_library(origo-viewer-shared STATIC Courtyard.cpp OrbitCamera.cpp ViewerScene.cpp SceneResult.h)
add_library(origo::viewer_shared ALIAS origo-viewer-shared)
target_sources(origo-viewer-shared PUBLIC FILE_SET HEADERS BASE_DIRS include FILES
    include/origo/viewer/CourtyardShot.h
    include/origo/viewer/OrbitCamera.h
    include/origo/viewer/ViewerScene.h)
target_link_libraries(origo-viewer-shared PUBLIC origo::render_session PRIVATE origo::geometry)
origo_set_msvc_options(origo-viewer-shared)
origo_source_tree(origo-viewer-shared .)
origo_verify_interface_headers(origo-viewer-shared)

# Hosts own deployment. The base courtyard uses the direct raster programs in artifact order.
get_property(programs TARGET origo::render_session PROPERTY ORIGO_SCENE_RASTER_PROGRAMS)
if(NOT programs)
    message(FATAL_ERROR "Shared Viewer requires scene raster programs")
endif()
set_target_properties(origo-viewer-shared PROPERTIES FOLDER "Apps/Viewer"
    ORIGO_SCENE_PROGRAMS "${programs}")
