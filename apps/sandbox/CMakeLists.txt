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
if(TARGET origo_rendergraph AND TARGET origo-toolchain-sample-shaders)
    target_link_libraries(origo-sandbox PRIVATE origo::rendergraph)
    target_compile_definitions(origo-sandbox PRIVATE ORIGO_SANDBOX_HAS_RENDERGRAPH=1)
else()
    target_compile_definitions(origo-sandbox PRIVATE ORIGO_SANDBOX_HAS_RENDERGRAPH=0)
endif()
set(triangleProfiles "")
if(TARGET origo-toolchain-sample-shaders)
    get_property(triangleProfiles TARGET origo_shader PROPERTY ORIGO_SHADER_PROFILES)
    get_target_property(sampleShaders origo-toolchain-sample-shaders ORIGO_SHADER_DEPLOY_DIRECTORY)
    add_custom_target(origo-sandbox-triangle-deploy
        COMMAND "${CMAKE_COMMAND}"
            "-DINPUT=${sampleShaders}/ToolchainSample/DrawTriangle.orsc"
            "-DOUTPUT=$<TARGET_FILE_DIR:origo-sandbox>/shaders/ToolchainSample/DrawTriangle.orsc"
            -P "${PROJECT_SOURCE_DIR}/cmake/DeployShader.cmake"
        VERBATIM)
    set_property(TARGET origo-sandbox-triangle-deploy PROPERTY FOLDER "Apps")
    add_dependencies(origo-sandbox-triangle-deploy origo-toolchain-sample-shaders)
    add_dependencies(origo-sandbox origo-sandbox-triangle-deploy)
    target_compile_definitions(origo-sandbox PRIVATE ORIGO_SANDBOX_HAS_TRIANGLE=1)
    target_link_libraries(origo-sandbox PRIVATE origo::shader origo-toolchain-sample-shaders)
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

if(PROJECT_IS_TOP_LEVEL AND BUILD_TESTING AND NOT CMAKE_CROSSCOMPILING AND
   (WIN32 OR CMAKE_SYSTEM_NAME STREQUAL "Linux"))
    set(triangleBackends)
    if(ORIGO_ENABLE_VULKAN AND "spirv_1_6" IN_LIST triangleProfiles)
        list(APPEND triangleBackends vulkan)
    endif()
    if(ORIGO_ENABLE_D3D12 AND "sm_6_6" IN_LIST triangleProfiles)
        list(APPEND triangleBackends d3d12)
    endif()
    if(triangleBackends)
        find_package(Python3 3.8 REQUIRED COMPONENTS Interpreter)
    endif()
    foreach(backend IN LISTS triangleBackends)
        set(testName "origo-sandbox-triangle-${backend}")
        add_test(NAME ${testName}
            COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_triangle_smoke.py"
                --sandbox "$<TARGET_FILE:origo-sandbox>" --backend "${backend}")
        set_tests_properties(${testName} PROPERTIES LABELS "gpu;sandbox" SKIP_RETURN_CODE 77 TIMEOUT 75)
        if(TARGET origo_rendergraph)
            set(testName "origo-sandbox-triangle-graph-${backend}")
            add_test(NAME ${testName}
                COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_triangle_smoke.py"
                        --sandbox "$<TARGET_FILE:origo-sandbox>" --backend "${backend}" --compare-graph)
            set_tests_properties(${testName} PROPERTIES LABELS "gpu;sandbox" SKIP_RETURN_CODE 77 TIMEOUT 75)
        endif()
    endforeach()
endif()
