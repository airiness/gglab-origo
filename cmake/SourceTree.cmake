# Visual Studio filters that mirror source folders, and a configure check for C++ files that
# belong to no target.

# Mirrors the folders under ROOT as filters for the files of TARGET, and registers ROOT for
# origo_check_source_trees(). Call it after the last target_sources() of the target.
function(origo_source_tree target root)
    if(origoWindowProvider)
        # Local imports are visible only while configuring their directory.
        origo_watch_surface_inputs("${CMAKE_CURRENT_SOURCE_DIR}")
    endif()
    cmake_path(ABSOLUTE_PATH root BASE_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" NORMALIZE
               OUTPUT_VARIABLE rootPath)
    get_target_property(targetDir ${target} SOURCE_DIR)
    get_target_property(sources ${target} SOURCES)
    if(NOT sources)
        set(sources)
    endif()
    get_target_property(headerSets ${target} HEADER_SETS)
    get_target_property(interfaceHeaderSets ${target} INTERFACE_HEADER_SETS)
    foreach(setName IN LISTS headerSets interfaceHeaderSets)
        if(NOT setName)
            continue()
        endif()
        # The default set is named HEADERS and is stored in HEADER_SET.
        if(setName STREQUAL "HEADERS")
            get_target_property(headers ${target} HEADER_SET)
        else()
            get_target_property(headers ${target} HEADER_SET_${setName})
        endif()
        if(headers)
            list(APPEND sources ${headers})
        endif()
    endforeach()

    set(files)
    foreach(source IN LISTS sources)
        # Generator expressions are resolved only at generation time; list such files plainly.
        if(source MATCHES [[\$<]])
            continue()
        endif()
        cmake_path(ABSOLUTE_PATH source BASE_DIRECTORY "${targetDir}" NORMALIZE
                   OUTPUT_VARIABLE file)
        cmake_path(IS_PREFIX rootPath "${file}" NORMALIZE underRoot)
        if(underRoot)
            list(APPEND files "${file}")
        endif()
    endforeach()
    if(NOT files)
        message(FATAL_ERROR "${target} has no files under ${root}")
    endif()
    list(REMOVE_DUPLICATES files)
    # Link dependencies can contribute debugger visualizers through interface sources.
    source_group("Natvis" REGULAR_EXPRESSION [[\.natvis$]])
    source_group(TREE "${rootPath}" FILES ${files})
    set_property(GLOBAL APPEND PROPERTY ORIGO_SOURCE_TREE_ROOTS "${rootPath}")
    set_property(GLOBAL APPEND PROPERTY ORIGO_SOURCE_TREE_FILES ${files})
endfunction()

# Call from the directory that declares the target.
function(origo_verify_interface_headers target)
    if(PROJECT_IS_TOP_LEVEL AND BUILD_TESTING)
        set_property(TARGET ${target} PROPERTY VERIFY_INTERFACE_HEADER_SETS ON)
        # CMake creates the checks locally and their aggregates at the root during
        # generation. Set the folder default after ordinary targets have been declared.
        foreach(directory IN ITEMS "${CMAKE_CURRENT_SOURCE_DIR}" "${PROJECT_SOURCE_DIR}")
            cmake_language(DEFER DIRECTORY "${directory}" CALL
                set CMAKE_FOLDER "Build Infrastructure/Header Verification")
        endforeach()
    endif()
endfunction()

# Records the explicit source lists of targets disabled by the current configuration.
function(origo_exclude_sources)
    foreach(source IN LISTS ARGN)
        cmake_path(ABSOLUTE_PATH source NORMALIZE OUTPUT_VARIABLE path)
        set_property(GLOBAL APPEND PROPERTY ORIGO_SOURCE_TREE_EXCLUSIONS "${path}")
    endforeach()
endfunction()

# Fails configure when a C++ file under a registered root belongs to no registered target. The
# glob only finds candidates; target source lists stay explicit. CONFIGURE_DEPENDS repeats the
# glob on every build, so a new unlisted file is reported on the next build. Add an extension here
# when a new kind of compiled source appears.
function(origo_check_source_trees)
    get_property(roots GLOBAL PROPERTY ORIGO_SOURCE_TREE_ROOTS)
    get_property(listed GLOBAL PROPERTY ORIGO_SOURCE_TREE_FILES)
    get_property(exclusions GLOBAL PROPERTY ORIGO_SOURCE_TREE_EXCLUSIONS)
    set(patterns)
    foreach(root IN LISTS roots)
        foreach(extension IN ITEMS h hpp inl cpp)
            cmake_path(APPEND root "*.${extension}" OUTPUT_VARIABLE pattern)
            list(APPEND patterns "${pattern}")
        endforeach()
    endforeach()
    file(GLOB_RECURSE found LIST_DIRECTORIES false CONFIGURE_DEPENDS ${patterns})
    list(REMOVE_DUPLICATES found)
    set(unlisted)
    foreach(file IN LISTS found)
        if(NOT file IN_LIST listed AND NOT file IN_LIST exclusions)
            cmake_path(RELATIVE_PATH file BASE_DIRECTORY "${PROJECT_SOURCE_DIR}"
                       OUTPUT_VARIABLE relative)
            string(APPEND unlisted "\n  ${relative}")
        endif()
    endforeach()
    if(unlisted)
        message(FATAL_ERROR "These C++ files belong to no target. List each one in its target in "
                            "CMakeLists.txt:${unlisted}")
    endif()
endfunction()
