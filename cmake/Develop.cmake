# Initialize Develop from the toolchain's optimized build with debug symbols.
set(CMAKE_CXX_FLAGS_DEVELOP_INIT "${CMAKE_CXX_FLAGS_RELWITHDEBINFO_INIT}")
foreach(kind IN ITEMS EXE SHARED MODULE STATIC)
    set(CMAKE_${kind}_LINKER_FLAGS_DEVELOP_INIT "${CMAKE_${kind}_LINKER_FLAGS_RELWITHDEBINFO_INIT}")
endforeach()
