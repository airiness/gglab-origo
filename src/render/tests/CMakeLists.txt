add_executable(render-consumer consumer/Main.cpp)
target_link_libraries(render-consumer PRIVATE origo::render)
origo_set_msvc_options(render-consumer)
set_property(TARGET render-consumer PROPERTY FOLDER "Tests/Render")
origo_source_tree(render-consumer .)
add_test(NAME use-render-scene COMMAND render-consumer)

add_executable(render-scene-editing
    consumer/SceneEditing.cpp
    consumer/ScenePublicationTests.cpp
    consumer/SceneStorageTests.cpp
    consumer/SceneTestSupport.h
)
target_include_directories(render-scene-editing PRIVATE ..)
target_link_libraries(render-scene-editing PRIVATE origo::render origo::shader)
origo_set_msvc_options(render-scene-editing)
set_property(TARGET render-scene-editing PROPERTY FOLDER "Tests/Render")
origo_source_tree(render-scene-editing .)
add_test(NAME edit-shared-render-scene COMMAND render-scene-editing shared)
add_test(NAME roll-back-render-scene-edit COMMAND render-scene-editing rollback)
add_test(NAME freeze-render-scene-edits COMMAND render-scene-editing freeze)
add_test(NAME retire-render-scene-ranges COMMAND render-scene-editing ranges)
add_test(NAME recycle-render-scene-slots COMMAND render-scene-editing slots)
add_test(NAME plan-render-scene-storage COMMAND render-scene-editing storage)

get_target_property(sceneShaderHeaders origo_render ORIGO_SHADER_GENERATED_DIRECTORY)
if(sceneShaderHeaders)
    get_target_property(sceneShaderDeploy origo_render ORIGO_SHADER_DEPLOY_DIRECTORY)
    get_target_property(sceneShaderProfiles origo_shader ORIGO_SHADER_PROFILES)
    add_executable(render-scene-shaders SceneShaderTests.cpp)
    target_include_directories(render-scene-shaders PRIVATE .. "${sceneShaderHeaders}"
        "${CMAKE_CURRENT_SOURCE_DIR}/../shaders")
    target_link_libraries(render-scene-shaders PRIVATE origo::render origo::shader)
    add_dependencies(render-scene-shaders origo_render-deploy)
    origo_set_msvc_options(render-scene-shaders)
    set_property(TARGET render-scene-shaders PROPERTY FOLDER "Tests/Render")
    origo_source_tree(render-scene-shaders .)
    foreach(profile IN LISTS sceneShaderProfiles)
        add_test(NAME reflect-render-scene-${profile} COMMAND render-scene-shaders
            "${sceneShaderDeploy}/SceneShaders" "${profile}")
    endforeach()
else()
    origo_exclude_sources(SceneShaderTests.cpp)
endif()

if(TARGET origo_rendergraph AND TARGET origo_rhi_test_support)
    add_executable(render-scene-frame-storage SceneFrameStorageTests.cpp)
    target_include_directories(render-scene-frame-storage PRIVATE ..)
    target_link_libraries(render-scene-frame-storage PRIVATE origo::render origo::shader
        origo::rendergraph origo_rhi_test_support)
    origo_set_msvc_options(render-scene-frame-storage)
    set_property(TARGET render-scene-frame-storage PROPERTY FOLDER "Tests/Render")
    origo_source_tree(render-scene-frame-storage .)
    add_test(NAME lease-render-scene-frame-storage COMMAND render-scene-frame-storage)
else()
    origo_exclude_sources(SceneFrameStorageTests.cpp)
endif()
