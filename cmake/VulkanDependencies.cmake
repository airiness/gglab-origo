add_library(origo_vulkan_headers INTERFACE IMPORTED)

if(NOT (WIN32 AND CMAKE_CXX_COMPILER_ID STREQUAL "MSVC" AND
        CMAKE_CXX_COMPILER_ARCHITECTURE_ID STREQUAL "x64"))
    find_package(Vulkan 1.4 REQUIRED)
    target_link_libraries(origo_vulkan_headers INTERFACE Vulkan::Headers)
    add_library(origo_vulkan_loader INTERFACE IMPORTED)
    target_link_libraries(origo_vulkan_loader INTERFACE Vulkan::Vulkan)
    return()
endif()

include(FetchContent)
set(ORIGO_VULKAN_PACKAGE_CACHE "" CACHE PATH "Directory containing the locked Vulkan source archives")
set(origoVulkanVersion "1.4.363")
set(origoVulkanTag "v${origoVulkanVersion}")
set(origoVulkanHeadersArchive "Vulkan-Headers-${origoVulkanVersion}.tar.gz")
set(origoVulkanLoaderArchive "Vulkan-Loader-${origoVulkanVersion}.tar.gz")
set(origoVulkanHeadersUrl
    "https://codeload.github.com/KhronosGroup/Vulkan-Headers/tar.gz/refs/tags/${origoVulkanTag}")
set(origoVulkanLoaderUrl
    "https://codeload.github.com/KhronosGroup/Vulkan-Loader/tar.gz/refs/tags/${origoVulkanTag}")
if(ORIGO_VULKAN_PACKAGE_CACHE AND
   EXISTS "${ORIGO_VULKAN_PACKAGE_CACHE}/${origoVulkanHeadersArchive}")
    set(origoVulkanHeadersUrl "${ORIGO_VULKAN_PACKAGE_CACHE}/${origoVulkanHeadersArchive}")
endif()
if(ORIGO_VULKAN_PACKAGE_CACHE AND
   EXISTS "${ORIGO_VULKAN_PACKAGE_CACHE}/${origoVulkanLoaderArchive}")
    set(origoVulkanLoaderUrl "${ORIGO_VULKAN_PACKAGE_CACHE}/${origoVulkanLoaderArchive}")
endif()

# Use the headers and module definition without adding either upstream build.
FetchContent_Declare(origo_vulkan_headers
    URL "${origoVulkanHeadersUrl}"
    DOWNLOAD_NAME "${origoVulkanHeadersArchive}"
    URL_HASH SHA256=cbaf687d3c59b9666fe080e7f8396b6b4f4d344a768ee6b337c59852f4526b68
    SOURCE_SUBDIR origo-unused
)
FetchContent_Declare(origo_vulkan_loader
    URL "${origoVulkanLoaderUrl}"
    DOWNLOAD_NAME "${origoVulkanLoaderArchive}"
    URL_HASH SHA256=cc520304a4d8de9a6a1699553d6090aef0c25f87ef6cbc16b7c84ebd99093264
    SOURCE_SUBDIR origo-unused
)
FetchContent_MakeAvailable(origo_vulkan_headers origo_vulkan_loader)
target_include_directories(origo_vulkan_headers INTERFACE "${origo_vulkan_headers_SOURCE_DIR}/include")

# Generate only the import library; Windows resolves vulkan-1.dll at runtime.
set(origoVulkanDef "${origo_vulkan_loader_SOURCE_DIR}/loader/vulkan-1.def")
set(origoVulkanImportLibrary "${CMAKE_CURRENT_BINARY_DIR}/vulkan-1.lib")
add_custom_command(
    OUTPUT "${origoVulkanImportLibrary}"
    BYPRODUCTS "${CMAKE_CURRENT_BINARY_DIR}/vulkan-1.exp"
    COMMAND "${CMAKE_AR}" /NOLOGO /MACHINE:X64 "/DEF:${origoVulkanDef}" "/OUT:${origoVulkanImportLibrary}"
    DEPENDS "${origoVulkanDef}"
    COMMENT "Generating the Vulkan loader import library"
    VERBATIM
)
add_custom_target(origo_vulkan_import_library DEPENDS "${origoVulkanImportLibrary}")
set_property(TARGET origo_vulkan_import_library PROPERTY FOLDER "Build Infrastructure/Dependencies")
add_library(origo_vulkan_loader UNKNOWN IMPORTED)
set_target_properties(origo_vulkan_loader PROPERTIES
    IMPORTED_LOCATION "${origoVulkanImportLibrary}"
    INTERFACE_LINK_LIBRARIES origo_vulkan_headers
)
add_dependencies(origo_vulkan_loader origo_vulkan_import_library)
