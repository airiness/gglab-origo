add_library(origo_platform STATIC)
add_library(origo::platform ALIAS origo_platform)
target_link_libraries(origo_platform PUBLIC origo::core PRIVATE user32)
origo_set_msvc_options(origo_platform)
target_sources(origo_platform PUBLIC
    FILE_SET HEADERS
    BASE_DIRS include
    FILES
        include/origo/platform/ConsoleInput.h
        include/origo/platform/Win32Window.h
        include/origo/platform/WindowEvent.h)
if(WIN32)
    target_sources(origo_platform PRIVATE win32/ConsoleInput.cpp win32/EventWait.h win32/Win32Window.cpp)
endif()
origo_source_tree(origo_platform .)
