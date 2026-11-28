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
    DrawTriangle.cpp
    DrawTriangle.h
    ExecutableDirectory.h
    ExitCode.h
    WindowHost.h
)
target_compile_definitions(origo-sandbox PRIVATE ORIGO_BUILD_CONFIGURATION="$<CONFIG>")
origo_set_msvc_options(origo-sandbox)
target_link_libraries(origo-sandbox PRIVATE origo::core origo::rhi nlohmann_json::nlohmann_json)
set(triangleProfiles "")
if(TARGET origo-shader-sample)
    get_property(triangleProfiles TARGET origo_shader PROPERTY ORIGO_SHADER_PROFILES)
    get_target_property(sampleHeaders origo-shader-sample ORIGO_SHADER_GENERATED_DIRECTORY)
    get_target_property(sampleShaders origo-shader-sample ORIGO_SHADER_DEPLOY_DIRECTORY)
    add_custom_target(origo-sandbox-triangle-deploy
        COMMAND "${CMAKE_COMMAND}"
            "-DINPUT=${sampleShaders}/ToolchainSample/DrawTriangle.orsc"
            "-DOUTPUT=$<TARGET_FILE_DIR:origo-sandbox>/shaders/ToolchainSample/DrawTriangle.orsc"
            -P "${PROJECT_SOURCE_DIR}/cmake/DeployShader.cmake"
        VERBATIM)
    set_property(TARGET origo-sandbox-triangle-deploy PROPERTY FOLDER "Apps")
    add_dependencies(origo-sandbox-triangle-deploy origo-shader-sample-deploy)
    add_dependencies(origo-sandbox origo-sandbox-triangle-deploy)
    target_compile_definitions(origo-sandbox PRIVATE ORIGO_SANDBOX_HAS_TRIANGLE=1)
    target_include_directories(origo-sandbox PRIVATE "${sampleHeaders}")
    target_link_libraries(origo-sandbox PRIVATE origo::shader)
else()
    target_compile_definitions(origo-sandbox PRIVATE ORIGO_SANDBOX_HAS_TRIANGLE=0)
endif()
target_compile_definitions(origo-sandbox PRIVATE
    "ORIGO_SANDBOX_HAS_TRIANGLE_SPIRV=$<IN_LIST:spirv_1_6,${triangleProfiles}>"
    "ORIGO_SANDBOX_HAS_TRIANGLE_DXIL=$<IN_LIST:sm_6_6,${triangleProfiles}>"
)
if(WIN32)
    target_sources(origo-sandbox PRIVATE Win32ExecutableDirectory.cpp WindowHost.cpp)
    target_link_libraries(origo-sandbox PRIVATE user32)
    origo_exclude_sources(LinuxExecutableDirectory.cpp UnsupportedExecutableDirectory.cpp)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_sources(origo-sandbox PRIVATE LinuxExecutableDirectory.cpp)
else()
    target_sources(origo-sandbox PRIVATE UnsupportedExecutableDirectory.cpp)
endif()
if(ORIGO_ENABLE_D3D12)
    origo_deploy_agility_sdk(origo-sandbox)
endif()
origo_source_tree(origo-sandbox .)
