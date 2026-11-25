include(FetchContent)

set(ORIGO_DXC_VERSION "1.9.2609.5")
set(origoDxcArchive "microsoft.direct3d.dxc.${ORIGO_DXC_VERSION}.nupkg")
set(origoDxcUrl
    "https://api.nuget.org/v3-flatcontainer/microsoft.direct3d.dxc/${ORIGO_DXC_VERSION}/${origoDxcArchive}")
set(origoNugetCache "$ENV{NUGET_PACKAGES}")
if(NOT origoNugetCache)
    set(origoNugetCache "$ENV{USERPROFILE}/.nuget/packages")
endif()
set(origoCachedDxc
    "${origoNugetCache}/microsoft.direct3d.dxc/${ORIGO_DXC_VERSION}/${origoDxcArchive}")
if(ORIGO_SHADER_PACKAGE_CACHE AND EXISTS "${ORIGO_SHADER_PACKAGE_CACHE}/${origoDxcArchive}")
    set(origoCachedDxc "${ORIGO_SHADER_PACKAGE_CACHE}/${origoDxcArchive}")
elseif(NOT IS_ABSOLUTE "${origoCachedDxc}" OR NOT EXISTS "${origoCachedDxc}")
    set(origoCachedDxc "")
endif()
if(origoCachedDxc)
    # CMake identifies local ZIP archives by their filename extension.
    set(origoDxcUrl "${CMAKE_CURRENT_BINARY_DIR}/CMakeFiles/${origoDxcArchive}.zip")
    configure_file("${origoCachedDxc}" "${origoDxcUrl}" COPYONLY)
endif()
FetchContent_Declare(origo_dxc
    URL "${origoDxcUrl}"
    DOWNLOAD_NAME "${origoDxcArchive}.zip"
    URL_HASH SHA256=73cfa082245918c2cc1ec6740250eb7377e83a757b3b3a3e16e0d71535bfbfc3
)
FetchContent_MakeAvailable(origo_dxc)
unset(origoDxcArchive)
unset(origoDxcUrl)
unset(origoNugetCache)
unset(origoCachedDxc)

set(ORIGO_DXC_BIN "${origo_dxc_SOURCE_DIR}/build/native/bin/x64")
