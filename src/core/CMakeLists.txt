add_library(origo_core INTERFACE)
add_library(origo::core ALIAS origo_core)
target_compile_features(origo_core INTERFACE cxx_std_20)
target_sources(origo_core PUBLIC
    FILE_SET HEADERS
    BASE_DIRS include
    FILES
        include/origo/core/BinaryFile.h
        include/origo/core/Bytes.h
        include/origo/core/CheckedArithmetic.h
        include/origo/core/DevAssert.h
        include/origo/core/EnumFlags.h
        include/origo/core/Fnv1a.h
        include/origo/core/Platform.h
        include/origo/core/Require.h
)
target_compile_definitions(origo_core INTERFACE "ORIGO_DEVELOPMENT_BUILD=$<CONFIG:Debug,Develop>")
origo_source_tree(origo_core .)
