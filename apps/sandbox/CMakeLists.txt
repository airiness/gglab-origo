include("${PROJECT_SOURCE_DIR}/cmake/Json.cmake")

# Dependencies such as nlohmann_json add their debugger visualizers to every target that links
# them. Files listed through origo_source_tree() keep their folder filter.
source_group("Natvis" REGULAR_EXPRESSION [[\.natvis$]])

add_executable(origo-sandbox
    Main.cpp
    ClearCapture.cpp
    ClearCapture.h
    CommandLine.cpp
    CommandLine.h
    ExitCode.h
    WindowHost.h
)
target_compile_definitions(origo-sandbox PRIVATE ORIGO_BUILD_CONFIGURATION="$<CONFIG>")
origo_set_msvc_options(origo-sandbox)
target_link_libraries(origo-sandbox PRIVATE origo::core origo::rhi nlohmann_json::nlohmann_json)
if(WIN32)
    target_sources(origo-sandbox PRIVATE
        WindowHost.cpp
    )
    target_link_libraries(origo-sandbox PRIVATE user32)
endif()
if(ORIGO_ENABLE_D3D12)
    origo_deploy_agility_sdk(origo-sandbox)
endif()
origo_source_tree(origo-sandbox .)
set_property(TARGET origo-sandbox PROPERTY VS_DEBUGGER_COMMAND_ARGUMENTS "--list-adapters")
