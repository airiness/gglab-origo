add_library(origo_profiling_api INTERFACE)
add_library(origo::profiling_api ALIAS origo_profiling_api)
target_compile_features(origo_profiling_api INTERFACE cxx_std_20)
target_sources(origo_profiling_api PUBLIC
    FILE_SET HEADERS BASE_DIRS include FILES
        include/origo/profiling/Context.h
        include/origo/profiling/Definition.h
)
origo_source_tree(origo_profiling_api .)

set(recorderSources Dictionary.cpp History.cpp MeasurementSummary.cpp MeasurementWindow.cpp Recorder.cpp Session.cpp)
set(recorderHeaders include/origo/profiling/History.h include/origo/profiling/MeasurementWindow.h
    include/origo/profiling/MeasurementSummary.h
    include/origo/profiling/Dictionary.h include/origo/profiling/Recorder.h
    include/origo/profiling/Session.h)
if(ORIGO_BUILD_PROFILING)
    add_library(origo_profiling STATIC ${recorderSources})
    add_library(origo::profiling ALIAS origo_profiling)
    target_sources(origo_profiling PUBLIC FILE_SET HEADERS BASE_DIRS include FILES ${recorderHeaders})
    target_link_libraries(origo_profiling PUBLIC origo::profiling_api PRIVATE origo::core)
    origo_set_msvc_options(origo_profiling)
    origo_source_tree(origo_profiling .)
else()
    origo_exclude_sources(${recorderSources} ${recorderHeaders})
endif()

if(PROJECT_IS_TOP_LEVEL)
    foreach(target IN ITEMS origo_profiling_api origo_profiling)
        if(TARGET ${target})
            set_property(TARGET ${target} PROPERTY FOLDER "Engine/Profiling")
        endif()
    endforeach()
endif()

set(support tests/AllocationProbe.cpp tests/AllocationProbe.h tests/Definitions.h)
if(PROJECT_IS_TOP_LEVEL AND BUILD_TESTING)
    function(origo_profiling_test target library label)
        add_executable(${target} ${ARGN})
        target_link_libraries(${target} PRIVATE ${library})
        origo_set_msvc_options(${target})
        set_property(TARGET ${target} PROPERTY FOLDER "Tests/Profiling")
        origo_source_tree(${target} tests)
        add_test(NAME ${target} COMMAND ${target})
        set_tests_properties(${target} PROPERTIES LABELS ${label})
    endfunction()

    origo_profiling_test(origo-profiling-api origo::profiling_api core tests/ApiTests.cpp)
    origo_profiling_test(origo-profiling-disabled origo::profiling_api core tests/ApiTests.cpp)
    target_compile_definitions(origo-profiling-disabled PRIVATE ORIGO_DISABLE_PROFILING)
else()
    origo_exclude_sources(tests/ApiTests.cpp)
endif()

if(PROJECT_IS_TOP_LEVEL AND BUILD_TESTING AND ORIGO_BUILD_PROFILING)
    origo_profiling_test(origo-profiling-history origo::profiling core tests/HistoryTests.cpp tests/AllocationProbe.cpp tests/AllocationProbe.h)
    origo_profiling_test(origo-profiling-tests origo::profiling core tests/RecorderTests.cpp ${support})
    origo_profiling_test(origo-profiling-benchmark origo::profiling extended tests/Benchmark.cpp ${support})
    foreach(target IN ITEMS origo-profiling-tests origo-profiling-benchmark origo-profiling-history)
        target_link_libraries(${target} PRIVATE origo::core)
    endforeach()
else()
    origo_exclude_sources(tests/HistoryTests.cpp tests/RecorderTests.cpp tests/Benchmark.cpp ${support})
endif()
