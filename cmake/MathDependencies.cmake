include(FetchContent)

set(ORIGO_MATH_PACKAGE_CACHE "" CACHE PATH "Directory containing the locked GLM archive")
set(origoGlmVersion "1.0.3")
set(origoGlmArchive "glm-${origoGlmVersion}.tar.gz")
set(origoGlmUrl "https://codeload.github.com/g-truc/glm/tar.gz/refs/tags/${origoGlmVersion}")
if(ORIGO_MATH_PACKAGE_CACHE AND EXISTS "${ORIGO_MATH_PACKAGE_CACHE}/${origoGlmArchive}")
    set(origoGlmUrl "${ORIGO_MATH_PACKAGE_CACHE}/${origoGlmArchive}")
endif()

# Consume GLM headers without configuring its upstream build.
FetchContent_Declare(origo_glm
    URL "${origoGlmUrl}"
    DOWNLOAD_NAME "${origoGlmArchive}"
    URL_HASH SHA256=6775e47231a446fd086d660ecc18bcd076531cfedd912fbd66e576b118607001
    SOURCE_SUBDIR origo-unused
)
FetchContent_MakeAvailable(origo_glm)
