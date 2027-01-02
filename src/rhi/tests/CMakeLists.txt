# The standalone consumer has its own top-level project.
origo_exclude_sources(consumer/Main.cpp consumer/Triangle.h consumer/Win32Triangle.cpp)

set(origoNoAdapterExitCode 77)

add_library(origo_rhi_result_test_support INTERFACE)
target_sources(origo_rhi_result_test_support INTERFACE FILE_SET HEADERS
    BASE_DIRS support/include
    FILES support/include/origo/rhi/test/ResultTestSupport.h)
target_link_libraries(origo_rhi_result_test_support INTERFACE origo::rhi)
origo_source_tree(origo_rhi_result_test_support .)

add_library(origo_rhi_readback_support STATIC EXCLUDE_FROM_ALL ReadbackDiagnostics.cpp ReadbackDiagnostics.h)
target_sources(origo_rhi_readback_support PUBLIC FILE_SET HEADERS
    BASE_DIRS support/include FILES support/include/origo/rhi/test/ExecutionReceipt.h)
origo_set_msvc_options(origo_rhi_readback_support)
target_compile_definitions(origo_rhi_readback_support PRIVATE
    ORIGO_BUILD_CONFIGURATION="$<IF:$<BOOL:$<CONFIG>>,$<CONFIG>,unspecified>")
target_link_libraries(origo_rhi_readback_support PUBLIC origo::rhi)
set_property(TARGET origo_rhi_readback_support PROPERTY FOLDER "Tests/RHI")
origo_source_tree(origo_rhi_readback_support .)

add_executable(origo-rhi-readback-tests EXCLUDE_FROM_ALL
    ReadbackTests.cpp
    TestExitCode.h
    offscreen_recipe.py
    readback.py
    recipes/draw-triangle.json
    recipes/red-cyan.json
    run_clear_recipe.py
    test_run_clear_recipe.py
)
origo_set_msvc_options(origo-rhi-readback-tests)
target_link_libraries(origo-rhi-readback-tests PRIVATE origo_rhi_readback_support origo_rhi_result_test_support)
if(ORIGO_ENABLE_D3D12)
    origo_deploy_agility_sdk(origo-rhi-readback-tests)
endif()
set_property(TARGET origo-rhi-readback-tests PROPERTY FOLDER "Tests/RHI")
origo_source_tree(origo-rhi-readback-tests .)
add_executable(origo-rhi-adapter-selection-tests EXCLUDE_FROM_ALL
    AdapterSelectionTests.cpp
    ReadbackDiagnostics.h
)
origo_set_msvc_options(origo-rhi-adapter-selection-tests)
target_link_libraries(origo-rhi-adapter-selection-tests PRIVATE origo::rhi)
set_property(TARGET origo-rhi-adapter-selection-tests PROPERTY FOLDER "Tests/RHI")
origo_source_tree(origo-rhi-adapter-selection-tests .)
add_library(origo_rhi_test_support STATIC EXCLUDE_FROM_ALL
    FakeBackend.cpp
    FakeBackend.h
    TestDevice.cpp
)
target_sources(origo_rhi_test_support PUBLIC FILE_SET HEADERS
    BASE_DIRS support/include
    FILES support/include/origo/rhi/test/TestDevice.h)
if(WIN32)
    target_sources(origo_rhi_test_support PRIVATE support/win32/AllocationCounter.cpp)
    target_sources(origo_rhi_test_support PUBLIC FILE_SET HEADERS
        FILES support/include/origo/rhi/test/AllocationCounter.h)
endif()
target_link_libraries(origo_rhi_test_support PUBLIC origo::rhi)
origo_include_rhi_internals(origo_rhi_test_support)
origo_set_msvc_options(origo_rhi_test_support)
set_property(TARGET origo_rhi_test_support PROPERTY FOLDER "Tests/RHI")
origo_source_tree(origo_rhi_test_support .)

add_executable(origo-rhi-contract-tests EXCLUDE_FROM_ALL
    BindlessContractSupport.h
    BindlessContractTests.cpp
    CommandRecordingContractTests.cpp
    ContractTestSupport.h
    ContractTests.cpp
    PipelineContractTests.cpp
    ResourceContractTests.cpp
    RhiTestAccess.h
)
target_sources(origo-rhi-contract-tests PRIVATE WindowContractTests.cpp)
origo_set_msvc_options(origo-rhi-contract-tests)
origo_include_rhi_internals(origo-rhi-contract-tests)
target_link_libraries(origo-rhi-contract-tests PRIVATE origo_rhi_test_support origo_rhi_result_test_support)
set_property(TARGET origo-rhi-contract-tests PROPERTY FOLDER "Tests/RHI")
origo_source_tree(origo-rhi-contract-tests .)
add_executable(origo-rhi-timestamp-tests EXCLUDE_FROM_ALL TimestampTests.cpp TestExitCode.h run_timestamps.py)
origo_set_msvc_options(origo-rhi-timestamp-tests)
target_link_libraries(origo-rhi-timestamp-tests PRIVATE origo::rhi origo_rhi_result_test_support)
if(ORIGO_ENABLE_D3D12)
    origo_deploy_agility_sdk(origo-rhi-timestamp-tests)
endif()
set_property(TARGET origo-rhi-timestamp-tests PROPERTY FOLDER "Tests/RHI")
origo_source_tree(origo-rhi-timestamp-tests .)

add_executable(origo-rhi-timestamp-contract-tests EXCLUDE_FROM_ALL TimestampContractTests.cpp)
origo_set_msvc_options(origo-rhi-timestamp-contract-tests)
origo_include_rhi_internals(origo-rhi-timestamp-contract-tests)
target_link_libraries(origo-rhi-timestamp-contract-tests PRIVATE origo_rhi_test_support origo_rhi_result_test_support)
set_property(TARGET origo-rhi-timestamp-contract-tests PROPERTY FOLDER "Tests/RHI")
origo_source_tree(origo-rhi-timestamp-contract-tests .)
if(BUILD_TESTING)
    set_property(TARGET origo-rhi-timestamp-contract-tests origo-rhi-timestamp-tests PROPERTY EXCLUDE_FROM_ALL OFF)
    foreach(api IN ITEMS vulkan d3d12)
        string(TOUPPER "${api}" apiUpper)
        if(ORIGO_ENABLE_${apiUpper})
            add_test(NAME origo-rhi-timestamp-${api} COMMAND origo-rhi-timestamp-tests ${api})
            set_tests_properties(origo-rhi-timestamp-${api} PROPERTIES LABELS "core;gpu"
                SKIP_RETURN_CODE ${origoNoAdapterExitCode} TIMEOUT 60
                FAIL_REGULAR_EXPRESSION "VUID-|SYNC-HAZARD|Validation (Error|Warning)|ORIGO_D3D12_VALIDATION .* (failed:|warning|error)")
        endif()
    endforeach()
    if(ORIGO_ENABLE_D3D12 AND ORIGO_DEPLOY_D3D12_DEBUG_LAYER)
        set_tests_properties(origo-rhi-timestamp-d3d12 PROPERTIES ENVIRONMENT "ORIGO_D3D12_DEBUG_LAYER=1")
    endif()
    foreach(scenario IN ITEMS arithmetic unsupported lifecycle retirement failures terminal)
        add_test(NAME origo-rhi-timestamp-${scenario} COMMAND origo-rhi-timestamp-contract-tests ${scenario})
        set_tests_properties(origo-rhi-timestamp-${scenario} PROPERTIES LABELS core)
    endforeach()
    set_tests_properties(origo-rhi-timestamp-failures origo-rhi-timestamp-terminal PROPERTIES LABELS extended)
endif()

if(origoWin32Surface)
    add_executable(origo-rhi-surface-tests EXCLUDE_FROM_ALL Win32SurfaceTests.cpp)
    origo_set_msvc_options(origo-rhi-surface-tests)
    target_link_libraries(origo-rhi-surface-tests PRIVATE origo_rhi_result_test_support user32)
    if(ORIGO_ENABLE_VULKAN)
        target_link_libraries(origo-rhi-surface-tests PRIVATE origo_vulkan_headers)
    endif()
    if(ORIGO_ENABLE_D3D12)
        origo_deploy_agility_sdk(origo-rhi-surface-tests)
    endif()
    set_property(TARGET origo-rhi-surface-tests PROPERTY FOLDER "Tests/RHI")
    origo_source_tree(origo-rhi-surface-tests .)
    if(BUILD_TESTING)
        set_property(TARGET origo-rhi-surface-tests PROPERTY EXCLUDE_FROM_ALL OFF)
        add_test(NAME origo-rhi-surface-creation COMMAND origo-rhi-surface-tests)
        set_tests_properties(origo-rhi-surface-creation PROPERTIES LABELS extended)
    endif()
else()
    origo_exclude_sources(Win32SurfaceTests.cpp)
endif()

if(ORIGO_RHI_WINDOW STREQUAL "NONE")
    add_executable(origo-rhi-offscreen-instance-tests EXCLUDE_FROM_ALL OffscreenInstanceTests.cpp)
    origo_set_msvc_options(origo-rhi-offscreen-instance-tests)
    target_link_libraries(origo-rhi-offscreen-instance-tests PRIVATE origo::rhi)
    set_property(TARGET origo-rhi-offscreen-instance-tests PROPERTY FOLDER "Tests/RHI")
    origo_source_tree(origo-rhi-offscreen-instance-tests .)
    if(BUILD_TESTING)
        set_property(TARGET origo-rhi-offscreen-instance-tests PROPERTY EXCLUDE_FROM_ALL OFF)
        add_test(NAME origo-rhi-offscreen-instance COMMAND origo-rhi-offscreen-instance-tests)
        set_tests_properties(origo-rhi-offscreen-instance PROPERTIES LABELS core)
    endif()
else()
    origo_exclude_sources(OffscreenInstanceTests.cpp)
endif()

if(ORIGO_ENABLE_VULKAN AND NOT ORIGO_RHI_WINDOW STREQUAL "NONE")
    add_executable(origo-rhi-vulkan-presentation-tests EXCLUDE_FROM_ALL VulkanPresentationTests.cpp)
    origo_set_msvc_options(origo-rhi-vulkan-presentation-tests)
    origo_include_rhi_internals(origo-rhi-vulkan-presentation-tests)
    target_include_directories(origo-rhi-vulkan-presentation-tests PRIVATE ../vulkan)
    target_link_libraries(origo-rhi-vulkan-presentation-tests PRIVATE
        origo::rhi origo_vulkan_headers origo_rhi_result_test_support)
    if(WIN32)
        target_link_libraries(origo-rhi-vulkan-presentation-tests PRIVATE origo_rhi_test_support)
    endif()
    set_property(TARGET origo-rhi-vulkan-presentation-tests PROPERTY FOLDER "Tests/RHI")
    origo_source_tree(origo-rhi-vulkan-presentation-tests .)
    if(BUILD_TESTING)
        set_property(TARGET origo-rhi-vulkan-presentation-tests PROPERTY EXCLUDE_FROM_ALL OFF)
        add_test(NAME origo-rhi-vulkan-presentation COMMAND origo-rhi-vulkan-presentation-tests)
        set_tests_properties(origo-rhi-vulkan-presentation PROPERTIES LABELS core)
    endif()
else()
    origo_exclude_sources(VulkanPresentationTests.cpp)
endif()

set(origo_vulkan_result_test VulkanResultTests.cpp)
if(ORIGO_ENABLE_VULKAN)
    add_executable(origo-rhi-vulkan-result-tests EXCLUDE_FROM_ALL ${origo_vulkan_result_test})
    origo_set_msvc_options(origo-rhi-vulkan-result-tests)
    origo_include_rhi_internals(origo-rhi-vulkan-result-tests)
    target_include_directories(origo-rhi-vulkan-result-tests PRIVATE ../vulkan)
    target_link_libraries(origo-rhi-vulkan-result-tests PRIVATE
        origo::rhi origo_vulkan_headers origo_rhi_result_test_support)
    set_property(TARGET origo-rhi-vulkan-result-tests PROPERTY FOLDER "Tests/RHI")
    origo_source_tree(origo-rhi-vulkan-result-tests .)
else()
    origo_exclude_sources(${origo_vulkan_result_test})
endif()
if(BUILD_TESTING)
    set_property(TARGET origo-rhi-readback-tests PROPERTY EXCLUDE_FROM_ALL OFF)
    if(NOT CMAKE_CROSSCOMPILING)
        find_package(Python3 3.8 REQUIRED COMPONENTS Interpreter)
        add_test(NAME origo-rhi-triangle-reader
            COMMAND "${Python3_EXECUTABLE}" -B -E -S -m unittest src.rhi.tests.test_run_triangle)
        set_tests_properties(origo-rhi-triangle-reader PROPERTIES LABELS core)
        add_test(NAME origo-rhi-recipe-reader
            COMMAND "${Python3_EXECUTABLE}" -B -E -S -m unittest src.rhi.tests.test_run_clear_recipe)
        set_tests_properties(origo-rhi-recipe-reader PROPERTIES LABELS core)
        foreach(api IN ITEMS vulkan d3d12)
            string(TOUPPER "${api}" apiUpper)
            if(ORIGO_ENABLE_${apiUpper})
                add_test(NAME origo-rhi-adapters-${api}
                    COMMAND origo-rhi-readback-tests --backend ${api} --list-adapters)
                set_tests_properties(origo-rhi-adapters-${api} PROPERTIES LABELS extended TIMEOUT 60)
                set(clearCommand "${Python3_EXECUTABLE}" -B -E -S
                    "${CMAKE_CURRENT_SOURCE_DIR}/run_clear_recipe.py" --ctest
                    --exe "$<TARGET_FILE:origo-rhi-readback-tests>" --backend ${api})
                add_test(NAME origo-rhi-clear-${api} COMMAND ${clearCommand})
                set(validation)
                if(api STREQUAL "d3d12" AND ORIGO_DEPLOY_D3D12_DEBUG_LAYER)
                    set(validation --strict-validation)
                endif()
                add_test(NAME origo-rhi-clear-padded-${api}
                    COMMAND ${clearCommand} --row-alignment 256 ${validation})
                set_tests_properties(origo-rhi-clear-${api} PROPERTIES LABELS "core;gpu")
                set_tests_properties(origo-rhi-clear-padded-${api} PROPERTIES LABELS "extended;gpu")
                set_tests_properties(origo-rhi-clear-${api} origo-rhi-clear-padded-${api}
                    PROPERTIES SKIP_RETURN_CODE ${origoNoAdapterExitCode} TIMEOUT 75)
            endif()
        endforeach()
    endif()
    if(ORIGO_ENABLE_VULKAN)
        add_test(NAME origo-rhi-readback COMMAND origo-rhi-readback-tests)
        set_tests_properties(origo-rhi-readback PROPERTIES LABELS core)
        add_test(NAME origo-rhi-linear-readback COMMAND origo-rhi-readback-tests --linear)
        add_test(NAME origo-rhi-texture-transfer COMMAND origo-rhi-readback-tests --texture-transfer)
        add_test(NAME origo-rhi-shader-barriers COMMAND origo-rhi-readback-tests --shader-barriers)
        set_tests_properties(origo-rhi-readback origo-rhi-linear-readback
            origo-rhi-texture-transfer origo-rhi-shader-barriers
            PROPERTIES SKIP_RETURN_CODE ${origoNoAdapterExitCode})
        set_tests_properties(origo-rhi-linear-readback origo-rhi-texture-transfer origo-rhi-shader-barriers PROPERTIES
            LABELS extended
            FAIL_REGULAR_EXPRESSION "VUID-|SYNC-HAZARD|Validation (Error|Warning)")
        set_property(TARGET origo-rhi-vulkan-result-tests PROPERTY EXCLUDE_FROM_ALL OFF)
        add_test(NAME origo-rhi-vulkan-classification COMMAND origo-rhi-vulkan-result-tests)
        set_tests_properties(origo-rhi-vulkan-classification PROPERTIES LABELS core)
    endif()
    if(ORIGO_ENABLE_D3D12)
        add_test(NAME origo-rhi-readback-d3d12 COMMAND origo-rhi-readback-tests --d3d12)
        set_tests_properties(origo-rhi-readback-d3d12 PROPERTIES LABELS core)
        add_test(NAME origo-rhi-linear-readback-d3d12
                 COMMAND origo-rhi-readback-tests --d3d12 --linear)
        add_test(NAME origo-rhi-texture-transfer-d3d12
                 COMMAND origo-rhi-readback-tests --d3d12 --texture-transfer)
        add_test(NAME origo-rhi-shader-barriers-d3d12
                 COMMAND origo-rhi-readback-tests --d3d12 --shader-barriers)
        set_tests_properties(origo-rhi-readback-d3d12 origo-rhi-linear-readback-d3d12
            origo-rhi-texture-transfer-d3d12 origo-rhi-shader-barriers-d3d12
            PROPERTIES SKIP_RETURN_CODE ${origoNoAdapterExitCode} TIMEOUT 45)
        set_tests_properties(origo-rhi-linear-readback-d3d12 origo-rhi-texture-transfer-d3d12 origo-rhi-shader-barriers-d3d12 PROPERTIES
            LABELS extended
            FAIL_REGULAR_EXPRESSION "ORIGO_D3D12_VALIDATION .* failed:")
        if(ORIGO_DEPLOY_D3D12_DEBUG_LAYER)
            set_tests_properties(origo-rhi-texture-transfer-d3d12 origo-rhi-shader-barriers-d3d12 PROPERTIES
                ENVIRONMENT "ORIGO_D3D12_DEBUG_LAYER=1")
        endif()
    endif()
    set_property(TARGET origo-rhi-adapter-selection-tests PROPERTY EXCLUDE_FROM_ALL OFF)
    add_test(NAME origo-rhi-adapter-selection COMMAND origo-rhi-adapter-selection-tests)
    set_tests_properties(origo-rhi-adapter-selection PROPERTIES LABELS core)
    set_property(TARGET origo-rhi-contract-tests PROPERTY EXCLUDE_FROM_ALL OFF)
    foreach(scenario IN ITEMS smoke error-format queue-identity submit-not-enqueued
                              cancel-rejected-submit wait-timeout device-lost execution-unknown submit-diagnostics
                              shutdown-timeout resource-identity
                              resource-retirement resource-registry-growth resource-readback
                              resource-descriptions linear-readback linear-readback-fault
                              texture-transfer shader-barriers bindless-requests bindless-views bindless-sampler-leases
                              bindless-arguments bindless-submit-retry bindless-cancel-rejected
                              bindless-close-failure bindless-growth-submit bindless-growth-cancel
                              bindless-device-lost bindless-execution-unknown bindless-shutdown
                              bindless-shutdown-timeout pipeline-descriptions pipeline-mesh mesh-indirect pipeline-submit-retry
                              pipeline-cancel dispatch-arguments dispatch-layouts draw-arguments draw-layouts
                              texture-subresource-layouts texture-subresource-views attachment-operations)
        add_test(NAME origo-rhi-contract-${scenario} COMMAND origo-rhi-contract-tests ${scenario})
        set_tests_properties(origo-rhi-contract-${scenario} PROPERTIES LABELS core)
    endforeach()
    set(windowDiagnosticCases)
    if(WIN32)
        list(APPEND windowDiagnosticCases device-description shutdown-description shutdown-description-recovered)
    endif()
    foreach(scenario IN ITEMS
            ${windowDiagnosticCases} wait-lost-diagnostic wait-lost-fallback reject-diagnostic return-diagnostic returned-diagnostic
            present-modes host-settlement submit-not-enqueued cleanup-not-enqueued cleanup-exhausted
            present-not-enqueued cleanup-present-not-enqueued present-error-returned
            present-execution-unknown present-diagnostic drain-diagnostic drain-fallback
            wait-timeout wait-exhausted
            shutdown-timeout shutdown-unconfirmed device-lost execution-unknown
            rebuild-collect-error rebuild-device-lost expired-acquisition adapter-capacity bindless-return)
        add_test(NAME origo-rhi-contract-window-${scenario}
                 COMMAND origo-rhi-contract-tests window-${scenario})
        set_tests_properties(origo-rhi-contract-window-${scenario} PROPERTIES LABELS core)
    endforeach()
endif()
set(origo_dynamic_buffer_tests DynamicBufferTests.cpp DynamicBufferTests.h)
set(origo_rhi_test_access "${CMAKE_CURRENT_SOURCE_DIR}/RhiTestAccess.h")
set(origo_vulkan_queue_test VulkanQueueTests.cpp)
if(ORIGO_ENABLE_VULKAN)
    add_executable(origo-rhi-vulkan-queue-tests EXCLUDE_FROM_ALL)
    target_sources(origo-rhi-vulkan-queue-tests PRIVATE
        ${origo_vulkan_queue_test}
        ${origo_dynamic_buffer_tests}
        "${origo_rhi_test_access}"
    )
    origo_set_msvc_options(origo-rhi-vulkan-queue-tests)
    origo_include_rhi_internals(origo-rhi-vulkan-queue-tests)
    target_include_directories(origo-rhi-vulkan-queue-tests SYSTEM PRIVATE "${origo_vma_SOURCE_DIR}/include")
    target_link_libraries(origo-rhi-vulkan-queue-tests PRIVATE
        origo::rhi origo_vulkan_loader origo_rhi_result_test_support)
    set_property(TARGET origo-rhi-vulkan-queue-tests PROPERTY FOLDER "Tests/RHI")
    origo_source_tree(origo-rhi-vulkan-queue-tests .)
    if(BUILD_TESTING)
        set_property(TARGET origo-rhi-vulkan-queue-tests PROPERTY EXCLUDE_FROM_ALL OFF)
        add_test(NAME origo-rhi-vulkan-dynamic COMMAND origo-rhi-vulkan-queue-tests)
        set_tests_properties(origo-rhi-vulkan-dynamic PROPERTIES LABELS extended
            SKIP_RETURN_CODE ${origoNoAdapterExitCode} TIMEOUT 45
            FAIL_REGULAR_EXPRESSION "VUID-|SYNC-HAZARD|Validation (Error|Warning)")
    endif()
else()
    origo_exclude_sources(${origo_vulkan_queue_test})
endif()

set(origo_d3d12_queue_test D3D12QueueTests.cpp)
if(ORIGO_ENABLE_D3D12)
    add_executable(origo-rhi-d3d12-queue-tests EXCLUDE_FROM_ALL
        ${origo_d3d12_queue_test}
        ${origo_dynamic_buffer_tests}
        "${origo_rhi_test_access}"
    )
    origo_set_msvc_options(origo-rhi-d3d12-queue-tests)
    origo_include_rhi_internals(origo-rhi-d3d12-queue-tests)
    origo_deploy_agility_sdk(origo-rhi-d3d12-queue-tests)
    target_link_libraries(origo-rhi-d3d12-queue-tests PRIVATE
        origo::core origo::rhi origo_rhi_result_test_support)
    set_property(TARGET origo-rhi-d3d12-queue-tests PROPERTY FOLDER "Tests/RHI")
    origo_source_tree(origo-rhi-d3d12-queue-tests .)
    if(BUILD_TESTING)
        set_property(TARGET origo-rhi-d3d12-queue-tests PROPERTY EXCLUDE_FROM_ALL OFF)
        add_test(NAME origo-rhi-d3d12-classification COMMAND origo-rhi-d3d12-queue-tests classification)
        set_tests_properties(origo-rhi-d3d12-classification PROPERTIES LABELS core)
        add_test(NAME origo-rhi-d3d12-waits COMMAND origo-rhi-d3d12-queue-tests waits)
        add_test(NAME origo-rhi-d3d12-storage COMMAND origo-rhi-d3d12-queue-tests storage)
        add_test(NAME origo-rhi-d3d12-dynamic COMMAND origo-rhi-d3d12-queue-tests dynamic)
        set_tests_properties(origo-rhi-d3d12-dynamic PROPERTIES LABELS extended
            SKIP_RETURN_CODE ${origoNoAdapterExitCode} TIMEOUT 45
            FAIL_REGULAR_EXPRESSION "ORIGO_D3D12_VALIDATION .* failed:")
        add_test(NAME origo-rhi-d3d12-removal COMMAND origo-rhi-d3d12-queue-tests removal
                 CONFIGURATIONS Debug Develop)
        set_tests_properties(origo-rhi-d3d12-waits origo-rhi-d3d12-storage
            origo-rhi-d3d12-removal PROPERTIES LABELS extended
            SKIP_RETURN_CODE ${origoNoAdapterExitCode} TIMEOUT 45)
        if(ORIGO_DEPLOY_D3D12_DEBUG_LAYER)
            add_test(NAME origo-rhi-d3d12-cancel-close-error
                     COMMAND origo-rhi-d3d12-queue-tests cancel-close-error)
            set_tests_properties(origo-rhi-d3d12-cancel-close-error PROPERTIES
                LABELS extended
                ENVIRONMENT "ORIGO_D3D12_DEBUG_LAYER=1" SKIP_RETURN_CODE ${origoNoAdapterExitCode} TIMEOUT 45)
        endif()
    endif()
else()
    origo_exclude_sources(${origo_d3d12_queue_test})
endif()

set(origo_backend_test BackendTests.cpp)
if(ORIGO_ENABLE_VULKAN AND ORIGO_ENABLE_D3D12)
    origo_enable_platform_process()
    add_executable(origo-rhi-backend-tests EXCLUDE_FROM_ALL ${origo_backend_test})
    origo_set_msvc_options(origo-rhi-backend-tests)
    origo_deploy_agility_sdk(origo-rhi-backend-tests)
    target_link_libraries(origo-rhi-backend-tests PRIVATE
        origo::rhi origo::platform_process origo_rhi_result_test_support)
    set_property(TARGET origo-rhi-backend-tests PROPERTY FOLDER "Tests/RHI")
    origo_source_tree(origo-rhi-backend-tests .)
    if(BUILD_TESTING)
        set_property(TARGET origo-rhi-backend-tests PROPERTY EXCLUDE_FROM_ALL OFF)
        add_test(NAME origo-rhi-backends COMMAND origo-rhi-backend-tests)
        set_tests_properties(origo-rhi-backends PROPERTIES LABELS core SKIP_RETURN_CODE ${origoNoAdapterExitCode})
    endif()
else()
    origo_exclude_sources(${origo_backend_test})
endif()

# Shared settlement tests exercise the same code with in-memory images and no native window.
add_library(origo_rhi_frame_test_support STATIC EXCLUDE_FROM_ALL
    SwapchainTestSupport.cpp
    SwapchainTestSupport.h
    WindowFrame.cpp
    WindowFrame.h
)
origo_set_msvc_options(origo_rhi_frame_test_support)
target_compile_definitions(origo_rhi_frame_test_support PRIVATE ORIGO_BUILD_CONFIGURATION="$<CONFIG>")
target_link_libraries(origo_rhi_frame_test_support PUBLIC origo_rhi_result_test_support)
set_property(TARGET origo_rhi_frame_test_support PROPERTY FOLDER "Tests/RHI")
origo_source_tree(origo_rhi_frame_test_support .)
target_link_libraries(origo-rhi-contract-tests PRIVATE origo_rhi_frame_test_support)

set(origo_vulkan_swapchain_test_sources
    VulkanPresentProbe.cpp VulkanPresentProbe.h VulkanWaitFaults.cpp VulkanWaitFaults.h)
set(origo_dxgi_swapchain_test_sources
    D3D12PresentationTests.cpp D3D12PresentProbe.cpp D3D12PresentProbe.h)
if(origoWin32Surface)
    if(CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
        set_property(SOURCE SwapchainTests.cpp APPEND PROPERTY COMPILE_OPTIONS /we4668)
    endif()
    add_library(origo_rhi_window_test_support STATIC EXCLUDE_FROM_ALL WindowLifecycle.cpp WindowLifecycle.h)
    target_sources(origo_rhi_window_test_support PUBLIC FILE_SET HEADERS BASE_DIRS support/include
        FILES support/include/origo/rhi/test/TestWindow.h)
    origo_set_msvc_options(origo_rhi_window_test_support)
    target_compile_definitions(origo_rhi_window_test_support PRIVATE ORIGO_BUILD_CONFIGURATION="$<CONFIG>")
    target_link_libraries(origo_rhi_window_test_support PUBLIC origo_rhi_frame_test_support origo::platform
        PRIVATE origo_rhi_readback_support)
    set_property(TARGET origo_rhi_window_test_support PROPERTY FOLDER "Tests/RHI")
    origo_source_tree(origo_rhi_window_test_support .)
    add_executable(origo-rhi-swapchain-tests EXCLUDE_FROM_ALL
        SwapchainCancelTests.cpp
        SwapchainCancelTests.h
        SwapchainTests.cpp
        run_window_checks.py
        test_window_lifecycle.py
    )
    origo_set_msvc_options(origo-rhi-swapchain-tests)
    target_link_libraries(origo-rhi-swapchain-tests PRIVATE origo_rhi_window_test_support user32)
    if(ORIGO_ENABLE_VULKAN)
        target_sources(origo-rhi-swapchain-tests PRIVATE ${origo_vulkan_swapchain_test_sources})
        target_link_libraries(origo-rhi-swapchain-tests PRIVATE origo_vulkan_headers)
    else()
        origo_exclude_sources(${origo_vulkan_swapchain_test_sources})
    endif()
    if(ORIGO_ENABLE_D3D12)
        target_sources(origo-rhi-swapchain-tests PRIVATE ${origo_dxgi_swapchain_test_sources})
        origo_include_rhi_internals(origo-rhi-swapchain-tests)
        origo_deploy_agility_sdk(origo-rhi-swapchain-tests)
    else()
        origo_exclude_sources(${origo_dxgi_swapchain_test_sources})
    endif()
    set_property(TARGET origo-rhi-swapchain-tests PROPERTY FOLDER "Tests/RHI")
    origo_source_tree(origo-rhi-swapchain-tests .)
    if(BUILD_TESTING)
        find_package(Python3 3.8 REQUIRED COMPONENTS Interpreter)
        set_property(TARGET origo-rhi-swapchain-tests PROPERTY EXCLUDE_FROM_ALL OFF)
        # Extra arguments go to the runner, or to add_test after a CONFIGURATIONS keyword.
        function(origo_add_swapchain_test name scenario)
            add_test(NAME "${name}"
                COMMAND "${Python3_EXECUTABLE}" -B
                    "${CMAKE_CURRENT_SOURCE_DIR}/run_swapchain_checks.py"
                    --test-program "$<TARGET_FILE:origo-rhi-swapchain-tests>" --ctest-case "${scenario}"
                ${ARGN}
            )
            set_tests_properties("${name}" PROPERTIES LABELS extended
                SKIP_RETURN_CODE ${origoNoAdapterExitCode} TIMEOUT 45)
        endfunction()
        if(ORIGO_ENABLE_D3D12)
            add_test(NAME origo-rhi-d3d12-presentation
                COMMAND origo-rhi-swapchain-tests --check-dxgi-presentation)
            set_tests_properties(origo-rhi-d3d12-presentation PROPERTIES LABELS core)
        endif()
        # Without the deployed Debug Layer the D3D12 entries check the logs only.
        set(d3d12_validation)
        if(NOT ORIGO_DEPLOY_D3D12_DEBUG_LAYER)
            set(d3d12_validation --no-debug-layer)
        endif()
        if(NOT CMAKE_CROSSCOMPILING)
            add_test(NAME origo-rhi-window-logs COMMAND "${Python3_EXECUTABLE}" -B -E -S
                -m unittest src.rhi.tests.test_window_lifecycle)
            set_tests_properties(origo-rhi-window-logs PROPERTIES LABELS core)
            foreach(api IN ITEMS vulkan d3d12)
                string(TOUPPER "${api}" apiUpper)
                if(ORIGO_ENABLE_${apiUpper})
                    set(validation)
                    if(api STREQUAL "d3d12")
                        set(validation ${d3d12_validation})
                    endif()
                    add_test(NAME origo-rhi-window-clear-${api}
                        COMMAND "${Python3_EXECUTABLE}" -B -E -S
                            "${CMAKE_CURRENT_SOURCE_DIR}/run_window_checks.py" --ctest
                            --test-program "$<TARGET_FILE:origo-rhi-swapchain-tests>" --backend ${api} ${validation})
                    set_tests_properties(origo-rhi-window-clear-${api} PROPERTIES LABELS "extended;gpu"
                        RESOURCE_LOCK origo_window SKIP_RETURN_CODE ${origoNoAdapterExitCode} TIMEOUT 75)
                endif()
            endforeach()
        endif()
        foreach(scenario IN ITEMS
                cancel-acquire-continue cancel-acquire-rebuild cancel-acquire-close
                cancel-record-continue cancel-record-rebuild cancel-record-close
                rebuild-chain-fifo rebuild-chain-mailbox rebuild-chain-immediate foreign-objects)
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
else()
    origo_exclude_sources(WindowLifecycle.cpp WindowLifecycle.h support/include/origo/rhi/test/TestWindow.h
        SwapchainCancelTests.cpp SwapchainCancelTests.h SwapchainTests.cpp
        ${origo_vulkan_swapchain_test_sources} ${origo_dxgi_swapchain_test_sources})
endif()

add_subdirectory(bindless)

# Preserve the project build directory as the working directory for test runners.
if(BUILD_TESTING)
    get_property(origo_tests DIRECTORY PROPERTY TESTS)
    set_tests_properties(${origo_tests} PROPERTIES WORKING_DIRECTORY "${PROJECT_BINARY_DIR}")
    if(TEST origo-rhi-recipe-reader)
        set_tests_properties(origo-rhi-recipe-reader origo-rhi-triangle-reader
            PROPERTIES WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}")
    endif()
    if(TEST origo-rhi-window-logs)
        set_tests_properties(origo-rhi-window-logs PROPERTIES WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}")
    endif()
endif()
