add_library(origo_shader STATIC
    ShaderContainer.cpp
    ShaderContainerFormat.h
    ShaderContainerWriter.cpp
)
add_library(origo::shader ALIAS origo_shader)
target_sources(origo_shader PUBLIC
    FILE_SET HEADERS
    BASE_DIRS include
    FILES
        include/origo/shader/Bindless.slangh
        include/origo/shader/BindlessAbi.h
        include/origo/shader/ShaderContainer.h
        include/origo/shader/ShaderContainerWriter.h
        include/origo/shader/SharedTypes.h
)
target_compile_features(origo_shader PUBLIC cxx_std_20)
target_link_libraries(origo_shader PRIVATE origo::core)
origo_set_msvc_options(origo_shader)
origo_configure_shader_versions(origo_shader)
origo_source_tree(origo_shader .)

if(PROJECT_IS_TOP_LEVEL AND BUILD_TESTING)
    add_executable(origo-shader-container-tests tests/ShaderContainerTests.cpp)
    target_include_directories(origo-shader-container-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
    target_link_libraries(origo-shader-container-tests PRIVATE origo::shader)
    origo_set_msvc_options(origo-shader-container-tests)
    origo_source_tree(origo-shader-container-tests tests)
    set_property(TARGET origo-shader-container-tests PROPERTY FOLDER "Tests/Shader")
    add_test(NAME origo-shader-container COMMAND origo-shader-container-tests)
    set_tests_properties(origo-shader-container PROPERTIES LABELS core)
else()
    origo_exclude_sources(tests/ShaderContainerTests.cpp)
endif()
