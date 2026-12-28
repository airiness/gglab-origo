set(supportHeader ../support/include/origo/rhi/test/TriangleCapture.h)
set(graphSource "${PROJECT_SOURCE_DIR}/src/rendergraph/tests/TriangleTests.cpp")
set(backends)
if(BUILD_TESTING AND NOT CMAKE_CROSSCOMPILING AND (WIN32 OR CMAKE_SYSTEM_NAME STREQUAL "Linux")
   AND TARGET origo_rhi AND TARGET origo-triangle-shaders)
    get_property(profiles TARGET origo_shader PROPERTY ORIGO_SHADER_PROFILES)
    origo_get_shader_backends(backends "${profiles}")
endif()
if(NOT backends)
    origo_exclude_sources(TriangleCapture.cpp TriangleTests.cpp "${supportHeader}" "${graphSource}")
    return()
endif()

find_package(Python3 3.8 REQUIRED COMPONENTS Interpreter)
origo_enable_platform_process()
add_library(origo_triangle_test_support STATIC TriangleCapture.cpp)
target_sources(origo_triangle_test_support PUBLIC FILE_SET HEADERS
    BASE_DIRS ../support/include FILES "${supportHeader}")
target_link_libraries(origo_triangle_test_support PUBLIC origo_rhi_result_test_support
    PRIVATE origo_rhi_readback_support origo::platform_process origo::shader origo-triangle-shaders)
target_compile_definitions(origo_triangle_test_support PRIVATE
    "ORIGO_TRIANGLE_HAS_SPIRV=$<IN_LIST:vulkan,${backends}>"
    "ORIGO_TRIANGLE_HAS_DXIL=$<IN_LIST:d3d12,${backends}>")
origo_set_msvc_options(origo_triangle_test_support)
set_property(TARGET origo_triangle_test_support PROPERTY FOLDER "Tests/RHI")
origo_source_tree(origo_triangle_test_support ..)

# Consumers share the project runtime directory. Keep one writer for the deployed container.
function(origo_deploy_triangle target)
    if(NOT TARGET origo-triangle-runtime-shader)
        get_target_property(triangleShaders origo-triangle-shaders ORIGO_SHADER_DEPLOY_DIRECTORY)
        add_custom_target(origo-triangle-runtime-shader
            COMMAND "${CMAKE_COMMAND}"
                "-DINPUT=${triangleShaders}/ToolchainSample/DrawTriangle.orsc"
                "-DOUTPUT=$<TARGET_FILE_DIR:${target}>/shaders/ToolchainSample/DrawTriangle.orsc"
                -P "${PROJECT_SOURCE_DIR}/cmake/DeployShader.cmake"
            VERBATIM)
        set_property(TARGET origo-triangle-runtime-shader PROPERTY FOLDER "Build Infrastructure/Shaders")
        add_dependencies(origo-triangle-runtime-shader origo-triangle-shaders)
    endif()
    add_dependencies(${target} origo-triangle-runtime-shader)
endfunction()

function(origo_triangle_test target folder root)
    target_link_libraries(${target} PRIVATE origo_triangle_test_support)
    if(ORIGO_ENABLE_D3D12)
        origo_deploy_agility_sdk(${target})
    endif()
    origo_deploy_triangle(${target})
    origo_set_msvc_options(${target})
    set_property(TARGET ${target} PROPERTY FOLDER "Tests/${folder}")
    origo_source_tree(${target} "${root}")
endfunction()

add_executable(origo-rhi-triangle-tests TriangleTests.cpp ../run_triangle.py ../test_run_triangle.py
    ../triangle_deployment.py)
origo_triangle_test(origo-rhi-triangle-tests RHI ..)
if(origoWin32Surface)
    target_link_libraries(origo-rhi-triangle-tests PRIVATE origo_rhi_window_test_support)
endif()
set(manual --manual "$<TARGET_FILE:origo-rhi-triangle-tests>")
set(graph)
if(TARGET origo_rendergraph)
    include("${PROJECT_SOURCE_DIR}/cmake/Json.cmake")
    add_executable(origo-rendergraph-triangle-tests "${graphSource}")
    target_link_libraries(origo-rendergraph-triangle-tests PRIVATE
        origo::rendergraph nlohmann_json::nlohmann_json)
    origo_triangle_test(origo-rendergraph-triangle-tests RenderGraph "${PROJECT_SOURCE_DIR}/src/rendergraph/tests")
    set(graph --graph "$<TARGET_FILE:origo-rendergraph-triangle-tests>")
else()
    origo_exclude_sources("${graphSource}")
endif()

set(runner "${Python3_EXECUTABLE}" -B -E -S "${CMAKE_CURRENT_SOURCE_DIR}/../run_triangle.py" --ctest)
get_property(shaderc TARGET origo-triangle-shaders PROPERTY ORIGO_SHADERC_COMMAND)
foreach(backend IN LISTS backends)
    if(origoWin32Surface)
        set(validation)
        if(backend STREQUAL "d3d12" AND NOT ORIGO_DEPLOY_D3D12_DEBUG_LAYER)
            set(validation --no-debug-layer)
        endif()
        add_test(NAME origo-rhi-window-triangle-${backend}
            COMMAND "${Python3_EXECUTABLE}" -B -E -S
                "${CMAKE_CURRENT_SOURCE_DIR}/../run_window_checks.py" --ctest --draw-triangle
                --test-program "$<TARGET_FILE:origo-rhi-triangle-tests>" --backend ${backend} ${validation})
        set_tests_properties(origo-rhi-window-triangle-${backend} PROPERTIES LABELS "extended;gpu"
            RESOURCE_LOCK origo_window SKIP_RETURN_CODE 77 TIMEOUT 75)
    endif()
    if(graph)
        set(smoke "origo-rendergraph-triangle-${backend}")
        set(timing "origo-rendergraph-gpu-timing-${backend}")
        add_test(NAME ${timing} COMMAND ${runner} --backend ${backend} ${graph} --timing)
        set_tests_properties(${timing} PROPERTIES LABELS "extended;gpu" SKIP_RETURN_CODE 77 TIMEOUT 150)
    else()
        set(smoke "origo-rhi-triangle-${backend}")
    endif()
    add_test(NAME ${smoke} COMMAND ${runner} --backend ${backend} ${manual} ${graph})
    set_tests_properties(${smoke} PROPERTIES LABELS "core;gpu" SKIP_RETURN_CODE 77 TIMEOUT 90)
    set(otherProfile)
    if("spirv_1_6" IN_LIST profiles AND "sm_6_6" IN_LIST profiles)
        set(otherProfile --shaderc "${shaderc}" --configuration "$<CONFIG>"
            --manifest "${CMAKE_CURRENT_SOURCE_DIR}/shaders/programs.json")
    endif()
    if(NOT ("vulkan" IN_LIST backends AND "d3d12" IN_LIST backends))
        list(APPEND otherProfile --check-unavailable)
    endif()
    set(deployment "origo-rhi-triangle-deployment-${backend}")
    add_test(NAME ${deployment} COMMAND ${runner} --backend ${backend} ${manual} ${graph}
        --deployment --clear "$<TARGET_FILE:origo-rhi-readback-tests>" ${otherProfile})
    set_tests_properties(${deployment} PROPERTIES LABELS "extended;gpu" SKIP_RETURN_CODE 77 TIMEOUT 180)
endforeach()
