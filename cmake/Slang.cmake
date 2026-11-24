include(FetchContent)

set(ORIGO_SLANG_VERSION "2026.22.1")
set(origoSlangArchive "slang-${ORIGO_SLANG_VERSION}-windows-x86_64.zip")
set(origoSlangUrl
    "https://github.com/shader-slang/slang/releases/download/v${ORIGO_SLANG_VERSION}/${origoSlangArchive}")
if(ORIGO_SHADER_PACKAGE_CACHE AND EXISTS "${ORIGO_SHADER_PACKAGE_CACHE}/${origoSlangArchive}")
    set(origoSlangUrl "${ORIGO_SHADER_PACKAGE_CACHE}/${origoSlangArchive}")
endif()
FetchContent_Declare(origo_slang
    URL "${origoSlangUrl}"
    URL_HASH SHA256=e72344f7b0323cec8b039c534caaf4680e7ba629489fc796ea4c7f7adb7deb68
)
FetchContent_MakeAvailable(origo_slang)
unset(origoSlangArchive)
unset(origoSlangUrl)

add_library(origo_slang_compiler SHARED IMPORTED)
set_target_properties(origo_slang_compiler PROPERTIES
    IMPORTED_LOCATION "${origo_slang_SOURCE_DIR}/bin/slang-compiler.dll"
    IMPORTED_IMPLIB "${origo_slang_SOURCE_DIR}/lib/slang-compiler.lib"
    INTERFACE_INCLUDE_DIRECTORIES "${origo_slang_SOURCE_DIR}/include"
)
set(ORIGO_SLANG_SPIRV_OPTIMIZER "${origo_slang_SOURCE_DIR}/bin/slang-glslang.dll")
