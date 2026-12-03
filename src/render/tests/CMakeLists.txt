add_executable(render-consumer consumer/Main.cpp)
target_link_libraries(render-consumer PRIVATE origo::render)
origo_set_msvc_options(render-consumer)
set_property(TARGET render-consumer PROPERTY FOLDER "Tests/Render")
origo_source_tree(render-consumer .)
add_test(NAME use-render-scene COMMAND render-consumer)

add_executable(render-scene-editing
    consumer/SceneEditing.cpp
    consumer/ScenePublicationTests.cpp
    consumer/SceneTestSupport.h
)
target_include_directories(render-scene-editing PRIVATE ..)
target_link_libraries(render-scene-editing PRIVATE origo::render)
origo_set_msvc_options(render-scene-editing)
set_property(TARGET render-scene-editing PROPERTY FOLDER "Tests/Render")
origo_source_tree(render-scene-editing .)
add_test(NAME edit-shared-render-scene COMMAND render-scene-editing shared)
add_test(NAME roll-back-render-scene-edit COMMAND render-scene-editing rollback)
add_test(NAME freeze-render-scene-edits COMMAND render-scene-editing freeze)
add_test(NAME retire-render-scene-ranges COMMAND render-scene-editing ranges)
add_test(NAME recycle-render-scene-slots COMMAND render-scene-editing slots)
