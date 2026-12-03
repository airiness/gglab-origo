origo_enable_math()

add_library(origo_render STATIC
    MaterialMapAllocator.cpp
    MaterialMapAllocator.h
    RenderScene.cpp
    RenderSceneGeometry.cpp
    RenderSceneImpl.h
    RenderSceneInstances.cpp
    RenderScenePublication.cpp
    SceneObjectSlots.h
    ScenePublication.h
)
add_library(origo::render ALIAS origo_render)
target_link_libraries(origo_render PUBLIC origo::core origo::math)
origo_set_msvc_options(origo_render)
target_sources(origo_render PUBLIC
    FILE_SET HEADERS BASE_DIRS include FILES
        include/origo/render/RenderScene.h
        include/origo/render/SceneObjectId.h
)
origo_source_tree(origo_render .)

if(PROJECT_IS_TOP_LEVEL AND BUILD_TESTING)
    add_subdirectory(tests)
else()
    origo_exclude_sources(tests/consumer/Main.cpp tests/consumer/SceneEditing.cpp
        tests/consumer/ScenePublicationTests.cpp tests/consumer/SceneTestSupport.h)
endif()

if(PROJECT_IS_TOP_LEVEL)
    get_target_property(origo_render_public_headers origo_render HEADER_SET)
    foreach(header IN LISTS origo_render_public_headers)
        cmake_path(GET header STEM name)
        set(check "${CMAKE_CURRENT_BINARY_DIR}/public_headers/${name}.cpp")
        file(CONFIGURE OUTPUT "${check}" CONTENT "#include <origo/render/${name}.h>\n")
        list(APPEND origo_render_header_checks "${check}")
    endforeach()
    add_library(origo_render_public_headers OBJECT ${origo_render_header_checks})
    target_link_libraries(origo_render_public_headers PRIVATE origo::render)
    origo_set_msvc_options(origo_render_public_headers)
    set_property(TARGET origo_render_public_headers PROPERTY FOLDER "Build Infrastructure/Checks")
endif()
