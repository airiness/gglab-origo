cmake_minimum_required(VERSION 3.24)
project(Origo LANGUAGES CXX)

option(ORIGO_ENABLE_VULKAN "Build the Vulkan RHI backend" ON)
option(ORIGO_ENABLE_D3D12 "Build the D3D12 RHI backend" ${WIN32})
if(ORIGO_ENABLE_D3D12 AND NOT WIN32)
    message(FATAL_ERROR "ORIGO_ENABLE_D3D12 requires Windows")
endif()
if(NOT ORIGO_ENABLE_VULKAN AND NOT ORIGO_ENABLE_D3D12)
    message(FATAL_ERROR "Enable at least one Origo RHI backend")
endif()
if(PROJECT_IS_TOP_LEVEL AND WIN32)
    option(ORIGO_BUILD_D3D12_CAPABILITY_PROBE "Build the D3D12 capability probe" OFF)
endif()
set(origo_backend_definitions
    ORIGO_RHI_HAS_VULKAN=$<BOOL:${ORIGO_ENABLE_VULKAN}>
    ORIGO_RHI_HAS_D3D12=$<BOOL:${ORIGO_ENABLE_D3D12}>
)
set(origo_disabled_sources)
include(cmake/SourceTree.cmake)
# Origo's own solution uses folders. An embedding project controls its solution layout.
if(PROJECT_IS_TOP_LEVEL)
    set_property(GLOBAL PROPERTY USE_FOLDERS ON)
endif()
# Dependencies such as nlohmann_json add their debugger visualizers to every target that links
# them. Files listed through origo_source_tree() keep their folder filter.
source_group("Natvis" REGULAR_EXPRESSION [[\.natvis$]])

function(origo_set_msvc_options target)
    if(CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
        target_compile_options(${target} PRIVATE /W4 /utf-8 /Zc:__cplusplus)
        set_property(TARGET ${target} PROPERTY COMPILE_WARNING_AS_ERROR ON)
    endif()
endfunction()

add_library(origo_core INTERFACE)
add_library(origo::core ALIAS origo_core)
target_sources(origo_core PUBLIC
    FILE_SET HEADERS
    BASE_DIRS src/core/include
    FILES
        src/core/include/origo/core/DevAssert.h
        src/core/include/origo/core/Platform.h
)
target_compile_definitions(origo_core INTERFACE "ORIGO_DEVELOPMENT_BUILD=$<CONFIG:Debug,Develop>")
origo_source_tree(origo_core src/core)

add_library(origo_rhi STATIC
    src/rhi/AdapterSelection.cpp
    src/rhi/Backend.h
    src/rhi/CommandList.cpp
    src/rhi/Device.cpp
    src/rhi/Instance.cpp
    src/rhi/Queue.cpp
    src/rhi/Resources.cpp
    src/rhi/RhiImpl.h
    src/rhi/Swapchain.cpp
)
add_library(origo::rhi ALIAS origo_rhi)
origo_set_msvc_options(origo_rhi)
target_compile_features(origo_rhi PUBLIC cxx_std_20)
target_compile_definitions(origo_rhi PRIVATE ${origo_backend_definitions})
target_link_libraries(origo_rhi PRIVATE origo::core)
target_sources(origo_rhi PUBLIC
    FILE_SET HEADERS
    BASE_DIRS src/rhi/include
    FILES
        src/rhi/include/origo/rhi/AdapterInfo.h
        src/rhi/include/origo/rhi/AdapterSelection.h
        src/rhi/include/origo/rhi/Buffer.h
        src/rhi/include/origo/rhi/CommandList.h
        src/rhi/include/origo/rhi/Device.h
        src/rhi/include/origo/rhi/Instance.h
        src/rhi/include/origo/rhi/Queue.h
        src/rhi/include/origo/rhi/RhiError.h
        src/rhi/include/origo/rhi/Swapchain.h
        src/rhi/include/origo/rhi/Texture.h
)
if(WIN32)
    target_sources(origo_rhi PRIVATE src/rhi/Surface.cpp)
    target_sources(origo_rhi PUBLIC
        FILE_SET HEADERS FILES
            src/rhi/include/origo/rhi/Surface.h
    )
endif()
origo_source_tree(origo_rhi src/rhi)

set(origo_vulkan_sources
    src/rhi/vulkan/VulkanAdapters.cpp
    src/rhi/vulkan/VulkanAdapters.h
    src/rhi/vulkan/VulkanCommandList.cpp
    src/rhi/vulkan/VulkanDevice.cpp
    src/rhi/vulkan/VulkanDevice.h
    src/rhi/vulkan/VulkanGraphics.cpp
    src/rhi/vulkan/VulkanGraphics.h
    src/rhi/vulkan/VulkanInstance.cpp
    src/rhi/vulkan/VulkanInstance.h
    src/rhi/vulkan/VulkanQueue.cpp
    src/rhi/vulkan/VulkanResources.cpp
    src/rhi/vulkan/VulkanResults.cpp
    src/rhi/vulkan/VulkanResults.h
    src/rhi/vulkan/VulkanSurfaceSupport.cpp
    src/rhi/vulkan/VulkanSurfaceSupport.h
    src/rhi/vulkan/VulkanSwapchain.cpp
    src/rhi/vulkan/VulkanSwapchain.h
    src/rhi/vulkan/VulkanSwapchainGeneration.cpp
    src/rhi/vulkan/VulkanSwapchainGeneration.h
)
if(WIN32)
    list(APPEND origo_vulkan_sources src/rhi/vulkan/VulkanSurface.cpp)
endif()
if(ORIGO_ENABLE_VULKAN)
    find_package(Vulkan 1.4 REQUIRED)
    add_library(origo_rhi_vulkan OBJECT ${origo_vulkan_sources})
    origo_set_msvc_options(origo_rhi_vulkan)
    target_compile_features(origo_rhi_vulkan PRIVATE cxx_std_20)
    target_include_directories(origo_rhi_vulkan PRIVATE src/rhi/include)
    target_link_libraries(origo_rhi_vulkan PRIVATE origo::core Vulkan::Vulkan)
    target_link_libraries(origo_rhi PRIVATE origo_rhi_vulkan)
    origo_source_tree(origo_rhi_vulkan src/rhi)
else()
    list(APPEND origo_disabled_sources ${origo_vulkan_sources})
endif()

if(ORIGO_ENABLE_D3D12 OR (PROJECT_IS_TOP_LEVEL AND WIN32 AND ORIGO_BUILD_D3D12_CAPABILITY_PROBE))
    include(cmake/AgilitySdk.cmake)
endif()
set(origo_d3d12_sources
    src/rhi/d3d12/D3D12Adapters.cpp
    src/rhi/d3d12/D3D12Adapters.h
    src/rhi/d3d12/D3D12CommandList.cpp
    src/rhi/d3d12/D3D12Device.cpp
    src/rhi/d3d12/D3D12Device.h
    src/rhi/d3d12/D3D12Diagnostics.cpp
    src/rhi/d3d12/D3D12Diagnostics.h
    src/rhi/d3d12/D3D12Instance.cpp
    src/rhi/d3d12/D3D12Instance.h
    src/rhi/d3d12/D3D12Queue.cpp
    src/rhi/d3d12/D3D12Resources.cpp
    src/rhi/d3d12/D3D12Swapchain.cpp
)
if(ORIGO_ENABLE_D3D12)
    add_library(origo_rhi_d3d12 OBJECT ${origo_d3d12_sources})
    origo_set_msvc_options(origo_rhi_d3d12)
    target_compile_features(origo_rhi_d3d12 PRIVATE cxx_std_20)
    target_include_directories(origo_rhi_d3d12 PRIVATE src/rhi/include)
    target_include_directories(origo_rhi_d3d12 SYSTEM BEFORE PRIVATE "${ORIGO_AGILITY_NATIVE}/include")
    target_compile_definitions(origo_rhi_d3d12 PRIVATE ORIGO_AGILITY_PACKAGE_VERSION="${ORIGO_AGILITY_PACKAGE_VERSION}")
    target_link_libraries(origo_rhi_d3d12 PRIVATE origo::core d3d12 dxcore dxgi dxguid user32 version)
    target_link_libraries(origo_rhi PRIVATE origo_rhi_d3d12)
    origo_source_tree(origo_rhi_d3d12 src/rhi)
else()
    list(APPEND origo_disabled_sources ${origo_d3d12_sources})
endif()

# Compiles each public RHI header in its own translation unit without backend SDK include paths, so
# a header that needs a backend type or another header it does not include fails the build.
if(PROJECT_IS_TOP_LEVEL)
    get_target_property(origo_rhi_public_headers origo_rhi HEADER_SET)
    set(origo_rhi_header_checks)
    foreach(header IN LISTS origo_rhi_public_headers)
        cmake_path(ABSOLUTE_PATH header BASE_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" NORMALIZE
                   OUTPUT_VARIABLE headerPath)
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${headerPath}")
        file(STRINGS "${headerPath}" faultInjection
             REGEX "(WindowFaultTest|faultTest|FaultPlan|FaultRule|FaultOperation|DisableSimulation)")
        if(faultInjection)
            message(FATAL_ERROR "Fault injection belongs in RHI tests: ${header}")
        endif()
        cmake_path(GET headerPath STEM name)
        set(check "${CMAKE_CURRENT_BINARY_DIR}/rhi_public_headers/${name}.cpp")
        cmake_path(RELATIVE_PATH headerPath
                   BASE_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/src/rhi/include"
                   OUTPUT_VARIABLE include)
        file(CONFIGURE OUTPUT "${check}" CONTENT "#include <${include}>\n")
        list(APPEND origo_rhi_header_checks "${check}")
    endforeach()
    add_library(origo_rhi_public_headers OBJECT ${origo_rhi_header_checks})
    origo_set_msvc_options(origo_rhi_public_headers)
    target_compile_features(origo_rhi_public_headers PRIVATE cxx_std_20)
    target_include_directories(origo_rhi_public_headers PRIVATE src/rhi/include)
    target_link_libraries(origo_rhi_public_headers PRIVATE origo::core)
    set_property(TARGET origo_rhi_public_headers PROPERTY FOLDER "Checks")
endif()

option(ORIGO_BUILD_SANDBOX "Build the Origo sandbox application" ${PROJECT_IS_TOP_LEVEL})
if(ORIGO_BUILD_SANDBOX)
    if(NOT TARGET nlohmann_json::nlohmann_json)
        include(FetchContent)
        FetchContent_Declare(nlohmann_json
            URL https://github.com/nlohmann/json/releases/download/v3.12.0/json.tar.xz
            URL_HASH SHA256=42f6e95cad6ec532fd372391373363b62a14af6d771056dbfc86160e6dfff7aa
        )
        FetchContent_MakeAvailable(nlohmann_json)
    endif()

    add_executable(origo-sandbox
        apps/sandbox/Main.cpp
        apps/sandbox/ClearCapture.cpp
        apps/sandbox/ClearCapture.h
        apps/sandbox/CommandLine.cpp
        apps/sandbox/CommandLine.h
        apps/sandbox/ExitCode.h
        apps/sandbox/WindowHost.h
    )
    target_compile_definitions(origo-sandbox PRIVATE
        ORIGO_BUILD_CONFIGURATION="$<CONFIG>" ${origo_backend_definitions})
    origo_set_msvc_options(origo-sandbox)
    target_link_libraries(origo-sandbox PRIVATE origo::core origo::rhi nlohmann_json::nlohmann_json)
    if(WIN32)
        target_sources(origo-sandbox PRIVATE
            apps/sandbox/WindowHost.cpp
        )
        target_link_libraries(origo-sandbox PRIVATE user32)
    endif()
    if(ORIGO_ENABLE_D3D12)
        origo_deploy_agility_sdk(origo-sandbox)
    endif()
    origo_source_tree(origo-sandbox apps/sandbox)
    set_property(DIRECTORY PROPERTY VS_STARTUP_PROJECT origo-sandbox)
    set_property(TARGET origo-sandbox PROPERTY VS_DEBUGGER_COMMAND_ARGUMENTS "--list-adapters")
endif()

if(PROJECT_IS_TOP_LEVEL)
    option(BUILD_TESTING "Build and register Origo tests" ON)
    add_executable(origo-rhi-readback-tests EXCLUDE_FROM_ALL src/rhi/tests/ReadbackTests.cpp)
    origo_set_msvc_options(origo-rhi-readback-tests)
    target_compile_definitions(origo-rhi-readback-tests PRIVATE ${origo_backend_definitions})
    target_link_libraries(origo-rhi-readback-tests PRIVATE origo::rhi)
    if(ORIGO_ENABLE_D3D12)
        origo_deploy_agility_sdk(origo-rhi-readback-tests)
    endif()
    set_property(TARGET origo-rhi-readback-tests PROPERTY FOLDER "Tests")
    origo_source_tree(origo-rhi-readback-tests src/rhi/tests)
    add_executable(origo-rhi-adapter-selection-tests EXCLUDE_FROM_ALL
        src/rhi/tests/AdapterSelectionTests.cpp
    )
    origo_set_msvc_options(origo-rhi-adapter-selection-tests)
    target_link_libraries(origo-rhi-adapter-selection-tests PRIVATE origo::rhi)
    set_property(TARGET origo-rhi-adapter-selection-tests PROPERTY FOLDER "Tests")
    origo_source_tree(origo-rhi-adapter-selection-tests src/rhi/tests)
    add_executable(origo-rhi-contract-tests EXCLUDE_FROM_ALL
        src/rhi/tests/ContractTestSupport.h
        src/rhi/tests/ContractTests.cpp
        src/rhi/tests/FakeBackend.cpp
        src/rhi/tests/FakeBackend.h
    )
    if(WIN32)
        target_sources(origo-rhi-contract-tests PRIVATE src/rhi/tests/WindowContractTests.cpp)
    endif()
    origo_set_msvc_options(origo-rhi-contract-tests)
    target_link_libraries(origo-rhi-contract-tests PRIVATE origo::core origo::rhi)
    set_property(TARGET origo-rhi-contract-tests PROPERTY FOLDER "Tests")
    origo_source_tree(origo-rhi-contract-tests src/rhi/tests)
    set(origo_vulkan_result_test src/rhi/tests/VulkanResultTests.cpp)
    if(ORIGO_ENABLE_VULKAN)
        add_executable(origo-rhi-vulkan-result-tests EXCLUDE_FROM_ALL ${origo_vulkan_result_test})
        origo_set_msvc_options(origo-rhi-vulkan-result-tests)
        target_include_directories(origo-rhi-vulkan-result-tests PRIVATE src/rhi/vulkan)
        target_link_libraries(origo-rhi-vulkan-result-tests PRIVATE origo::rhi Vulkan::Headers)
        set_property(TARGET origo-rhi-vulkan-result-tests PROPERTY FOLDER "Tests")
        origo_source_tree(origo-rhi-vulkan-result-tests src/rhi/tests)
    else()
        list(APPEND origo_disabled_sources ${origo_vulkan_result_test})
    endif()
    if(BUILD_TESTING)
        enable_testing()
        set_property(TARGET origo-rhi-readback-tests PROPERTY EXCLUDE_FROM_ALL OFF)
        if(ORIGO_ENABLE_VULKAN)
            add_test(NAME origo-rhi-readback COMMAND origo-rhi-readback-tests)
            set_tests_properties(origo-rhi-readback PROPERTIES SKIP_RETURN_CODE 77)
            set_property(TARGET origo-rhi-vulkan-result-tests PROPERTY EXCLUDE_FROM_ALL OFF)
            add_test(NAME origo-rhi-vulkan-classification COMMAND origo-rhi-vulkan-result-tests)
        endif()
        if(ORIGO_ENABLE_D3D12)
            add_test(NAME origo-rhi-readback-d3d12 COMMAND origo-rhi-readback-tests --d3d12)
            set_tests_properties(origo-rhi-readback-d3d12 PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 45)
        endif()
        set_property(TARGET origo-rhi-adapter-selection-tests PROPERTY EXCLUDE_FROM_ALL OFF)
        add_test(NAME origo-rhi-adapter-selection COMMAND origo-rhi-adapter-selection-tests)
        set_property(TARGET origo-rhi-contract-tests PROPERTY EXCLUDE_FROM_ALL OFF)
        foreach(scenario IN ITEMS smoke submit-not-enqueued cancel-rejected-submit wait-timeout
                                  device-lost execution-unknown shutdown-timeout)
            add_test(NAME origo-rhi-contract-${scenario} COMMAND origo-rhi-contract-tests ${scenario})
        endforeach()
        if(WIN32)
            foreach(scenario IN ITEMS
                    submit-not-enqueued cleanup-not-enqueued cleanup-exhausted
                    present-not-enqueued cleanup-present-not-enqueued present-error-returned
                    present-execution-unknown wait-timeout wait-exhausted
                    shutdown-timeout shutdown-unconfirmed device-lost execution-unknown
                    rebuild-collect-error rebuild-device-lost)
                add_test(NAME origo-rhi-contract-window-${scenario}
                         COMMAND origo-rhi-contract-tests window-${scenario})
            endforeach()
        endif()
    endif()
    if(WIN32 AND ORIGO_BUILD_D3D12_CAPABILITY_PROBE)
        add_executable(origo-d3d12-capability-probe EXCLUDE_FROM_ALL
            tools/d3d12/CapabilityProbe.cpp
        )
        origo_deploy_agility_sdk(origo-d3d12-capability-probe DEBUG_LAYER)
        target_compile_features(origo-d3d12-capability-probe PRIVATE cxx_std_20)
        target_link_libraries(origo-d3d12-capability-probe PRIVATE d3d12 dxgi dxguid version)
        origo_set_msvc_options(origo-d3d12-capability-probe)
        set_property(TARGET origo-d3d12-capability-probe PROPERTY FOLDER "Tests")
        set_property(TARGET origo-d3d12-capability-probe PROPERTY EXCLUDE_FROM_DEFAULT_BUILD ON)
        origo_source_tree(origo-d3d12-capability-probe tools/d3d12)
    endif()

    set(origo_d3d12_queue_test src/rhi/tests/D3D12QueueTests.cpp)
    if(ORIGO_ENABLE_D3D12)
        add_executable(origo-rhi-d3d12-queue-tests EXCLUDE_FROM_ALL
            ${origo_d3d12_queue_test}
        )
        origo_set_msvc_options(origo-rhi-d3d12-queue-tests)
        origo_deploy_agility_sdk(origo-rhi-d3d12-queue-tests)
        target_link_libraries(origo-rhi-d3d12-queue-tests PRIVATE origo::core origo::rhi)
        set_property(TARGET origo-rhi-d3d12-queue-tests PROPERTY FOLDER "Tests")
        origo_source_tree(origo-rhi-d3d12-queue-tests src/rhi/tests)
        if(BUILD_TESTING)
            set_property(TARGET origo-rhi-d3d12-queue-tests PROPERTY EXCLUDE_FROM_ALL OFF)
            add_test(NAME origo-rhi-d3d12-classification COMMAND origo-rhi-d3d12-queue-tests classification)
            add_test(NAME origo-rhi-d3d12-waits COMMAND origo-rhi-d3d12-queue-tests waits)
            add_test(NAME origo-rhi-d3d12-storage COMMAND origo-rhi-d3d12-queue-tests storage)
            add_test(NAME origo-rhi-d3d12-removal COMMAND origo-rhi-d3d12-queue-tests removal
                     CONFIGURATIONS Debug Develop)
            set_tests_properties(origo-rhi-d3d12-waits origo-rhi-d3d12-storage
                                 origo-rhi-d3d12-removal PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 45)
            if(ORIGO_DEPLOY_D3D12_DEBUG_LAYER)
                add_test(NAME origo-rhi-d3d12-cancel-close-error
                         COMMAND origo-rhi-d3d12-queue-tests cancel-close-error)
                set_tests_properties(origo-rhi-d3d12-cancel-close-error PROPERTIES
                    ENVIRONMENT "ORIGO_D3D12_DEBUG_LAYER=1" SKIP_RETURN_CODE 77 TIMEOUT 45)
            endif()
        endif()
    else()
        list(APPEND origo_disabled_sources ${origo_d3d12_queue_test})
    endif()

    set(origo_backend_test src/rhi/tests/BackendTests.cpp)
    if(ORIGO_ENABLE_VULKAN AND ORIGO_ENABLE_D3D12)
        add_executable(origo-rhi-backend-tests EXCLUDE_FROM_ALL ${origo_backend_test})
        origo_set_msvc_options(origo-rhi-backend-tests)
        origo_deploy_agility_sdk(origo-rhi-backend-tests)
        target_link_libraries(origo-rhi-backend-tests PRIVATE origo::rhi)
        set_property(TARGET origo-rhi-backend-tests PROPERTY FOLDER "Tests")
        origo_source_tree(origo-rhi-backend-tests src/rhi/tests)
        if(BUILD_TESTING)
            set_property(TARGET origo-rhi-backend-tests PROPERTY EXCLUDE_FROM_ALL OFF)
            add_test(NAME origo-rhi-backends COMMAND origo-rhi-backend-tests)
            set_tests_properties(origo-rhi-backends PROPERTIES SKIP_RETURN_CODE 77)
        endif()
    else()
        list(APPEND origo_disabled_sources ${origo_backend_test})
    endif()

    if(WIN32)
        set(origo_vulkan_wait_fault_sources
            src/rhi/tests/VulkanWaitFaults.cpp
            src/rhi/tests/VulkanWaitFaults.h
        )
        add_executable(origo-rhi-swapchain-tests EXCLUDE_FROM_ALL
            src/rhi/tests/SwapchainTests.cpp
        )
        origo_set_msvc_options(origo-rhi-swapchain-tests)
        target_compile_definitions(origo-rhi-swapchain-tests PRIVATE
            ORIGO_BUILD_CONFIGURATION="$<CONFIG>" ${origo_backend_definitions})
        target_link_libraries(origo-rhi-swapchain-tests PRIVATE origo::rhi user32)
        if(ORIGO_ENABLE_VULKAN)
            target_sources(origo-rhi-swapchain-tests PRIVATE ${origo_vulkan_wait_fault_sources})
            target_link_libraries(origo-rhi-swapchain-tests PRIVATE Vulkan::Headers)
        else()
            list(APPEND origo_disabled_sources ${origo_vulkan_wait_fault_sources})
        endif()
        if(ORIGO_ENABLE_D3D12)
            origo_deploy_agility_sdk(origo-rhi-swapchain-tests)
        endif()
        set_property(TARGET origo-rhi-swapchain-tests PROPERTY FOLDER "Tests")
        origo_source_tree(origo-rhi-swapchain-tests src/rhi/tests)
        if(BUILD_TESTING)
            find_package(Python3 3.8 REQUIRED COMPONENTS Interpreter)
            set_property(TARGET origo-rhi-swapchain-tests PROPERTY EXCLUDE_FROM_ALL OFF)
            # Extra arguments go to the runner, or to add_test after a CONFIGURATIONS keyword.
            function(origo_add_swapchain_test name scenario)
                add_test(NAME "${name}"
                    COMMAND "${Python3_EXECUTABLE}" -B
                        "${CMAKE_CURRENT_SOURCE_DIR}/src/rhi/tests/run_swapchain_checks.py"
                        --test-program "$<TARGET_FILE:origo-rhi-swapchain-tests>" --ctest-case "${scenario}"
                    ${ARGN}
                )
                set_tests_properties("${name}" PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 45)
            endfunction()
            # Without the deployed Debug Layer the D3D12 entries check the logs only.
            set(d3d12_validation)
            if(NOT ORIGO_DEPLOY_D3D12_DEBUG_LAYER)
                set(d3d12_validation --no-debug-layer)
            endif()
            foreach(scenario IN ITEMS
                    cancel-acquire-continue cancel-acquire-rebuild cancel-acquire-close
                    cancel-record-continue cancel-record-rebuild cancel-record-close
                    rebuild-chain-fifo rebuild-chain-mailbox foreign-objects)
                if(ORIGO_ENABLE_VULKAN)
                    origo_add_swapchain_test("origo-rhi-swapchain-${scenario}" "${scenario}")
                endif()
                if(ORIGO_ENABLE_D3D12)
                    origo_add_swapchain_test("origo-rhi-d3d12-swapchain-${scenario}" "${scenario}"
                        --backend d3d12 ${d3d12_validation})
                endif()
            endforeach()
            if(ORIGO_ENABLE_VULKAN)
                foreach(scenario IN ITEMS native-rebuild-collect-error native-shutdown-device-lost)
                    origo_add_swapchain_test("origo-rhi-swapchain-${scenario}" "${scenario}")
                endforeach()
            endif()
        endif()
    endif()
endif()

if(PROJECT_IS_TOP_LEVEL)
    if(TARGET origo-sandbox)
        set_property(TARGET origo-sandbox PROPERTY FOLDER "Apps")
    endif()
    foreach(library IN ITEMS origo_core origo_rhi origo_rhi_vulkan origo_rhi_d3d12)
        if(TARGET ${library})
            set_property(TARGET ${library} PROPERTY FOLDER "Libs")
        endif()
    endforeach()
endif()

# Check platform sources on Windows, where the Win32 file lists are active.
if(PROJECT_IS_TOP_LEVEL AND WIN32)
    origo_check_source_trees(${origo_disabled_sources})
endif()
