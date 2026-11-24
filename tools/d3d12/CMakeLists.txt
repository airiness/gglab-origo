add_executable(origo-d3d12-capability-probe EXCLUDE_FROM_ALL
    CapabilityProbe.cpp
)
origo_deploy_agility_sdk(origo-d3d12-capability-probe DEBUG_LAYER)
target_compile_features(origo-d3d12-capability-probe PRIVATE cxx_std_20)
target_link_libraries(origo-d3d12-capability-probe PRIVATE d3d12 dxgi dxguid version)
origo_set_msvc_options(origo-d3d12-capability-probe)
set_property(TARGET origo-d3d12-capability-probe PROPERTY FOLDER "Tests")
set_property(TARGET origo-d3d12-capability-probe PROPERTY EXCLUDE_FROM_DEFAULT_BUILD ON)
origo_source_tree(origo-d3d12-capability-probe .)
