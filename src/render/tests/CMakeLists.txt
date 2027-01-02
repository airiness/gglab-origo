add_compile_definitions(ORIGO_EXPECT_SCENE_COUNTS=$<BOOL:${ORIGO_ENABLE_PROFILING}>)

add_executable(render-consumer consumer/Main.cpp)
target_link_libraries(render-consumer PRIVATE origo::render)
origo_set_msvc_options(render-consumer)
set_property(TARGET render-consumer PROPERTY FOLDER "Tests/Render")
origo_source_tree(render-consumer .)
add_test(NAME use-render-scene COMMAND render-consumer)
set_tests_properties(use-render-scene PROPERTIES LABELS core)

add_executable(render-scene-editing
    consumer/GeometryResidencyTests.cpp
    consumer/GeometryFixture.h
    consumer/GeometryStorageTests.cpp
    consumer/SceneEditing.cpp
    consumer/SceneGeometryTests.cpp
    consumer/ScenePublicationTests.cpp
    consumer/SceneStorageTests.cpp
    consumer/SceneTestSupport.h
)
target_include_directories(render-scene-editing PRIVATE ..)
target_link_libraries(render-scene-editing PRIVATE origo::render origo::shader)
origo_set_msvc_options(render-scene-editing)
set_property(TARGET render-scene-editing PROPERTY FOLDER "Tests/Render")
origo_source_tree(render-scene-editing .)
add_test(NAME edit-shared-render-scene COMMAND render-scene-editing shared)
add_test(NAME own-render-scene-geometry COMMAND render-scene-editing geometry)
add_test(NAME roll-back-render-scene-edit COMMAND render-scene-editing rollback)
add_test(NAME freeze-render-scene-edits COMMAND render-scene-editing freeze)
add_test(NAME retire-render-scene-ranges COMMAND render-scene-editing ranges)
add_test(NAME recycle-render-scene-slots COMMAND render-scene-editing slots)
add_test(NAME plan-render-scene-storage COMMAND render-scene-editing storage)
add_test(NAME pack-render-scene-geometry COMMAND render-scene-editing packing)
add_test(NAME retire-render-scene-geometry COMMAND render-scene-editing residency)
add_test(NAME resolve-render-scene-geometry COMMAND render-scene-editing addressing)
set_tests_properties(edit-shared-render-scene own-render-scene-geometry roll-back-render-scene-edit
    freeze-render-scene-edits retire-render-scene-ranges recycle-render-scene-slots
    plan-render-scene-storage pack-render-scene-geometry retire-render-scene-geometry
    resolve-render-scene-geometry PROPERTIES LABELS core)

get_target_property(sceneShaderHeaders origo_render ORIGO_SHADER_GENERATED_DIRECTORY)
if(sceneShaderHeaders)
    get_target_property(sceneShaderDeploy origo_render ORIGO_SHADER_DEPLOY_DIRECTORY)
    get_target_property(sceneShaderProfiles origo_shader ORIGO_SHADER_PROFILES)
    add_executable(render-scene-shaders SceneShaderTests.cpp shaders/TableReadbackLayout.h
        shaders/GeometryProbeLayout.h shaders/FixedWorkLayout.h shaders/MeshProbeLayout.h)
    find_package(Python3 3.8 REQUIRED COMPONENTS Interpreter)
    target_sources(render-scene-shaders PRIVATE support/check_work_access.py)
    add_test(NAME verify-render-scene-work-access COMMAND "${Python3_EXECUTABLE}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/support/check_work_access.py")
    set_tests_properties(verify-render-scene-work-access PROPERTIES LABELS core)
    origo_add_shaders(render-scene-shaders MANIFEST shaders/programs.json)
    get_target_property(sceneTestShaderDeploy render-scene-shaders ORIGO_SHADER_DEPLOY_DIRECTORY)
    get_target_property(sceneTestShaderHeaders render-scene-shaders ORIGO_SHADER_GENERATED_DIRECTORY)
    target_include_directories(render-scene-shaders PRIVATE .. "${sceneShaderHeaders}"
        "${CMAKE_CURRENT_SOURCE_DIR}/../shaders")
    target_link_libraries(render-scene-shaders PRIVATE origo::render origo::shader)
    add_dependencies(render-scene-shaders origo_render-deploy)
    origo_set_msvc_options(render-scene-shaders)
    set_property(TARGET render-scene-shaders PROPERTY FOLDER "Tests/Render")
    origo_source_tree(render-scene-shaders .)
    foreach(profile IN LISTS sceneShaderProfiles)
        add_test(NAME reflect-render-scene-${profile} COMMAND render-scene-shaders
            "${sceneShaderDeploy}/SceneShaders" "${profile}" "${sceneTestShaderDeploy}/SceneTestShaders")
        set_tests_properties(reflect-render-scene-${profile} PROPERTIES LABELS core)
    endforeach()
else()
    origo_exclude_sources(support/check_work_access.py SceneShaderTests.cpp shaders/programs.json shaders/ReadSceneTableWords.slang
        shaders/TableReadbackLayout.h shaders/GeometryProbeLayout.h shaders/ProbeGeometry.slang
        shaders/FixedWorkLayout.h shaders/BuildFixedWork.slang shaders/ClearFixedWork.slang
        shaders/ClearCompactWork.slang shaders/AppendWork.slang
        shaders/ClearWorkChecks.slang shaders/ConsumeWork.slang
        shaders/MeshProbeLayout.h shaders/ProbeMeshArguments.slang shaders/ProbeMeshBytes.slang
        shaders/ProbeLinearColor.slang shaders/MeshGroupMarkers.slang)
endif()

if(TARGET origo_render_session)
    add_executable(render-mesh-work MeshWorkTests.cpp)
    add_executable(render-scene-visibility SceneVisibilityTests.cpp
        support/check_visibility.py support/visibility_identity.py)
    foreach(target IN ITEMS render-mesh-work render-scene-visibility)
        target_include_directories(${target} PRIVATE .. ../shaders "${sceneShaderHeaders}")
        target_link_libraries(${target} PRIVATE origo::render_session origo::shader)
        origo_set_msvc_options(${target})
        set_property(TARGET ${target} PROPERTY FOLDER "Tests/Render")
        origo_source_tree(${target} .)
        add_test(NAME check-${target} COMMAND ${target})
        set_tests_properties(check-${target} PROPERTIES LABELS core)
    endforeach()
    add_test(NAME verify-render-scene-visibility COMMAND "${Python3_EXECUTABLE}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/support/check_visibility.py")
    set_tests_properties(verify-render-scene-visibility PROPERTIES LABELS core)
    add_library(origo_render_work_test_support STATIC FixedWorkFixture.cpp FrustumReference.cpp
        CompactWorkReference.cpp WorkReservations.cpp WorkEvidence.cpp WorkEvidence.h
        WorkPrograms.cpp WorkPrograms.h SceneShaderFixture.h
        ConsumptionReference.cpp ConsumptionReference.h ConsumptionInspection.cpp ConsumptionInspection.h
        BufferDependency.cpp BufferDependency.h WorkGraphChecks.cpp WorkGraphChecks.h
        WorkBarrierTests.cpp WorkBarrierTests.h support/invalid_work.py)
    target_sources(origo_render_work_test_support PUBLIC FILE_SET HEADERS BASE_DIRS support/include
        FILES support/include/origo/render/test/WorkBudget.h
              support/include/origo/render/test/FixedWorkFixture.h
              support/include/origo/render/test/FrustumReference.h)
    target_include_directories(origo_render_work_test_support PRIVATE .. "${sceneTestShaderHeaders}" shaders)
    target_link_libraries(origo_render_work_test_support PUBLIC origo::render_session PRIVATE origo::shader)
    add_dependencies(origo_render_work_test_support render-scene-shaders-deploy)
    origo_set_msvc_options(origo_render_work_test_support)
    set_property(TARGET origo_render_work_test_support PROPERTY FOLDER "Tests/Render")
    origo_source_tree(origo_render_work_test_support .)
else()
    origo_exclude_sources(MeshWorkTests.cpp SceneVisibilityTests.cpp support/check_visibility.py
        support/visibility_identity.py
        FixedWorkFixture.cpp FrustumReference.cpp CompactWorkReference.cpp WorkReservations.cpp
        WorkEvidence.cpp WorkEvidence.h
        WorkPrograms.cpp WorkPrograms.h SceneShaderFixture.h BufferDependency.cpp BufferDependency.h
        WorkGraphChecks.cpp WorkGraphChecks.h WorkBarrierTests.cpp WorkBarrierTests.h support/invalid_work.py
        ConsumptionReference.cpp ConsumptionReference.h ConsumptionInspection.cpp ConsumptionInspection.h
        support/include/origo/render/test/FrustumReference.h
        support/include/origo/render/test/WorkBudget.h
        support/include/origo/render/test/FixedWorkFixture.h)
endif()

if(WIN32 AND sceneShaderHeaders AND TARGET origo_rhi AND TARGET origo_rendergraph)
    add_executable(render-scene-gpu SceneGpuTests.cpp GeometryProbe.cpp GeometryProbe.h
        FrustumTests.cpp FrustumTests.h CompactWorkTests.cpp CompactWorkTests.h
        DetailedWorkTests.cpp DetailedWorkTests.h
        consumer/GeometryFixture.h shaders/GeometryProbeLayout.h shaders/TableReadbackLayout.h)
    target_include_directories(render-scene-gpu PRIVATE .. "${sceneTestShaderHeaders}" shaders)
    target_link_libraries(render-scene-gpu PRIVATE
        origo_render_work_test_support origo::rendergraph origo::shader origo_rhi_result_test_support)
    add_dependencies(render-scene-gpu origo_render-deploy render-scene-shaders-deploy)
    origo_set_msvc_options(render-scene-gpu)
    set_property(TARGET render-scene-gpu PROPERTY FOLDER "Tests/Render")
    if(ORIGO_ENABLE_D3D12)
        origo_deploy_agility_sdk(render-scene-gpu)
    endif()
    origo_source_tree(render-scene-gpu .)

    if(TARGET origo_rhi_test_support AND "spirv_1_6" IN_LIST sceneShaderProfiles)
        target_link_libraries(render-scene-gpu PRIVATE origo_rhi_test_support)
        target_compile_definitions(render-scene-gpu PRIVATE ORIGO_SCENE_FAKE_TESTS=1)
        add_test(NAME settle-render-scene-work COMMAND render-scene-gpu fake
            "${sceneShaderDeploy}/SceneShaders" "${sceneTestShaderDeploy}/SceneTestShaders")
        set_tests_properties(settle-render-scene-work PROPERTIES LABELS core)
    endif()

    origo_get_shader_backends(sceneShaderBackends "${sceneShaderProfiles}")
    get_target_property(shaderc origo_render ORIGO_SHADERC_COMMAND)
    foreach(backend IN LISTS sceneShaderBackends)
        add_test(NAME reject-render-scene-consumer-${backend} COMMAND "${Python3_EXECUTABLE}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/support/invalid_work.py" "${shaderc}" "$<CONFIG>"
            "$<SHELL_PATH:$<TARGET_FILE:render-scene-gpu>>" "${backend}"
            "${sceneShaderDeploy}/SceneShaders")
        set_tests_properties(reject-render-scene-consumer-${backend} PROPERTIES LABELS extended TIMEOUT 240)
    endforeach()
    if("vulkan" IN_LIST sceneShaderBackends)
        add_test(NAME publish-render-scene-vulkan COMMAND render-scene-gpu vulkan
            "${sceneShaderDeploy}/SceneShaders" "${sceneTestShaderDeploy}/SceneTestShaders")
        set_tests_properties(publish-render-scene-vulkan PROPERTIES LABELS extended TIMEOUT 45)
        set_tests_properties(publish-render-scene-vulkan reject-render-scene-consumer-vulkan PROPERTIES
            ENVIRONMENT "VK_LOADER_LAYERS_ENABLE=VK_LAYER_KHRONOS_validation;VK_KHRONOS_VALIDATION_VALIDATE_SYNC=true;VK_KHRONOS_VALIDATION_REPORT_FLAGS=info,warn,perf,error;VK_KHRONOS_VALIDATION_DEBUG_ACTION=VK_DBG_LAYER_ACTION_LOG_MSG"
            FAIL_REGULAR_EXPRESSION "VUID-|SYNC-HAZARD|Validation (Error|Warning)")
    endif()
    if("d3d12" IN_LIST sceneShaderBackends)
        # Preserve native separators in argv[0] through CTest for NVIDIA D3D12 device creation.
        add_test(NAME publish-render-scene-d3d12 COMMAND "${CMAKE_COMMAND}" -E env
            "$<SHELL_PATH:$<TARGET_FILE:render-scene-gpu>>" d3d12
            "${sceneShaderDeploy}/SceneShaders" "${sceneTestShaderDeploy}/SceneTestShaders")
        set_tests_properties(publish-render-scene-d3d12 PROPERTIES LABELS extended TIMEOUT 45)
        if(ORIGO_DEPLOY_D3D12_DEBUG_LAYER)
            set_tests_properties(publish-render-scene-d3d12 reject-render-scene-consumer-d3d12 PROPERTIES
                ENVIRONMENT "ORIGO_D3D12_DEBUG_LAYER=1"
                FAIL_REGULAR_EXPRESSION "ORIGO_D3D12_VALIDATION .* failed:")
        endif()
    endif()
else()
    origo_exclude_sources(SceneGpuTests.cpp GeometryProbe.cpp GeometryProbe.h
        FrustumTests.cpp FrustumTests.h CompactWorkTests.cpp CompactWorkTests.h
        DetailedWorkTests.cpp DetailedWorkTests.h)
endif()

if(TARGET origo_render_session AND TARGET origo_rhi_test_support)
    add_library(origo_render_cancellation_test_support OBJECT SceneCancellation.cpp)
    target_sources(origo_render_cancellation_test_support PUBLIC FILE_SET HEADERS BASE_DIRS support/include
        FILES support/include/origo/render/test/SceneCancellation.h)
    target_include_directories(origo_render_cancellation_test_support PRIVATE ..)
    target_link_libraries(origo_render_cancellation_test_support PUBLIC origo::render_session PRIVATE origo::shader)
    origo_set_msvc_options(origo_render_cancellation_test_support)
    set_property(TARGET origo_render_cancellation_test_support PROPERTY FOLDER "Tests/Render")
    origo_source_tree(origo_render_cancellation_test_support .)

    add_executable(render-scene-session SceneSessionTests.cpp SceneObservationTests.cpp
        SceneObservationTests.h DetailedBudgetTests.cpp DetailedBudgetTests.h
        GeometryVisibilityTests.cpp GeometryVisibilityTests.h
        DetailedObservationTests.cpp DetailedObservationTests.h
        WorkSettlementTests.cpp WorkSettlementTests.h WorkReadbackScript.h
        WorkDispatchChecks.cpp WorkDispatchChecks.h
        WorkReadbackIds.h consumer/GeometryFixture.h)
    target_include_directories(render-scene-session PRIVATE ..)
    target_link_libraries(render-scene-session PRIVATE origo_render_work_test_support origo::shader
        origo_rhi_test_support origo_render_cancellation_test_support)
    add_dependencies(render-scene-session origo_render-deploy)
    origo_set_msvc_options(render-scene-session)
    set_property(TARGET render-scene-session PROPERTY FOLDER "Tests/Render")
    origo_source_tree(render-scene-session .)
    if(WIN32)
        if(ORIGO_ENABLE_D3D12)
            origo_deploy_agility_sdk(render-scene-session)
        endif()
        foreach(backend IN LISTS sceneShaderBackends)
            set(visibilityTest "check-render-scene-geometry-visibility-${backend}")
            add_test(NAME ${visibilityTest} COMMAND "${CMAKE_COMMAND}" -E env
                "$<SHELL_PATH:$<TARGET_FILE:render-scene-session>>" "geometry-${backend}"
                "${sceneShaderDeploy}/SceneShaders")
            set(badVisibilityTest "reject-render-scene-geometry-visibility-${backend}")
            add_test(NAME ${badVisibilityTest} COMMAND "${Python3_EXECUTABLE}" -B
                "${CMAKE_CURRENT_SOURCE_DIR}/support/invalid_work.py" --visibility "${shaderc}" "$<CONFIG>"
                "$<SHELL_PATH:$<TARGET_FILE:render-scene-session>>" "${backend}"
                "${sceneShaderDeploy}/SceneShaders")
            set_tests_properties(${visibilityTest} PROPERTIES LABELS "extended;gpu" TIMEOUT 45)
            set_tests_properties(${badVisibilityTest} PROPERTIES LABELS "extended;gpu" TIMEOUT 180)
            foreach(property IN ITEMS ENVIRONMENT FAIL_REGULAR_EXPRESSION)
                get_test_property(publish-render-scene-${backend} ${property} validation)
                if(validation)
                    set_tests_properties(${visibilityTest} ${badVisibilityTest} PROPERTIES ${property} "${validation}")
                endif()
            endforeach()
        endforeach()
    endif()
else()
    origo_exclude_sources(SceneSessionTests.cpp SceneObservationTests.cpp SceneObservationTests.h
        DetailedBudgetTests.cpp DetailedBudgetTests.h
        GeometryVisibilityTests.cpp GeometryVisibilityTests.h
        DetailedObservationTests.cpp DetailedObservationTests.h
        WorkSettlementTests.cpp WorkSettlementTests.h WorkReadbackScript.h
        SceneCancellation.cpp support/include/origo/render/test/SceneCancellation.h
        WorkDispatchChecks.cpp WorkDispatchChecks.h
        WorkReadbackIds.h)
endif()

# Only the scripted adapter requires Vulkan shader containers.
if(TARGET render-scene-session AND "spirv_1_6" IN_LIST sceneShaderProfiles)
    add_executable(render-mesh-consumption MeshEvidence.h MeshBindings.cpp MeshConsumptionTests.cpp
        MeshQualification.cpp MeshCapture.cpp MeshMarkers.cpp MeshMixedSections.cpp MeshPublicSession.cpp
        SceneShaderFixture.h consumer/GeometryFixture.h)
    target_sources(render-mesh-consumption PRIVATE support/mesh_evidence.py
        support/mesh_audit.py support/check_mesh_audit.py)
    get_target_property(sceneDigests origo::render ORIGO_SHADER_DIGEST_DIRECTORY)
    get_target_property(testDigests render-scene-shaders ORIGO_SHADER_DIGEST_DIRECTORY)
    set(meshInputs "${CMAKE_CURRENT_BINARY_DIR}/$<CONFIG>/mesh-inputs.txt")
    # Independently anchor the input manifest to this build, configuration and executable.
    get_property(multiConfig GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
    file(GENERATE OUTPUT "${meshInputs}.origin" CONTENT
"${meshInputs}
$<TARGET_FILE:render-mesh-consumption>
${CMAKE_CURRENT_BINARY_DIR}
$<CONFIG>
$<BOOL:${multiConfig}>
")
    file(GENERATE OUTPUT "${meshInputs}" CONTENT
"$<TARGET_FILE:render-mesh-consumption>
${sceneShaderHeaders}/SceneShaders
${sceneShaderDeploy}/SceneShaders
${sceneDigests}/SceneShaders
${sceneTestShaderHeaders}/SceneTestShaders
${sceneTestShaderDeploy}/SceneTestShaders
${testDigests}/SceneTestShaders
")
    add_test(NAME verify-render-mesh-evidence COMMAND "${Python3_EXECUTABLE}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/support/mesh_evidence.py" check "${meshInputs}")
    add_test(NAME verify-render-mesh-audit COMMAND "${Python3_EXECUTABLE}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/support/check_mesh_audit.py")
    add_test(NAME verify-render-mesh-markers COMMAND "${Python3_EXECUTABLE}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/support/check_mesh_audit.py" --record "${meshInputs}")
    set_tests_properties(verify-render-mesh-evidence verify-render-mesh-audit
        verify-render-mesh-markers PROPERTIES LABELS core)
    target_include_directories(render-mesh-consumption PRIVATE .. ../shaders shaders
        "${sceneShaderHeaders}" "${sceneTestShaderHeaders}")
    target_link_libraries(render-mesh-consumption PRIVATE
        origo_render_work_test_support origo::shader origo_rhi_test_support)
    add_dependencies(render-mesh-consumption origo_render-deploy render-scene-shaders-deploy)
    if(ORIGO_ENABLE_D3D12)
        origo_deploy_agility_sdk(render-mesh-consumption)
    endif()
    origo_set_msvc_options(render-mesh-consumption)
    set_property(TARGET render-mesh-consumption PROPERTY FOLDER "Tests/Render")
    origo_source_tree(render-mesh-consumption .)
    add_test(NAME check-render-mesh-consumption COMMAND render-mesh-consumption scripted
        "${sceneShaderDeploy}/SceneShaders" "${sceneTestShaderDeploy}/SceneTestShaders")
    set_tests_properties(check-render-mesh-consumption PROPERTIES LABELS core)

    add_executable(render-mesh-graph MeshGraphTests.cpp SceneShaderFixture.h)
    target_include_directories(render-mesh-graph PRIVATE ..)
    target_link_libraries(render-mesh-graph PRIVATE origo::render_session origo::shader origo_rhi_test_support)
    add_dependencies(render-mesh-graph origo_render-deploy)
    origo_set_msvc_options(render-mesh-graph)
    set_property(TARGET render-mesh-graph PROPERTY FOLDER "Tests/Render")
    origo_source_tree(render-mesh-graph .)
    add_test(NAME check-render-mesh-graph COMMAND render-mesh-graph "${sceneShaderDeploy}/SceneShaders")
    set_tests_properties(check-render-mesh-graph PROPERTIES LABELS core)
    foreach(case IN ITEMS poll close timeout fault)
        add_test(NAME settle-render-scene-session-${case} COMMAND render-scene-session ${case}
            "${sceneShaderDeploy}/SceneShaders")
        set_tests_properties(settle-render-scene-session-${case} PROPERTIES LABELS core)
    endforeach()
    add_test(NAME diagnose-render-scene-submission COMMAND render-scene-session diagnostics
        "${sceneShaderDeploy}/SceneShaders")
    add_test(NAME classify-render-scene-session-publish-failure
        COMMAND render-scene-session publish-failure "${sceneShaderDeploy}/SceneShaders")
    add_test(NAME settle-render-scene-geometry-storage
        COMMAND render-scene-session geometry-storage "${sceneShaderDeploy}/SceneShaders")
    add_test(NAME settle-fixed-geometry-work COMMAND render-scene-session fixed-work
        "${sceneShaderDeploy}/SceneShaders" "${sceneTestShaderDeploy}/SceneTestShaders")
    add_test(NAME settle-render-scene-detailed-work COMMAND render-scene-session detailed-work
        "${sceneShaderDeploy}/SceneShaders")
    add_test(NAME settle-render-scene-view
        COMMAND render-scene-session view-settlement "${sceneShaderDeploy}/SceneShaders")
    add_test(NAME validate-render-scene-lighting
        COMMAND render-scene-session lighting-validation "${sceneShaderDeploy}/SceneShaders")
    add_test(NAME reject-unsettled-scene-session-destruction
        COMMAND "${CMAKE_COMMAND}" "-DsessionTest=$<TARGET_FILE:render-scene-session>"
            "-DshaderDirectory=${sceneShaderDeploy}/SceneShaders"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/CheckSceneSessionDestruction.cmake"
        CONFIGURATIONS Debug Develop)
    set_tests_properties(diagnose-render-scene-submission classify-render-scene-session-publish-failure
        settle-render-scene-geometry-storage settle-fixed-geometry-work settle-render-scene-detailed-work
        settle-render-scene-view validate-render-scene-lighting reject-unsettled-scene-session-destruction
        PROPERTIES LABELS core)
    if(WIN32)
        add_executable(render-scene-session-allocation SceneSessionAllocationTests.cpp WorkReadbackIds.h
            WorkReadbackScript.h consumer/GeometryFixture.h)
        target_include_directories(render-scene-session-allocation PRIVATE ..)
        target_link_libraries(render-scene-session-allocation PRIVATE origo_render_work_test_support
            origo::shader origo_rhi_test_support)
        if(TARGET origo_profiling AND ORIGO_ENABLE_PROFILING)
            target_link_libraries(render-scene-session-allocation PRIVATE origo::profiling)
            target_compile_definitions(render-scene-session-allocation PRIVATE ORIGO_TEST_PROFILING)
        endif()
        add_dependencies(render-scene-session-allocation origo_render-deploy)
        origo_set_msvc_options(render-scene-session-allocation)
        set_property(TARGET render-scene-session-allocation PROPERTY FOLDER "Tests/Render")
        origo_source_tree(render-scene-session-allocation .)
        add_test(NAME handoff-render-scene-submission-without-allocation
            COMMAND render-scene-session-allocation "${sceneShaderDeploy}/SceneShaders"
                "${sceneTestShaderDeploy}/SceneTestShaders")
        set_tests_properties(handoff-render-scene-submission-without-allocation PROPERTIES LABELS core)
    endif()
endif()
if(NOT TARGET render-scene-session-allocation)
    origo_exclude_sources(SceneSessionAllocationTests.cpp)
endif()
if(NOT TARGET render-mesh-graph)
    origo_exclude_sources(MeshGraphTests.cpp MeshEvidence.h MeshBindings.cpp MeshConsumptionTests.cpp
        MeshQualification.cpp MeshCapture.cpp MeshMarkers.cpp MeshMixedSections.cpp MeshPublicSession.cpp support/mesh_evidence.py
        support/mesh_audit.py support/check_mesh_audit.py)
endif()

if(TARGET origo_rendergraph AND TARGET origo_rhi_test_support)
    add_executable(render-scene-frame-storage SceneFrameStorageTests.cpp)
    target_include_directories(render-scene-frame-storage PRIVATE ..)
    target_link_libraries(render-scene-frame-storage PRIVATE origo::render origo::shader
        origo::rendergraph origo_rhi_test_support)
    origo_set_msvc_options(render-scene-frame-storage)
    set_property(TARGET render-scene-frame-storage PROPERTY FOLDER "Tests/Render")
    origo_source_tree(render-scene-frame-storage .)
    add_test(NAME lease-render-scene-frame-storage COMMAND render-scene-frame-storage)
    add_test(NAME bind-render-scene-per-dispatch COMMAND render-scene-frame-storage dispatches)
    add_test(NAME validate-render-scene-root-slice COMMAND render-scene-frame-storage slice)
    add_test(NAME validate-render-scene-imported-views COMMAND render-scene-frame-storage views)
    set_tests_properties(lease-render-scene-frame-storage bind-render-scene-per-dispatch
        validate-render-scene-root-slice validate-render-scene-imported-views PROPERTIES LABELS core)
else()
    origo_exclude_sources(SceneFrameStorageTests.cpp)
endif()
