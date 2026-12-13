include(FetchContent)
option(ORIGO_DEPLOY_D3D12_DEBUG_LAYER "Deploy the matching Agility SDK Debug Layer for validation" OFF)

set(ORIGO_AGILITY_PACKAGE_VERSION "1.619.5")
# Included at directory scope: temporaries carry the module prefix and are unset after the fetch.
set(ORIGO_AGILITY_PACKAGE_FILE "microsoft.direct3d.d3d12.${ORIGO_AGILITY_PACKAGE_VERSION}.nupkg")
set(ORIGO_AGILITY_CACHE_DIR "$ENV{NUGET_PACKAGES}")
if(NOT ORIGO_AGILITY_CACHE_DIR)
    set(ORIGO_AGILITY_CACHE_DIR "$ENV{USERPROFILE}/.nuget/packages")
endif()
cmake_path(CONVERT "${ORIGO_AGILITY_CACHE_DIR}" TO_CMAKE_PATH_LIST ORIGO_AGILITY_CACHE_DIR NORMALIZE)
set(ORIGO_AGILITY_CACHED_PACKAGE
    "${ORIGO_AGILITY_CACHE_DIR}/microsoft.direct3d.d3d12/${ORIGO_AGILITY_PACKAGE_VERSION}/${ORIGO_AGILITY_PACKAGE_FILE}")
set(ORIGO_AGILITY_PACKAGE_URL
    "https://api.nuget.org/v3-flatcontainer/microsoft.direct3d.d3d12/${ORIGO_AGILITY_PACKAGE_VERSION}/${ORIGO_AGILITY_PACKAGE_FILE}")
if(IS_ABSOLUTE "${ORIGO_AGILITY_CACHED_PACKAGE}" AND EXISTS "${ORIGO_AGILITY_CACHED_PACKAGE}")
    # CMake identifies local ZIP archives by their filename extension.
    set(ORIGO_AGILITY_PACKAGE_URL "${CMAKE_CURRENT_BINARY_DIR}/CMakeFiles/${ORIGO_AGILITY_PACKAGE_FILE}.zip")
    configure_file("${ORIGO_AGILITY_CACHED_PACKAGE}" "${ORIGO_AGILITY_PACKAGE_URL}" COPYONLY)
endif()
FetchContent_Declare(origo_agility_sdk
    URL "${ORIGO_AGILITY_PACKAGE_URL}"
    DOWNLOAD_NAME "${ORIGO_AGILITY_PACKAGE_FILE}.zip"
    URL_HASH SHA256=0e9bcf32aac9a79343ede9b21e4864950ee54577e3d8e19bfcdf002bb4e9bfd6
)
FetchContent_MakeAvailable(origo_agility_sdk)
unset(ORIGO_AGILITY_PACKAGE_FILE)
unset(ORIGO_AGILITY_CACHE_DIR)
unset(ORIGO_AGILITY_CACHED_PACKAGE)
unset(ORIGO_AGILITY_PACKAGE_URL)
set(ORIGO_AGILITY_NATIVE "${origo_agility_sdk_SOURCE_DIR}/build/native")
set(ORIGO_AGILITY_ARCH x64)
if(CMAKE_SYSTEM_PROCESSOR MATCHES "^[Aa][Rr][Mm]64$" OR CMAKE_GENERATOR_PLATFORM MATCHES "^[Aa][Rr][Mm]64$")
    set(ORIGO_AGILITY_ARCH arm64)
elseif(CMAKE_SIZEOF_VOID_P EQUAL 4)
    set(ORIGO_AGILITY_ARCH win32)
endif()

function(origo_deploy_agility_sdk target)
    set(sdkBin "${ORIGO_AGILITY_NATIVE}/bin/${ORIGO_AGILITY_ARCH}")
    set(agilityExportsSource "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../tools/d3d12/AgilityExports.cpp")
    target_include_directories(${target} SYSTEM BEFORE PRIVATE "${ORIGO_AGILITY_NATIVE}/include")
    target_compile_definitions(${target} PRIVATE ORIGO_AGILITY_PACKAGE_VERSION="${ORIGO_AGILITY_PACKAGE_VERSION}")
    target_sources(${target} PRIVATE "${agilityExportsSource}")
    source_group("Agility SDK" FILES "${agilityExportsSource}")
    # The executables share one runtime directory per configuration. Give it one
    # writer even when MSBuild links Viewer and Sandbox concurrently for the Hub.
    if(NOT TARGET origo-agility-runtime)
        set(dlls "${sdkBin}/D3D12Core.dll")
        if(ORIGO_DEPLOY_D3D12_DEBUG_LAYER)
            list(APPEND dlls "${sdkBin}/d3d12SDKLayers.dll")
        endif()
        set(destination "$<TARGET_FILE_DIR:${target}>/D3D12")
        add_custom_target(origo-agility-runtime
            COMMAND "${CMAKE_COMMAND}" -E make_directory "${destination}"
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different ${dlls} "${destination}"
            VERBATIM)
        set_property(TARGET origo-agility-runtime PROPERTY FOLDER "Build Infrastructure")
    endif()
    add_dependencies(${target} origo-agility-runtime)
endfunction()
