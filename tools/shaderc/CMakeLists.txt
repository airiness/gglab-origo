add_executable(origo-shaderc
    ContainerFiles.cpp
    ContainerFiles.h
    Main.cpp
)
if(WIN32)
    target_sources(origo-shaderc PRIVATE DxcVersion.cpp DxcVersion.h)
    target_link_libraries(origo-shaderc PRIVATE version)
endif()
origo_set_msvc_options(origo-shaderc)
target_compile_features(origo-shaderc PRIVATE cxx_std_23)
target_compile_definitions(origo-shaderc PRIVATE ORIGO_SLANG_VERSION="${ORIGO_SLANG_VERSION}")
target_include_directories(origo-shaderc PRIVATE "${PROJECT_SOURCE_DIR}/src/shader")
target_link_libraries(origo-shaderc PRIVATE origo_slang_compiler origo::shader)
set_property(TARGET origo-shaderc PROPERTY FOLDER "Tools")
origo_source_tree(origo-shaderc .)

add_custom_command(TARGET origo-shaderc POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "$<TARGET_FILE:origo_slang_compiler>" "${ORIGO_SLANG_SPIRV_OPTIMIZER}"
        "$<TARGET_FILE_DIR:origo-shaderc>"
    VERBATIM
)
