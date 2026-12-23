set(submissionHeader include/origo/capture/Submission.h include/origo/capture/EvidenceIndex.h)
if(ORIGO_BUILD_CAPTURE)
    add_library(origo_capture STATIC Submission.cpp EvidenceIndex.cpp)
    add_library(origo::capture ALIAS origo_capture)
    target_compile_features(origo_capture PUBLIC cxx_std_20)
    target_sources(origo_capture PUBLIC FILE_SET HEADERS BASE_DIRS include FILES ${submissionHeader})
    origo_set_msvc_options(origo_capture)
    origo_source_tree(origo_capture .)
    origo_verify_interface_headers(origo_capture)
    set_property(TARGET origo_capture PROPERTY FOLDER "Engine/DevTools")
else()
    origo_exclude_sources(Submission.cpp EvidenceIndex.cpp ${submissionHeader})
endif()
if(TARGET origo_capture AND PROJECT_IS_TOP_LEVEL AND BUILD_TESTING AND NOT CMAKE_CROSSCOMPILING)
    add_executable(origo-submission-tests tests/SubmissionTests.cpp)
    target_link_libraries(origo-submission-tests PRIVATE origo::capture origo::core)
    origo_set_msvc_options(origo-submission-tests)
    origo_source_tree(origo-submission-tests .)
    set_property(TARGET origo-submission-tests PROPERTY FOLDER "Tests/DevTools")
    add_test(NAME origo-capture-submission COMMAND origo-submission-tests)
    set_tests_properties(origo-capture-submission PROPERTIES LABELS "core;capture" TIMEOUT 15)
    add_executable(origo-evidence-index-tests tests/EvidenceIndexTests.cpp)
    target_link_libraries(origo-evidence-index-tests PRIVATE origo::capture origo::core)
    origo_set_msvc_options(origo-evidence-index-tests)
    origo_source_tree(origo-evidence-index-tests .)
    set_property(TARGET origo-evidence-index-tests PROPERTY FOLDER "Tests/DevTools")
    add_test(NAME origo-capture-history COMMAND origo-evidence-index-tests)
    set_tests_properties(origo-capture-history PROPERTIES LABELS "core;capture" TIMEOUT 15)
else()
    origo_exclude_sources(tests/SubmissionTests.cpp tests/EvidenceIndexTests.cpp)
endif()

set(captureSources Package.cpp Clear.cpp Measurement.cpp Detailed.cpp Archive.h)
set(captureHeader include/origo/capture/Package.h)
if(WIN32)
    list(APPEND captureSources Win32Digest.cpp)
    origo_exclude_sources(OpenSslDigest.cpp)
else()
    list(APPEND captureSources OpenSslDigest.cpp)
    origo_exclude_sources(Win32Digest.cpp)
endif()
if(NOT ORIGO_BUILD_CAPTURE_IO)
    origo_exclude_sources(${captureSources} ${captureHeader} Main.cpp tests/PackageTests.cpp)
    return()
endif()

include("${PROJECT_SOURCE_DIR}/cmake/Json.cmake")
add_library(origo_capture_io STATIC ${captureSources})
add_library(origo::capture_io ALIAS origo_capture_io)
target_sources(origo_capture_io PUBLIC FILE_SET HEADERS BASE_DIRS include FILES ${captureHeader})
target_link_libraries(origo_capture_io PUBLIC origo::core PRIVATE nlohmann_json::nlohmann_json)
if(WIN32)
    target_link_libraries(origo_capture_io PRIVATE bcrypt)
else()
    find_package(OpenSSL REQUIRED COMPONENTS Crypto)
    target_link_libraries(origo_capture_io PRIVATE OpenSSL::Crypto)
endif()
origo_set_msvc_options(origo_capture_io)
origo_source_tree(origo_capture_io .)
origo_verify_interface_headers(origo_capture_io)
set_property(TARGET origo_capture_io PROPERTY FOLDER "Engine/DevTools")

add_executable(origo-capture Main.cpp)
target_link_libraries(origo-capture PRIVATE origo::capture_io)
origo_set_msvc_options(origo-capture)
origo_source_tree(origo-capture .)
set_property(TARGET origo-capture PROPERTY FOLDER "Tools")

if(PROJECT_IS_TOP_LEVEL AND NOT CMAKE_CROSSCOMPILING)
    find_package(Python3 3.8 REQUIRED COMPONENTS Interpreter)
    set(reader "${PROJECT_BINARY_DIR}/capture-reader.pyz")
    set(tools "${PROJECT_SOURCE_DIR}/tools")
    set(readerSources "${tools}/capture/build_reader.py" "${tools}/capture/verify_package.py"
        "${PROJECT_SOURCE_DIR}/apps/viewer/tests/run_measurement.py"
        "${PROJECT_SOURCE_DIR}/apps/viewer/tests/work_reference.py"
        "${PROJECT_SOURCE_DIR}/apps/viewer/tests/courtyard_reference.py"
        "${tools}/d3d12_diagnostics.py" "${tools}/rhi_diagnostics.py" "${tools}/vulkan_layers.py")
    add_custom_command(OUTPUT "${reader}"
        COMMAND "${Python3_EXECUTABLE}" -B -I -S "${tools}/capture/build_reader.py" "${reader}"
        DEPENDS ${readerSources} VERBATIM)
    add_custom_target(origo-capture-reader DEPENDS "${reader}" SOURCES ${readerSources})
    origo_source_tree(origo-capture-reader "${tools}/capture")
    set_property(TARGET origo-capture-reader PROPERTY FOLDER "Tools")
    add_dependencies(origo-capture origo-capture-reader)
endif()

if(PROJECT_IS_TOP_LEVEL AND BUILD_TESTING AND NOT CMAKE_CROSSCOMPILING)
    add_executable(origo-capture-tests tests/PackageTests.cpp tests/check_packages.py tests/check_clear.py
        tests/check_measurement.py tests/check_handoff.py tests/check_detailed.py tests/check_detailed_gpu.py
        tests/check_relocation.py)
    target_link_libraries(origo-capture-tests PRIVATE origo::capture_io)
    origo_set_msvc_options(origo-capture-tests)
    origo_source_tree(origo-capture-tests .)
    set_property(TARGET origo-capture-tests PROPERTY FOLDER "Tests/DevTools")
    add_dependencies(origo-capture-tests origo-capture)
    add_test(NAME origo-capture-packages
        COMMAND "${Python3_EXECUTABLE}" -B -I -S "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_packages.py"
            "$<TARGET_FILE:origo-capture>" "$<TARGET_FILE:origo-capture-tests>" "${reader}")
    set_tests_properties(origo-capture-packages PROPERTIES LABELS "core;capture" TIMEOUT 90)
    add_test(NAME origo-capture-measurement
        COMMAND "${Python3_EXECUTABLE}" -B -I -S "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_measurement.py"
            "$<TARGET_FILE:origo-capture>" "$<TARGET_FILE:origo-capture-tests>" "${reader}"
            "${PROJECT_SOURCE_DIR}/apps/viewer/tests/viewer-window-fifo-v3.json")
    set_tests_properties(origo-capture-measurement PROPERTIES LABELS "core;capture" TIMEOUT 90)
    add_test(NAME origo-capture-detailed
        COMMAND "${Python3_EXECUTABLE}" -B -I -S "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_detailed.py"
            "$<TARGET_FILE:origo-capture>" "$<TARGET_FILE:origo-capture-tests>" "${reader}")
    set_tests_properties(origo-capture-detailed PROPERTIES LABELS "core;capture" TIMEOUT 90)
    add_test(NAME origo-capture-relocation
        COMMAND "${Python3_EXECUTABLE}" -B -I -S "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_relocation.py"
            "$<TARGET_FILE:origo-capture>" "$<TARGET_FILE:origo-capture-tests>" "${reader}"
            "${PROJECT_SOURCE_DIR}/apps/viewer/tests/viewer-window-fifo-v3.json")
    set_tests_properties(origo-capture-relocation PROPERTIES LABELS "core;capture" TIMEOUT 90)
    if(TARGET origo-measurement-reports)
        add_test(NAME origo-capture-handoff
            COMMAND "${Python3_EXECUTABLE}" -B -I -S "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_handoff.py"
                "$<TARGET_FILE:origo-capture>" "${reader}" "$<TARGET_FILE:origo-measurement-reports>")
        set_tests_properties(origo-capture-handoff PROPERTIES LABELS "core;capture" TIMEOUT 120)
    endif()
    if(TARGET origo-rhi-readback-tests OR TARGET origo-viewer)
        foreach(api IN ITEMS vulkan d3d12)
            string(TOUPPER "${api}" backend)
            if(ORIGO_ENABLE_${backend})
                set(validation)
                if(api STREQUAL "d3d12" AND ORIGO_DEPLOY_D3D12_DEBUG_LAYER)
                    set(validation --strict-validation)
                endif()
                if(TARGET origo-rhi-readback-tests)
                    add_test(NAME origo-capture-clear-${api}
                        COMMAND "${Python3_EXECUTABLE}" -B -I -S "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_clear.py"
                            --tool "$<TARGET_FILE:origo-capture>" --reader "${reader}"
                            --exe "$<TARGET_FILE:origo-rhi-readback-tests>" --backend ${api} ${validation})
                    set_tests_properties(origo-capture-clear-${api} PROPERTIES
                        LABELS "extended;capture;gpu" TIMEOUT 90 SKIP_RETURN_CODE 77)
                endif()
                if(TARGET origo-viewer)
                    add_test(NAME origo-capture-detailed-${api}
                        COMMAND "${Python3_EXECUTABLE}" -B -I -S "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_detailed_gpu.py"
                            --tool "$<TARGET_FILE:origo-capture>" --reader "${reader}"
                            --viewer "$<TARGET_FILE:origo-viewer>" --backend ${api} --ctest ${validation})
                    set_tests_properties(origo-capture-detailed-${api} PROPERTIES
                        LABELS "extended;capture;gpu;viewer" TIMEOUT 180 SKIP_RETURN_CODE 77)
                endif()
            endif()
        endforeach()
    endif()
else()
    origo_exclude_sources(tests/PackageTests.cpp)
endif()
