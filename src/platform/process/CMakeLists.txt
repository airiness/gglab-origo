add_library(origo_platform_process STATIC)
add_library(origo::platform_process ALIAS origo_platform_process)
target_compile_features(origo_platform_process PUBLIC cxx_std_20)
origo_set_msvc_options(origo_platform_process)
target_sources(origo_platform_process PUBLIC
    FILE_SET HEADERS
    BASE_DIRS ../include
    FILES ../include/origo/platform/ExecutableDirectory.h)
if(WIN32)
    target_sources(origo_platform_process PRIVATE Win32ExecutableDirectory.cpp)
    origo_exclude_sources(LinuxExecutableDirectory.cpp UnsupportedExecutableDirectory.cpp)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_sources(origo_platform_process PRIVATE LinuxExecutableDirectory.cpp)
    origo_exclude_sources(Win32ExecutableDirectory.cpp UnsupportedExecutableDirectory.cpp)
else()
    target_sources(origo_platform_process PRIVATE UnsupportedExecutableDirectory.cpp)
    origo_exclude_sources(Win32ExecutableDirectory.cpp LinuxExecutableDirectory.cpp)
endif()
origo_source_tree(origo_platform_process ..)
