add_library(origo-triangle-shaders INTERFACE)
origo_add_shaders(origo-triangle-shaders MANIFEST programs.json
    DEPLOY_DIRECTORY "${origoTestShaderDirectory}")
origo_source_tree(origo-triangle-shaders .)
set_property(TARGET origo-triangle-shaders PROPERTY FOLDER "Build Infrastructure/Shaders")
