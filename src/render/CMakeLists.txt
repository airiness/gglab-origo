origo_enable_math()

# Render, the session and white-box tests share the private scene layout.
if(NOT ORIGO_ENABLE_PROFILING)
    add_compile_definitions(ORIGO_DISABLE_PROFILING)
endif()

add_library(origo_render STATIC
    GeometryStorage.cpp
    GeometryStorage.h
    GeometryResidency.cpp
    GeometryResidency.h
    MaterialMapAllocator.cpp
    MaterialMapAllocator.h
    RenderScene.cpp
    RenderSceneGeometry.cpp
    RenderSceneImpl.h
    RenderSceneInstances.cpp
    RenderScenePublication.cpp
    SceneGpuEncoding.cpp
    SceneGpuEncoding.h
    SceneObjectSlots.h
    ScenePublication.h
    SceneTablePlan.cpp
    SceneTablePlan.h
    shaders/SceneLayout.h
)
add_library(origo::render ALIAS origo_render)
target_link_libraries(origo_render PUBLIC origo::core origo::math)
target_link_libraries(origo_render PRIVATE origo::shader)
origo_set_msvc_options(origo_render)
target_sources(origo_render PUBLIC
    FILE_SET HEADERS BASE_DIRS include FILES
        include/origo/render/RenderScene.h
        include/origo/render/SceneBinding.h
        include/origo/render/GeometryWorkTypes.h
        include/origo/render/SceneObjectId.h
        include/origo/render/SceneShaderArtifacts.h
        include/origo/render/SceneTable.h
)

if(TARGET origo_rhi AND TARGET origo_rendergraph)
    target_sources(origo_render PRIVATE SceneDeviceError.h SceneFrameStorage.cpp SceneFrameStorage.h)
    target_link_libraries(origo_render PRIVATE origo::rendergraph)
else()
    origo_exclude_sources(SceneDeviceError.h SceneFrameStorage.cpp SceneFrameStorage.h)
endif()

get_target_property(sceneShaderProfiles origo_shader ORIGO_SHADER_PROFILES)
if(sceneShaderProfiles AND (ORIGO_BUILD_SHADERC OR ORIGO_SHADERC_EXECUTABLE))
    target_sources(origo_render PRIVATE shaders/SceneTable.slangh shaders/Geometry.slang
        shaders/FloatBits.slangh shaders/ObjectFrustum.slangh
        shaders/AppendWork.slangh shaders/AppendWork.slang shaders/ConsumeWork.slangh
        shaders/ClearCompactWork.slang shaders/FinalizeWork.slang
        shaders/ClearWork.slangh shaders/BuildFixedWork.slangh
        shaders/ClearFixedWork.slang shaders/BuildFixedWork.slang
        shaders/ClearWorkChecks.slang shaders/ConsumeWork.slang
        shaders/GeometryAccess.slangh shaders/ClearGeometry.slang
        shaders/MeshWork.slangh shaders/ClearMeshGroups.slang shaders/ExpandMeshGroups.slang
        shaders/FinalizeMeshDraw.slang shaders/Visibility.slangh shaders/MeshVisibility.slang
        shaders/ResolveVisibility.slang
        shaders/Composite.slang)
    origo_add_shaders(origo_render MANIFEST shaders/programs.json)
    target_compile_definitions(origo_render PRIVATE ORIGO_RENDER_SCENE_SHADERS)
    if(TARGET origo_rhi AND TARGET origo_rendergraph)
        add_library(origo_render_session STATIC SceneSession.cpp SceneSessionImpl.h
            SceneObservations.cpp SceneObservations.h GeometryWorkDecoder.cpp GeometryWorkDecoder.h)
        get_target_property(sceneShaderDirectory origo_render ORIGO_SHADER_GENERATED_DIRECTORY)
        target_include_directories(origo_render_session PRIVATE "${sceneShaderDirectory}" shaders)
        target_sources(origo_render_session PRIVATE SceneGpu.cpp SceneGpu.h SceneGpuCancellation.cpp
            SceneGeometry.cpp SceneGeometry.h SceneGpuPrograms.cpp ScenePasses.h
            FixedGeometryWork.cpp FixedGeometryWork.h GeometryWork.cpp GeometryWork.h
            GeometryWorkPlan.cpp GeometryWorkPlan.h CompactWorkInspection.h
            MeshWork.cpp MeshWork.h SceneVisibility.cpp SceneVisibility.h
            WorkConsumption.cpp WorkConsumption.h WorkPush.h
            SceneReadback.cpp SceneReadback.h
            SceneProbe.cpp SceneProbe.h PreparedSceneView.cpp PreparedSceneView.h
            SceneRaster.cpp SceneRaster.h SceneShaderTarget.h)
        # Scripted tests supply CancelBatch at link time. Keep it in its own archive member.
        set_source_files_properties(SceneGpuCancellation.cpp PROPERTIES SKIP_UNITY_BUILD_INCLUSION ON)
        add_library(origo::render_session ALIAS origo_render_session)
        target_link_libraries(origo_render_session PUBLIC origo::render origo::rhi origo::rendergraph
            PRIVATE origo::shader)
        target_sources(origo_render_session PUBLIC FILE_SET HEADERS BASE_DIRS include FILES
            include/origo/render/GeometryWorkResult.h include/origo/render/SceneSubmission.h
            include/origo/render/SceneGraphDiagnostics.h include/origo/render/SceneResidency.h
            include/origo/render/SceneSession.h
            include/origo/render/SceneView.h)
        origo_set_msvc_options(origo_render_session)
        origo_source_tree(origo_render_session .)

        # SceneShaderArtifacts order for direct rasterization without Work inspection.
        set_property(TARGET origo_render_session PROPERTY ORIGO_SCENE_RASTER_PROGRAMS
            ClearSceneTable ScatterSceneTable ProbeScene Geometry Composite ClearGeometry)
        # Additional artifacts in SceneMeshShaders order. Compact work is shared with inspection.
        set_property(TARGET origo_render_session PROPERTY ORIGO_SCENE_MESH_PROGRAMS
            ClearMeshGroups ExpandMeshGroups FinalizeMeshDraw MeshVisibility ResolveVisibility)
        function(origo_deploy_scene_raster target)
            get_property(profiles TARGET origo::shader PROPERTY ORIGO_SHADER_PROFILES)
            get_property(programs TARGET origo::render_session PROPERTY ORIGO_SCENE_RASTER_PROGRAMS)
            get_property(root TARGET origo::render PROPERTY ORIGO_SHADER_GENERATED_DIRECTORY)
            if((TARGET origo_rhi_vulkan AND NOT "spirv_1_6" IN_LIST profiles) OR
               (TARGET origo_rhi_d3d12 AND NOT "sm_6_6" IN_LIST profiles))
                message(FATAL_ERROR "${target}: scene raster needs spirv_1_6 for Vulkan and sm_6_6 for D3D12")
            endif()
            set(script "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/DeploySceneRaster.cmake")
            set(directory "${CMAKE_CURRENT_BINARY_DIR}/${target}-raster/$<CONFIG>")
            set(manifest "${directory}/SceneRasterPrograms.h")
            target_include_directories(${target} PRIVATE "${directory}")
            add_custom_target(${target}-scene-raster
                COMMAND "${CMAKE_COMMAND}" "-DSOURCE=${root}/SceneShaders" "-DPROGRAMS=${programs}"
                    "-DDESTINATION=$<TARGET_FILE_DIR:${target}>/SceneShaders"
                    "-DMANIFEST=${manifest}" -P "${script}"
                BYPRODUCTS "${manifest}"
                SOURCES "${script}"
                VERBATIM)
            add_dependencies(${target}-scene-raster origo_render-bytecode)
            add_dependencies(${target} ${target}-scene-raster)
        endfunction()
    endif()
else()
    origo_exclude_sources(shaders/AppendWork.slangh shaders/AppendWork.slang shaders/ConsumeWork.slangh
        shaders/MeshWork.slangh shaders/ClearMeshGroups.slang shaders/ExpandMeshGroups.slang
        shaders/FinalizeMeshDraw.slang shaders/Visibility.slangh shaders/MeshVisibility.slang
        shaders/ResolveVisibility.slang
        shaders/ClearCompactWork.slang shaders/FinalizeWork.slang
        shaders/ClearWork.slangh shaders/BuildFixedWork.slangh
        shaders/ClearFixedWork.slang shaders/BuildFixedWork.slang
        shaders/ClearWorkChecks.slang shaders/ConsumeWork.slang)
endif()
if(NOT (sceneShaderProfiles AND (ORIGO_BUILD_SHADERC OR ORIGO_SHADERC_EXECUTABLE)
        AND TARGET origo_rhi AND TARGET origo_rendergraph))
    origo_exclude_sources(SceneGpu.cpp SceneGpu.h SceneGpuCancellation.cpp SceneGpuPrograms.cpp
        SceneGeometry.cpp SceneGeometry.h ScenePasses.h FixedGeometryWork.cpp FixedGeometryWork.h
        GeometryWork.cpp GeometryWork.h GeometryWorkPlan.cpp GeometryWorkPlan.h CompactWorkInspection.h
        MeshWork.cpp MeshWork.h SceneVisibility.cpp SceneVisibility.h
        WorkConsumption.cpp WorkConsumption.h WorkPush.h
        SceneReadback.cpp SceneReadback.h SceneProbe.cpp SceneProbe.h
        PreparedSceneView.cpp PreparedSceneView.h
        SceneRaster.cpp SceneRaster.h SceneShaderTarget.h)
    origo_exclude_sources(SceneSession.cpp SceneSessionImpl.h SceneObservations.cpp SceneObservations.h
        GeometryWorkDecoder.cpp GeometryWorkDecoder.h
        include/origo/render/GeometryWorkResult.h include/origo/render/SceneSubmission.h
        include/origo/render/SceneGraphDiagnostics.h include/origo/render/SceneResidency.h
        include/origo/render/SceneSession.h include/origo/render/SceneView.h)
endif()

origo_source_tree(origo_render .)

# The standalone host has its own top-level build, even with engine tests disabled.
origo_exclude_sources(tests/standalone/Squares.h tests/standalone/Editing.cpp
    tests/standalone/ColorPass.cpp tests/standalone/ColorPass.h
    tests/standalone/ColorInputs.h tests/standalone/SwapChannels.slang
    tests/standalone/ResolutionPattern.slang
    tests/standalone/Win32Offscreen.cpp tests/standalone/Output.cpp tests/standalone/Output.h)

if(PROJECT_IS_TOP_LEVEL AND BUILD_TESTING)
    add_subdirectory(tests)
else()
    origo_exclude_sources(tests/consumer/Main.cpp tests/consumer/SceneEditing.cpp
        tests/MeshWorkTests.cpp tests/MeshGraphTests.cpp tests/SceneVisibilityTests.cpp tests/support/check_visibility.py
        tests/support/visibility_identity.py tests/support/mesh_evidence.py
        tests/support/mesh_audit.py tests/support/check_mesh_audit.py
        tests/MeshEvidence.h tests/MeshBindings.cpp tests/MeshConsumptionTests.cpp
        tests/MeshQualification.cpp tests/MeshCapture.cpp tests/MeshMarkers.cpp tests/MeshMixedSections.cpp
        tests/MeshPublicSession.cpp
        tests/shaders/MeshGroupMarkers.slang tests/shaders/MeshProbeLayout.h
        tests/shaders/ProbeMeshArguments.slang tests/shaders/ProbeMeshBytes.slang tests/shaders/ProbeLinearColor.slang
        tests/consumer/GeometryFixture.h tests/consumer/GeometryStorageTests.cpp tests/consumer/GeometryResidencyTests.cpp
        tests/consumer/SceneGeometryTests.cpp tests/consumer/ScenePublicationTests.cpp
        tests/consumer/SceneStorageTests.cpp
        tests/consumer/SceneTestSupport.h tests/SceneShaderTests.cpp tests/SceneFrameStorageTests.cpp
        tests/SceneGpuTests.cpp tests/shaders/programs.json tests/shaders/ReadSceneTableWords.slang
        tests/shaders/TableReadbackLayout.h tests/shaders/GeometryProbeLayout.h
        tests/FixedWorkFixture.cpp tests/WorkGraphChecks.cpp tests/WorkGraphChecks.h
        tests/BufferDependency.cpp tests/BufferDependency.h
        tests/WorkDispatchChecks.cpp tests/WorkDispatchChecks.h
        tests/WorkEvidence.cpp tests/WorkEvidence.h
        tests/WorkPrograms.cpp tests/WorkPrograms.h tests/WorkReadbackIds.h tests/SceneShaderFixture.h
        tests/ConsumptionReference.cpp tests/ConsumptionReference.h
        tests/ConsumptionInspection.cpp tests/ConsumptionInspection.h
        tests/shaders/ClearWorkChecks.slang tests/shaders/ConsumeWork.slang
        tests/CompactWorkTests.cpp tests/CompactWorkTests.h tests/WorkReservations.cpp
        tests/DetailedWorkTests.cpp tests/DetailedWorkTests.h
        tests/DetailedBudgetTests.cpp tests/DetailedBudgetTests.h
        tests/GeometryVisibilityTests.cpp tests/GeometryVisibilityTests.h
        tests/DetailedObservationTests.cpp tests/DetailedObservationTests.h
        tests/WorkSettlementTests.cpp tests/WorkSettlementTests.h tests/WorkReadbackScript.h
        tests/SceneCancellation.cpp tests/support/include/origo/render/test/SceneCancellation.h
        tests/FrustumTests.cpp tests/FrustumTests.h
        tests/FrustumReference.cpp tests/CompactWorkReference.cpp tests/support/include/origo/render/test/FrustumReference.h
        tests/support/include/origo/render/test/WorkBudget.h
        tests/support/include/origo/render/test/FixedWorkFixture.h tests/shaders/FixedWorkLayout.h
        tests/shaders/BuildFixedWork.slang tests/shaders/ClearFixedWork.slang
        tests/shaders/ClearCompactWork.slang tests/shaders/AppendWork.slang
        tests/shaders/ProbeGeometry.slang tests/GeometryProbe.h tests/GeometryProbe.cpp
        tests/SceneSessionTests.cpp tests/SceneObservationTests.cpp tests/SceneObservationTests.h
        tests/WorkBarrierTests.cpp tests/WorkBarrierTests.h
        tests/SceneSessionAllocationTests.cpp)
endif()

if(PROJECT_IS_TOP_LEVEL)
    get_target_property(origo_render_public_headers origo_render HEADER_SET)
    if(TARGET origo_render_session)
        get_target_property(origo_session_public_headers origo_render_session HEADER_SET)
        list(APPEND origo_render_public_headers ${origo_session_public_headers})
    endif()
    foreach(header IN LISTS origo_render_public_headers)
        cmake_path(GET header STEM name)
        set(check "${CMAKE_CURRENT_BINARY_DIR}/public_headers/${name}.cpp")
        file(CONFIGURE OUTPUT "${check}" CONTENT "#include <origo/render/${name}.h>\n")
        list(APPEND origo_render_header_checks "${check}")
    endforeach()
    add_library(origo_render_public_headers OBJECT ${origo_render_header_checks})
    target_link_libraries(origo_render_public_headers PRIVATE origo::render)
    origo_set_msvc_options(origo_render_public_headers)
    set_property(TARGET origo_render_public_headers PROPERTY FOLDER "Build Infrastructure/Checks")
    if(TARGET origo_render_session)
        target_link_libraries(origo_render_public_headers PRIVATE origo::render_session)
    endif()
endif()
