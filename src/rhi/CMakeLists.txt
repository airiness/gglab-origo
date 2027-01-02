# RHI internals use the exported ABI definitions at compile time.
function(origo_include_rhi_internals target)
    target_include_directories(${target} PRIVATE
        "${CMAKE_CURRENT_FUNCTION_LIST_DIR}"
        "$<TARGET_PROPERTY:origo_shader,HEADER_DIRS>"
    )
endfunction()

add_library(origo_rhi STATIC
    AdapterSelection.cpp
    Backend.h
    BindingArguments.h
    Bindless.cpp
    BindlessLimits.h
    CommandList.cpp
    DescriptorRegistry.cpp
    DescriptorRegistry.h
    Device.cpp
    Instance.cpp
    Pipeline.cpp
    Queue.cpp
    ResourceRegistry.h
    Resources.cpp
    RhiError.cpp
    RhiImpl.h
    Surface.cpp
    Swapchain.cpp
    Timestamp.cpp
)
add_library(origo::rhi ALIAS origo_rhi)
origo_set_msvc_options(origo_rhi)
origo_include_rhi_internals(origo_rhi)
target_compile_features(origo_rhi PUBLIC cxx_std_20)
# Backend object libraries do not inherit usage requirements from the library consuming them.
set(origo_window_definitions
    ORIGO_RHI_HAS_WIN32_SURFACE=$<BOOL:${origoWin32Surface}>
    ORIGO_RHI_HAS_PRESENTATION=$<NOT:$<STREQUAL:${ORIGO_RHI_WINDOW},NONE>>
)
target_compile_definitions(origo_rhi PUBLIC
    ${origo_window_definitions}
    ORIGO_RHI_HAS_VULKAN=$<BOOL:${ORIGO_ENABLE_VULKAN}>
    ORIGO_RHI_HAS_D3D12=$<BOOL:${ORIGO_ENABLE_D3D12}>
)
target_link_libraries(origo_rhi PUBLIC origo::core)
target_sources(origo_rhi PUBLIC
    FILE_SET HEADERS
    BASE_DIRS include
    FILES
        include/origo/rhi/AdapterInfo.h
        include/origo/rhi/AdapterSelection.h
        include/origo/rhi/BindingArguments.h
        include/origo/rhi/Bindless.h
        include/origo/rhi/Buffer.h
        include/origo/rhi/CommandList.h
        include/origo/rhi/Device.h
        include/origo/rhi/Instance.h
        include/origo/rhi/Pipeline.h
        include/origo/rhi/Queue.h
        include/origo/rhi/ResourceHandle.h
        include/origo/rhi/RhiError.h
        include/origo/rhi/Surface.h
        include/origo/rhi/Swapchain.h
        include/origo/rhi/Texture.h
        include/origo/rhi/Timestamp.h
)
if(origoWin32Surface)
    target_sources(origo_rhi PRIVATE win32/CreateSurface.cpp win32/WindowBorrow.h)
    target_sources(origo_rhi PUBLIC
        FILE_SET HEADERS BASE_DIRS win32/include FILES win32/include/origo/rhi/win32/Surface.h)
else()
    origo_exclude_sources(win32/CreateSurface.cpp win32/WindowBorrow.h win32/include/origo/rhi/win32/Surface.h)
endif()
if(origoWindowProvider)
    target_sources(origo_rhi PRIVATE "${origoEntrySource}" "${origoBorrowHeader}")
    set_property(SOURCE "${origoEntrySource}" APPEND PROPERTY INCLUDE_DIRECTORIES "${origoEntryInclude}")
    origo_source_tree(${origoWindowProvider} "${origoSurfaceRoot}")
    origo_source_tree(origo_rhi "${origoSurfaceRoot}")
endif()
origo_source_tree(origo_rhi .)

include("${PROJECT_SOURCE_DIR}/cmake/AllocatorDependencies.cmake")

set(origo_vulkan_sources
    vulkan/VulkanAdapters.cpp
    vulkan/VulkanAdapters.h
    vulkan/VulkanBindless.cpp
    vulkan/VulkanBindless.h
    vulkan/VulkanCommandList.cpp
    vulkan/VulkanCommandList.h
    vulkan/VulkanDevice.cpp
    vulkan/VulkanDevice.h
    vulkan/VulkanInstance.cpp
    vulkan/VulkanInstance.h
    vulkan/VulkanMemoryAllocator.cpp
    vulkan/VulkanPipeline.cpp
    vulkan/VulkanQueue.cpp
    vulkan/VulkanTimestamp.cpp
    vulkan/VulkanQueue.h
    vulkan/VulkanResources.cpp
    vulkan/VulkanResources.h
    vulkan/VulkanResults.cpp
    vulkan/VulkanResults.h
)
set(origo_vulkan_window_sources
    vulkan/VulkanPresentation.cpp
    vulkan/VulkanPresentation.h
    vulkan/VulkanSurface.cpp
    vulkan/VulkanSurfaceSupport.cpp
    vulkan/VulkanSurfaceSupport.h
    vulkan/VulkanSwapchain.cpp
    vulkan/VulkanSwapchain.h
    vulkan/VulkanSwapchainGeneration.cpp
    vulkan/VulkanSwapchainGeneration.h
)
if(NOT ORIGO_RHI_WINDOW STREQUAL "NONE")
    list(APPEND origo_vulkan_sources ${origo_vulkan_window_sources})
else()
    origo_exclude_sources(${origo_vulkan_window_sources})
endif()
if(origoWin32Surface)
    list(APPEND origo_vulkan_sources vulkan/VulkanWin32Surface.cpp)
else()
    origo_exclude_sources(vulkan/VulkanWin32Surface.cpp)
endif()
if(ORIGO_ENABLE_VULKAN)
    include("${PROJECT_SOURCE_DIR}/cmake/VulkanDependencies.cmake")
    add_library(origo_rhi_vulkan OBJECT ${origo_vulkan_sources})
    target_compile_definitions(origo_rhi_vulkan PRIVATE ${origo_window_definitions})
    origo_set_msvc_options(origo_rhi_vulkan)
    target_compile_features(origo_rhi_vulkan PRIVATE cxx_std_20)
    origo_include_rhi_internals(origo_rhi_vulkan)
    target_include_directories(origo_rhi_vulkan PRIVATE include)
    target_include_directories(origo_rhi_vulkan SYSTEM PRIVATE "${origo_vma_SOURCE_DIR}/include")
    target_link_libraries(origo_rhi_vulkan PRIVATE origo::core origo_vulkan_loader)
    target_link_libraries(origo_rhi PRIVATE origo_rhi_vulkan)
    if(origoWindowProvider)
        target_sources(origo_rhi_vulkan PRIVATE "${origoPlatformSource}")
        set_property(SOURCE "${origoPlatformSource}" APPEND PROPERTY
            INCLUDE_DIRECTORIES ${origoPlatformIncludes})
        set_property(SOURCE "${origoPlatformSource}" APPEND PROPERTY
            COMPILE_DEFINITIONS ${origoPlatformDefinitions})
        if(origoWindowNativeLink)
            target_link_libraries(origo_rhi PRIVATE "${origoWindowNativeLink}")
        endif()
        origo_source_tree(origo_rhi_vulkan "${origoSurfaceRoot}")
        # The embedding application may declare more consumers after importing Origo.
        set_property(TARGET origo_rhi PROPERTY ORIGO_WINDOW_PROVIDER "${origoWindowProvider}")
        set_property(TARGET origo_rhi PROPERTY ORIGO_SELECTED_NATIVE_LINK "${origoWindowNativeLink}")
        origo_watch_surface_inputs("${CMAKE_SOURCE_DIR}")
    endif()
    origo_source_tree(origo_rhi_vulkan .)
else()
    origo_exclude_sources(${origo_vulkan_sources})
endif()

set(origo_d3d12_sources
    d3d12/D3D12Adapters.cpp
    d3d12/D3D12Adapters.h
    d3d12/D3D12Bindless.cpp
    d3d12/D3D12Bindless.h
    d3d12/D3D12CommandList.cpp
    d3d12/D3D12CommandList.h
    d3d12/D3D12Device.cpp
    d3d12/D3D12Device.h
    d3d12/D3D12Diagnostics.cpp
    d3d12/D3D12Diagnostics.h
    d3d12/D3D12Fence.cpp
    d3d12/D3D12Fence.h
    d3d12/D3D12Instance.cpp
    d3d12/D3D12Instance.h
    d3d12/D3D12Native.h
    d3d12/D3D12Pipeline.cpp
    d3d12/D3D12Queue.cpp
    d3d12/D3D12Timestamp.cpp
    d3d12/D3D12Queue.h
    d3d12/D3D12Resources.cpp
    d3d12/D3D12Resources.h
    d3d12/D3D12Results.cpp
    d3d12/D3D12Results.h
)
if(origoWin32Surface)
    list(APPEND origo_d3d12_sources d3d12/D3D12Swapchain.cpp)
else()
    origo_exclude_sources(d3d12/D3D12Swapchain.cpp)
endif()
if(ORIGO_ENABLE_D3D12)
    add_library(origo_d3d12ma OBJECT "${origo_d3d12ma_SOURCE_DIR}/src/D3D12MemAlloc.cpp")
    target_compile_features(origo_d3d12ma PRIVATE cxx_std_20)
    target_include_directories(origo_d3d12ma SYSTEM PRIVATE
        "${ORIGO_AGILITY_NATIVE}/include"
        "${origo_d3d12ma_SOURCE_DIR}/include"
    )
    target_sources(origo_rhi PRIVATE $<TARGET_OBJECTS:origo_d3d12ma>)
    if(PROJECT_IS_TOP_LEVEL)
        set_property(TARGET origo_d3d12ma PROPERTY FOLDER "ThirdParty")
    endif()

    add_library(origo_rhi_d3d12 OBJECT ${origo_d3d12_sources})
    target_compile_definitions(origo_rhi_d3d12 PRIVATE ${origo_window_definitions})
    origo_set_msvc_options(origo_rhi_d3d12)
    target_compile_features(origo_rhi_d3d12 PRIVATE cxx_std_20)
    origo_include_rhi_internals(origo_rhi_d3d12)
    target_include_directories(origo_rhi_d3d12 PRIVATE include)
    target_include_directories(origo_rhi_d3d12 SYSTEM BEFORE PRIVATE "${ORIGO_AGILITY_NATIVE}/include")
    target_include_directories(origo_rhi_d3d12 SYSTEM PRIVATE "${origo_d3d12ma_SOURCE_DIR}/include")
    target_compile_definitions(origo_rhi_d3d12 PRIVATE ORIGO_AGILITY_PACKAGE_VERSION="${ORIGO_AGILITY_PACKAGE_VERSION}")
    origo_enable_platform_file_version()
    target_link_libraries(origo_rhi_d3d12 PRIVATE
        origo::core origo::platform_file_version d3d12 dxcore dxgi dxguid)
    if(origoWin32Surface)
        target_link_libraries(origo_rhi_d3d12 PRIVATE user32)
    endif()
    target_link_libraries(origo_rhi PRIVATE origo_rhi_d3d12)
    origo_source_tree(origo_rhi_d3d12 .)
else()
    origo_exclude_sources(${origo_d3d12_sources})
endif()

# Compile each public RHI header in its own translation unit with an RHI consumer's dependencies.
if(PROJECT_IS_TOP_LEVEL)
    get_target_property(origo_rhi_public_headers origo_rhi HEADER_SET)
    get_target_property(origo_rhi_header_dirs origo_rhi HEADER_DIRS)
    set(origo_rhi_header_checks)
    foreach(header IN LISTS origo_rhi_public_headers)
        cmake_path(ABSOLUTE_PATH header BASE_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" NORMALIZE
                   OUTPUT_VARIABLE headerPath)
        foreach(directory IN LISTS origo_rhi_header_dirs)
            cmake_path(IS_PREFIX directory "${headerPath}" NORMALIZE containsHeader)
            if(containsHeader)
                cmake_path(RELATIVE_PATH headerPath BASE_DIRECTORY "${directory}" OUTPUT_VARIABLE include)
                break()
            endif()
        endforeach()
        if(NOT containsHeader)
            message(FATAL_ERROR "No RHI public include directory for ${headerPath}")
        endif()
        # The common and platform Surface headers share a filename.
        set(check "${CMAKE_CURRENT_BINARY_DIR}/rhi_public_headers/${include}.cpp")
        file(CONFIGURE OUTPUT "${check}" CONTENT "#include <${include}>\n")
        list(APPEND origo_rhi_header_checks "${check}")
    endforeach()
    add_library(origo_rhi_public_headers OBJECT ${origo_rhi_header_checks})
    origo_set_msvc_options(origo_rhi_public_headers)
    target_link_libraries(origo_rhi_public_headers PRIVATE origo::rhi)
    set_property(TARGET origo_rhi_public_headers PROPERTY FOLDER "Build Infrastructure/Checks")
endif()

# Reject undefined names in the backend preprocessor checks.
if(CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
    set_property(SOURCE Instance.cpp APPEND PROPERTY COMPILE_OPTIONS /we4668)
endif()

if(PROJECT_IS_TOP_LEVEL)
    add_subdirectory(tests)
endif()
