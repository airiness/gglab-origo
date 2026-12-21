add_library(origo-write-buffer-shaders INTERFACE
    SharedLayout.h
    sample_boost.slangh
    sample_value.slang
    sample_constants.slangh
)
origo_add_shaders(origo-write-buffer-shaders MANIFEST programs.json
    DEPLOY_DIRECTORY "${origoTestShaderDirectory}")
origo_source_tree(origo-write-buffer-shaders .)
set_property(TARGET origo-write-buffer-shaders PROPERTY FOLDER "Build Infrastructure/Shaders")
