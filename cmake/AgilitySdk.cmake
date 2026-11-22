include(FetchContent)

set(ORIGO_AGILITY_PACKAGE_VERSION "1.619.5")
set(package "microsoft.direct3d.d3d12.${ORIGO_AGILITY_PACKAGE_VERSION}.nupkg")
set(cacheDir "$ENV{NUGET_PACKAGES}")
if(NOT cacheDir)
    set(cacheDir "$ENV{USERPROFILE}/.nuget/packages")
endif()
cmake_path(CONVERT "${cacheDir}" TO_CMAKE_PATH_LIST cacheDir NORMALIZE)
set(cachedPackage "${cacheDir}/microsoft.direct3d.d3d12/${ORIGO_AGILITY_PACKAGE_VERSION}/${package}")
set(packageUrl "https://api.nuget.org/v3-flatcontainer/microsoft.direct3d.d3d12/${ORIGO_AGILITY_PACKAGE_VERSION}/${package}")
if(IS_ABSOLUTE "${cachedPackage}" AND EXISTS "${cachedPackage}")
    set(packageUrl "${cachedPackage}")
endif()
FetchContent_Declare(origo_agility_sdk
    URL "${packageUrl}"
    DOWNLOAD_NAME "${package}.zip"
    URL_HASH SHA256=0e9bcf32aac9a79343ede9b21e4864950ee54577e3d8e19bfcdf002bb4e9bfd6
)
FetchContent_MakeAvailable(origo_agility_sdk)
set(ORIGO_AGILITY_NATIVE "${origo_agility_sdk_SOURCE_DIR}/build/native")
set(ORIGO_AGILITY_ARCH x64)
if(CMAKE_SYSTEM_PROCESSOR MATCHES "^[Aa][Rr][Mm]64$" OR CMAKE_GENERATOR_PLATFORM MATCHES "^[Aa][Rr][Mm]64$")
    set(ORIGO_AGILITY_ARCH arm64)
elseif(CMAKE_SIZEOF_VOID_P EQUAL 4)
    set(ORIGO_AGILITY_ARCH win32)
endif()

function(origo_deploy_agility_sdk target)
    set(sdkBin "${ORIGO_AGILITY_NATIVE}/bin/${ORIGO_AGILITY_ARCH}")
    target_include_directories(${target} SYSTEM BEFORE PRIVATE "${ORIGO_AGILITY_NATIVE}/include")
    target_compile_definitions(${target} PRIVATE ORIGO_AGILITY_PACKAGE_VERSION="${ORIGO_AGILITY_PACKAGE_VERSION}")
    target_sources(${target} PRIVATE "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../tools/d3d12/AgilityExports.cpp")
    add_custom_command(TARGET ${target} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:${target}>/D3D12"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${sdkBin}/D3D12Core.dll" "$<TARGET_FILE_DIR:${target}>/D3D12"
        VERBATIM)
endfunction()
