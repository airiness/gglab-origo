add_library(origo_platform_file_version STATIC Win32FileVersion.cpp)
add_library(origo::platform_file_version ALIAS origo_platform_file_version)
target_compile_features(origo_platform_file_version PUBLIC cxx_std_20)
target_link_libraries(origo_platform_file_version PRIVATE version)
origo_set_msvc_options(origo_platform_file_version)
target_sources(origo_platform_file_version PUBLIC
    FILE_SET HEADERS
    BASE_DIRS ../include
    FILES ../include/origo/platform/Win32FileVersion.h)
origo_source_tree(origo_platform_file_version ..)
set_property(TARGET origo_platform_file_version PROPERTY FOLDER "Engine/Foundation")
