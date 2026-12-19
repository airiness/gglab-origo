# The standalone Sandbox also builds without a window framework or a graphics UI.
add_library(origo_app_entry INTERFACE)
add_library(origo::app_entry ALIAS origo_app_entry)
target_link_libraries(origo_app_entry INTERFACE origo::core)
target_sources(origo_app_entry INTERFACE
    FILE_SET HEADERS BASE_DIRS include FILES include/origo/app/Run.h)
origo_source_tree(origo_app_entry .)

set(reportHeader include/origo/app/MeasurementReport.h)
if(ORIGO_BUILD_VIEWER AND TARGET origo_profiling AND ORIGO_ENABLE_PROFILING)
    include("${PROJECT_SOURCE_DIR}/cmake/Json.cmake")
    add_library(origo_measurement_report STATIC MeasurementReport.cpp)
    add_library(origo::measurement_report ALIAS origo_measurement_report)
    target_sources(origo_measurement_report PUBLIC FILE_SET HEADERS BASE_DIRS include FILES ${reportHeader})
    target_link_libraries(origo_measurement_report PUBLIC origo::profiling nlohmann_json::nlohmann_json
        PRIVATE origo::core)
    origo_set_msvc_options(origo_measurement_report)
    set_property(TARGET origo_measurement_report PROPERTY FOLDER "Engine/App")
    origo_source_tree(origo_measurement_report .)
else()
    origo_exclude_sources(MeasurementReport.cpp ${reportHeader})
endif()

set(appUiHeaders include/origo/app/ImGuiSession.h include/origo/app/WindowSubmission.h)
set(appUiSources ImGuiSession.cpp WindowSubmission.cpp)
if(NOT ORIGO_BUILD_VIEWER_WINDOW)
    origo_exclude_sources(include/origo/app/Window.h win32/Window.cpp ${appUiHeaders} ${appUiSources})
    return()
endif()

add_library(origo_app STATIC)
add_library(origo::app ALIAS origo_app)
target_link_libraries(origo_app PUBLIC origo::platform origo::rhi)
origo_set_msvc_options(origo_app)
target_sources(origo_app PUBLIC
    FILE_SET HEADERS
    BASE_DIRS include
    FILES include/origo/app/Window.h)
if(WIN32)
    target_sources(origo_app PRIVATE win32/Window.cpp)
endif()
set_property(TARGET origo_app PROPERTY FOLDER "Engine/App")
origo_source_tree(origo_app .)

add_library(origo_app_imgui STATIC ${appUiSources})
add_library(origo::app_imgui ALIAS origo_app_imgui)
target_link_libraries(origo_app_imgui PUBLIC origo::app origo::imgui_renderer)
origo_set_msvc_options(origo_app_imgui)
target_sources(origo_app_imgui PUBLIC FILE_SET HEADERS BASE_DIRS include FILES ${appUiHeaders})
set_property(TARGET origo_app_imgui PROPERTY FOLDER "Engine/App")
origo_source_tree(origo_app_imgui .)
