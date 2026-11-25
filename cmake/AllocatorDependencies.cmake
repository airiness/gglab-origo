include(FetchContent)

set(ORIGO_ALLOCATOR_PACKAGE_CACHE "" CACHE PATH "Directory containing the locked GPU allocator archives")

function(origo_fetch_allocator package repository version sha256)
    set(archive "${repository}-${version}.tar.gz")
    set(url "https://codeload.github.com/GPUOpen-LibrariesAndSDKs/${repository}/tar.gz/refs/tags/v${version}")
    if(ORIGO_ALLOCATOR_PACKAGE_CACHE AND EXISTS "${ORIGO_ALLOCATOR_PACKAGE_CACHE}/${archive}")
        set(url "${ORIGO_ALLOCATOR_PACKAGE_CACHE}/${archive}")
    endif()
    # Build the selected allocator with its backend. Skip upstream samples and build options.
    FetchContent_Declare(${package}
        URL "${url}"
        DOWNLOAD_NAME "${archive}"
        URL_HASH "SHA256=${sha256}"
        SOURCE_SUBDIR origo-unused
    )
    FetchContent_MakeAvailable(${package})
    set(${package}_SOURCE_DIR "${${package}_SOURCE_DIR}" PARENT_SCOPE)
endfunction()

if(ORIGO_ENABLE_VULKAN)
    origo_fetch_allocator(origo_vma VulkanMemoryAllocator 3.5.0
        c5f3db848fca9cb9726b41f256cc3007773321fa92a86d1e0902e66474e8a9e3)
endif()
if(ORIGO_ENABLE_D3D12)
    origo_fetch_allocator(origo_d3d12ma D3D12MemoryAllocator 3.3.0
        04e3ef68cf2608c14c74a0b0190fb3c5e3cbb62e22fb8282ea62a9411d054133)
endif()
