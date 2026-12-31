#include "SceneTablePlan.h"
#include "shaders/FixedWorkLayout.h"

#include <SceneShaders/AppendWork.h>
#include <SceneShaders/BuildFixedWork.h>
#include <SceneShaders/ClearCompactWork.h>
#include <SceneShaders/ClearFixedWork.h>
#include <SceneShaders/ClearGeometry.h>
#include <SceneShaders/ClearMeshGroups.h>
#include <SceneShaders/ClearSceneTable.h>
#include <SceneShaders/ClearWorkChecks.h>
#include <SceneShaders/ConsumeWork.h>
#include <SceneShaders/ExpandMeshGroups.h>
#include <SceneShaders/FinalizeMeshDraw.h>
#include <SceneShaders/FinalizeWork.h>
#include <SceneShaders/Geometry.h>
#include <SceneShaders/MeshVisibility.h>
#include <SceneShaders/ProbeScene.h>
#include <SceneShaders/ResolveVisibility.h>
#include <SceneShaders/ScatterSceneTable.h>
#include <SceneTestShaders/AppendWork.h>
#include <SceneTestShaders/BuildFixedWork.h>
#include <SceneTestShaders/ClearCompactWork.h>
#include <SceneTestShaders/ClearFixedWork.h>
#include <SceneTestShaders/ClearWorkChecks.h>
#include <SceneTestShaders/ConsumeWork.h>
#include <SceneTestShaders/ProbeGeometry.h>

#include <origo/core/BinaryFile.h>
#include <origo/shader/ShaderContainer.h>

#include <array>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <vector>

namespace
{
    using namespace origo::shader;
    using namespace origo::shader::ids::SceneShaders;
    namespace Test = origo::shader::ids::SceneTestShaders;
    static_assert(sizeof(SceneAbi::WorkCounts) == 16);
    static_assert(offsetof(SceneAbi::WorkCounts, requestedCount) == 8);
    static_assert(sizeof(SceneAbi::WorkBucket) == 16);
    static_assert(offsetof(SceneAbi::WorkBucket, overflow) == 12);
    static_assert(sizeof(SceneAbi::WorkDiagnostics) == 16);
    static_assert(offsetof(SceneAbi::WorkDiagnostics, invalidWorkItems) == 4);
    static_assert(offsetof(SceneAbi::WorkDiagnostics, observedSequenceLow) == 8);
    static_assert(offsetof(SceneAbi::WorkDiagnostics, observedSequenceHigh) == 12);
    static_assert(offsetof(SceneAbi::AppendWorkIndices, frustumCulling) == 12);
    static_assert(offsetof(SceneAbi::FinalizeWorkIndices, capacity) == 8);
    static_assert(sizeof(SceneTestAbi::WorkReservation) == 16);
    static_assert(offsetof(SceneTestAbi::WorkReservation, decision) == 0);
    static_assert(offsetof(SceneTestAbi::WorkReservation, reservationBase) == 4);
    static_assert(offsetof(SceneTestAbi::WorkReservation, requestedSections) == 8);
    static_assert(offsetof(SceneTestAbi::WorkReservation, writtenSections) == 12);
    static_assert(offsetof(SceneAbi::AppendWorkIndices, capacity) == 16);
    static_assert(offsetof(SceneTestAbi::RecordAppend, reservations) == 32);
    static_assert(offsetof(SceneTestAbi::RecordAppend, invalidSlot) == 40);
    static_assert(offsetof(SceneTestAbi::ClearReservations, reservations) == 16);
    static_assert(offsetof(SceneTestAbi::ClearReservations, instanceCapacity) == 20);
    static_assert(offsetof(SceneTestAbi::ClearReservations, guard) == 24);
    static_assert(ClearCompactWork::kDefaultComputePushSizeBytes == 16);
    static_assert(Test::ClearCompactWork::kDefaultComputePushSizeBytes == 32);
    static_assert(Test::ClearCompactWork::kRecordComputePushSizeBytes == 32);
    static_assert(Test::ClearCompactWork::kPreserveComputePushSizeBytes == 16);
    static_assert(AppendWork::kDefaultComputePassSizeBytes == 144);
    static_assert(AppendWork::kDefaultComputePushSizeBytes == 32);
    static_assert(Test::AppendWork::kDefaultComputePassSizeBytes == 144);
    static_assert(Test::AppendWork::kDefaultComputePushSizeBytes == 48);
    static_assert(FinalizeWork::kDefaultComputePushSizeBytes == 16);
    static_assert(sizeof(SceneAbi::WorkItem) == 16);
    static_assert(offsetof(SceneAbi::WorkItem, instanceSlot) == 0);
    static_assert(offsetof(SceneAbi::WorkItem, sectionIndex) == 4);
    static_assert(offsetof(SceneAbi::WorkItem, instanceGeneration) == 8);
    static_assert(offsetof(SceneAbi::WorkItem, geometryGeneration) == 12);
    static_assert(SceneAbi::kWorkUnwritten == 0 && SceneAbi::kWorkSuccess == 1);
    static_assert(SceneAbi::kWorkDirectoryGeneration == 2 && SceneAbi::kWorkInvalidAddress == 3);
    static_assert(SceneAbi::kWorkDirectoryOverlap == 4 && SceneAbi::kWorkPositionRange == 5);
    static_assert(SceneAbi::kWorkSectionRange == 6 && SceneAbi::kWorkInvalidInstance == 7);
    static_assert(SceneAbi::kWorkInvalidGeometry == 8 && SceneAbi::kWorkBlockRange == 9);
    static_assert(SceneAbi::kWorkInvalidMaterial == 10 && SceneAbi::kWorkIndexRange == 11);
    static_assert(SceneAbi::kWorkNonFinitePosition == 12);
    static_assert(alignof(SceneAbi::WorkCheck) == 16 && sizeof(SceneAbi::WorkCheck) == 96);
    static_assert(offsetof(SceneAbi::WorkCheck, instanceSlot) == 0);
    static_assert(offsetof(SceneAbi::WorkCheck, instanceGeneration) == 4);
    static_assert(offsetof(SceneAbi::WorkCheck, sectionIndex) == 8);
    static_assert(offsetof(SceneAbi::WorkCheck, mapSlot) == 12);
    static_assert(offsetof(SceneAbi::WorkCheck, geometrySlot) == 16);
    static_assert(offsetof(SceneAbi::WorkCheck, geometryGeneration) == 20);
    static_assert(offsetof(SceneAbi::WorkCheck, materialSlot) == 24);
    static_assert(offsetof(SceneAbi::WorkCheck, materialGeneration) == 28);
    static_assert(offsetof(SceneAbi::WorkCheck, firstTriangle) == 32);
    static_assert(offsetof(SceneAbi::WorkCheck, triangleCount) == 36);
    static_assert(offsetof(SceneAbi::WorkCheck, index0) == 40);
    static_assert(offsetof(SceneAbi::WorkCheck, index1) == 44);
    static_assert(offsetof(SceneAbi::WorkCheck, index2) == 48);
    static_assert(offsetof(SceneAbi::WorkCheck, status) == 52);
    static_assert(offsetof(SceneAbi::WorkCheck, padding0) == 56);
    static_assert(offsetof(SceneAbi::WorkCheck, padding1) == 60);
    static_assert(offsetof(SceneAbi::WorkCheck, localPosition) == 64);
    static_assert(offsetof(SceneAbi::WorkCheck, worldPosition) == 80);
    static_assert(sizeof(SceneTestAbi::WorkLoad) == 16);
    static_assert(offsetof(SceneTestAbi::WorkLoad, count) == 0);
    static_assert(offsetof(SceneTestAbi::WorkLoad, instanceSlot) == 4);
    static_assert(offsetof(SceneTestAbi::WorkLoad, sectionIndex) == 8);
    static_assert(offsetof(SceneTestAbi::WorkLoad, instanceGeneration) == 12);
    static_assert(sizeof(SceneAbi::ClearWorkChecksIndices) == 16);
    static_assert(offsetof(SceneAbi::ClearWorkChecksIndices, checks) == 0);
    static_assert(offsetof(SceneAbi::ClearWorkChecksIndices, capacity) == 4);
    static_assert(offsetof(SceneTestAbi::ClearLoads, loads) == 16);
    static_assert(sizeof(SceneAbi::ConsumeWorkIndices) == 32);
    static_assert(offsetof(SceneAbi::ConsumeWorkIndices, geometryData) == 0);
    static_assert(offsetof(SceneAbi::ConsumeWorkIndices, items) == 4);
    static_assert(offsetof(SceneAbi::ConsumeWorkIndices, bucket) == 8);
    static_assert(offsetof(SceneAbi::ConsumeWorkIndices, checks) == 12);
    static_assert(offsetof(SceneAbi::ConsumeWorkIndices, diagnostics) == 16);
    static_assert(offsetof(SceneAbi::ConsumeWorkIndices, capacity) == 20);
    static_assert(offsetof(SceneTestAbi::TraceConsumption, loads) == 32);
    static_assert(offsetof(SceneTestAbi::TraceConsumption, fault) == 40);
    static_assert(ClearWorkChecks::kDefaultComputePushSizeBytes == 16);
    static_assert(Test::ClearWorkChecks::kDefaultComputePushSizeBytes == 16);
    static_assert(Test::ClearWorkChecks::kTraceComputePushSizeBytes == 32);
    static_assert(ConsumeWork::kDefaultComputePassSizeBytes == 144);
    static_assert(ConsumeWork::kDefaultComputePushSizeBytes == 32);
    static_assert(Test::ConsumeWork::kDefaultComputePassSizeBytes == 144);
    static_assert(Test::ConsumeWork::kDefaultComputePushSizeBytes == 32);
    static_assert(Test::ConsumeWork::kTraceComputePassSizeBytes == 144);
    static_assert(Test::ConsumeWork::kTraceComputePushSizeBytes == 48);
    static_assert(sizeof(SceneAbi::FixedWorkIndices) == 16);
    static_assert(offsetof(SceneAbi::FixedWorkIndices, output) == 0);
    static_assert(offsetof(SceneAbi::FixedWorkIndices, frustumCulling) == 4);
    static_assert(BuildFixedWork::kDefaultComputePassSizeBytes == 144);
    static_assert(BuildFixedWork::kDefaultComputePushSizeBytes == 16);
    static_assert(Test::BuildFixedWork::kDefaultComputePassSizeBytes == 144);
    static_assert(Test::BuildFixedWork::kDefaultComputePushSizeBytes == 16);
    static_assert(Test::BuildFixedWork::kFallbacksComputePassSizeBytes == 144);
    static_assert(Test::BuildFixedWork::kFallbacksComputePushSizeBytes == 16);
    static_assert(Test::BuildFixedWork::kTopFirstComputePassSizeBytes == 144);
    static_assert(Test::BuildFixedWork::kTopFirstComputePushSizeBytes == 16);
    static_assert(ClearFixedWork::kDefaultComputePushSizeBytes == 16);
    static_assert(Test::ClearFixedWork::kDefaultComputePushSizeBytes == 16);
    static_assert(sizeof(SceneAbi::GeometryRecord) == 48);
    static_assert(sizeof(SceneAbi::GeometryUpdate) == 64);
    static_assert(sizeof(SceneAbi::GeometryClearRecord) == 16);
    static_assert(offsetof(SceneAbi::SceneViewConstants, geometryStorageBytes) == 136);
    static_assert(ClearGeometry::kDefaultComputePushSizeBytes == 16);
    static_assert(Test::ProbeGeometry::kDefaultComputePassSizeBytes == 144);
    static_assert(Test::ProbeGeometry::kDefaultComputePushSizeBytes == 16);
    static_assert(Geometry::kDefaultVertexPushSizeBytes == 64);
    static_assert(Geometry::kDefaultVertexPassSizeBytes == 144);
    static_assert(ProbeScene::kDefaultComputePassSizeBytes == 48);
    static_assert(ProbeScene::kDefaultComputePushSizeBytes == 16);
    static_assert(ClearSceneTable::kDefaultComputePushSizeBytes == 16);
    static_assert(ScatterSceneTable::kDefaultComputePushSizeBytes == 16);

    void CheckVisibility(const std::filesystem::path& path, ShaderIdentity identity,
                         uint64_t variant, TargetProfile profile, BindingStrategy binding,
                         bool mesh)
    {
        const auto file = origo::core::ReadBinaryFile(path);
        const auto& bytes = std::get<std::vector<std::byte>>(file);
        const auto container = std::get<ShaderContainer>(ShaderContainer::Open(bytes));
        const auto get = [&](ShaderStage stage)
        {
            return std::get<ShaderEntry>(
                container.FindEntry(identity, {profile, binding, variant, stage}));
        };
        const auto first = get(mesh ? ShaderStage::Mesh : ShaderStage::Vertex);
        const auto fragment = get(ShaderStage::Fragment);
        const ShaderKey wrong{profile, binding, variant,
                              mesh ? ShaderStage::Vertex : ShaderStage::Mesh};
        if (first.entryPoint != (mesh ? "emitMesh" : "fullscreen") ||
            fragment.entryPoint != (mesh ? "writeVisibility" : "resolveVisibility") ||
            !std::holds_alternative<ContainerError>(container.FindEntry(identity, wrong)) ||
            (mesh && (first.threadGroupSize != std::array{16u, 1u, 1u} ||
                      first.maxOutputVertices != 48 || first.maxOutputPrimitives != 16 ||
                      first.passSizeBytes != 144 || fragment.passSizeBytes != 144 ||
                      first.pushSizeBytes != 32 || fragment.pushSizeBytes != 32)))
        {
            throw std::runtime_error("Unexpected visibility stage or layout: " + path.string());
        }
        std::cout << path.filename() << " entries=" << first.entryPoint << ","
                  << fragment.entryPoint << '\n';
    }

    void CheckProgram(const std::filesystem::path& path, ShaderIdentity identity,
                      TargetProfile profile, BindingStrategy binding,
                      std::span<const uint64_t> variants, std::string_view entryPoint, bool table)
    {
        const auto loaded = origo::core::ReadBinaryFile(path);
        const auto* bytes = std::get_if<std::vector<std::byte>>(&loaded);
        if (!bytes || bytes->empty())
        {
            const auto* error = std::get_if<origo::core::BinaryFileError>(&loaded);
            const char* message = error && *error == origo::core::BinaryFileError::Read
                                      ? "Could not read shader artifact "
                                      : "Missing shader artifact ";
            throw std::runtime_error(message + path.string());
        }
        const auto container = std::get<ShaderContainer>(ShaderContainer::Open(*bytes));
        for (const auto variant : variants)
        {
            const auto entry = std::get<ShaderEntry>(
                container.FindEntry(identity, {profile, binding, variant, ShaderStage::Compute}));
            const auto group = entry.threadGroupSize;
            const bool groupMatches = table ? origo::render::detail::MatchesSceneTableGroup(group)
                                            : group == std::array{1u, 1u, 1u};
            if (entry.entryPoint != entryPoint || !groupMatches)
            {
                throw std::runtime_error("Reflection disagrees with the scene kernel " +
                                         path.string());
            }
            std::cout << path.filename() << " entry=" << entry.entryPoint << " group=" << group[0]
                      << ',' << group[1] << ',' << group[2] << '\n';
        }
    }
}

int main(int argc, char** argv)
{
    try
    {
        if (argc != 4)
        {
            throw std::runtime_error(
                "Expected scene directory, target profile and test shader directory");
        }
        const std::filesystem::path directory(argv[1]);
        const bool spirv = std::string_view(argv[2]) == "spirv_1_6";
        const auto profile = spirv ? TargetProfile::VulkanSpirv16 : TargetProfile::D3d12Sm66;
        const auto binding =
            spirv ? BindingStrategy::VulkanMutableV1 : BindingStrategy::D3d12DirectV1;
        constexpr std::array clearVariants{
            ClearSceneTable::kDefaultVariantId, ClearSceneTable::kGeometryVariantId,
            ClearSceneTable::kMaterialVariantId, ClearSceneTable::kMaterialMapVariantId};
        constexpr std::array scatterVariants{
            ScatterSceneTable::kDefaultVariantId, ScatterSceneTable::kGeometryVariantId,
            ScatterSceneTable::kMaterialVariantId, ScatterSceneTable::kMaterialMapVariantId};
        constexpr std::array probeVariants{ProbeScene::kDefaultVariantId};
        CheckProgram(directory / "ClearSceneTable.orsc",
                     {ClearSceneTable::kProgramId, ClearSceneTable::kLayoutSignature}, profile,
                     binding, clearVariants, "clearSceneTable", true);
        CheckProgram(directory / "ScatterSceneTable.orsc",
                     {ScatterSceneTable::kProgramId, ScatterSceneTable::kLayoutSignature}, profile,
                     binding, scatterVariants, "scatterSceneTable", true);
        CheckProgram(directory / "ClearGeometry.orsc",
                     {ClearGeometry::kProgramId, ClearGeometry::kLayoutSignature}, profile, binding,
                     std::array{ClearGeometry::kDefaultVariantId}, "clearGeometry", true);
        const std::filesystem::path tests(argv[3]);
        CheckProgram(tests / "ProbeGeometry.orsc",
                     {Test::ProbeGeometry::kProgramId, Test::ProbeGeometry::kLayoutSignature},
                     profile, binding, std::array{Test::ProbeGeometry::kDefaultVariantId},
                     "probeGeometry", false);
        CheckProgram(tests / "BuildFixedWork.orsc",
                     {Test::BuildFixedWork::kProgramId, Test::BuildFixedWork::kLayoutSignature},
                     profile, binding,
                     std::array{Test::BuildFixedWork::kDefaultVariantId,
                                Test::BuildFixedWork::kFallbacksVariantId,
                                Test::BuildFixedWork::kTopFirstVariantId},
                     "buildFixedWork", true);
        CheckProgram(tests / "ClearFixedWork.orsc",
                     {Test::ClearFixedWork::kProgramId, Test::ClearFixedWork::kLayoutSignature},
                     profile, binding, std::array{Test::ClearFixedWork::kDefaultVariantId},
                     "clearFixedWork", true);
        CheckProgram(tests / "ClearCompactWork.orsc",
                     {Test::ClearCompactWork::kProgramId, Test::ClearCompactWork::kLayoutSignature},
                     profile, binding,
                     std::array{Test::ClearCompactWork::kDefaultVariantId,
                                Test::ClearCompactWork::kRecordVariantId,
                                Test::ClearCompactWork::kPreserveVariantId},
                     "clearCompactWork", true);
        CheckProgram(tests / "AppendWork.orsc",
                     {Test::AppendWork::kProgramId, Test::AppendWork::kLayoutSignature}, profile,
                     binding, std::array{Test::AppendWork::kDefaultVariantId}, "appendWork", true);
        CheckProgram(tests / "ClearWorkChecks.orsc",
                     {Test::ClearWorkChecks::kProgramId, Test::ClearWorkChecks::kLayoutSignature},
                     profile, binding,
                     std::array{Test::ClearWorkChecks::kDefaultVariantId,
                                Test::ClearWorkChecks::kTraceVariantId},
                     "clearWorkChecks", true);
        CheckProgram(
            tests / "ConsumeWork.orsc",
            {Test::ConsumeWork::kProgramId, Test::ConsumeWork::kLayoutSignature}, profile, binding,
            std::array{Test::ConsumeWork::kDefaultVariantId, Test::ConsumeWork::kTraceVariantId},
            "consumeWork", true);
        CheckProgram(directory / "BuildFixedWork.orsc",
                     {BuildFixedWork::kProgramId, BuildFixedWork::kLayoutSignature}, profile,
                     binding, std::array{BuildFixedWork::kDefaultVariantId}, "buildFixedWork",
                     true);
        CheckProgram(directory / "ClearFixedWork.orsc",
                     {ClearFixedWork::kProgramId, ClearFixedWork::kLayoutSignature}, profile,
                     binding, std::array{ClearFixedWork::kDefaultVariantId}, "clearFixedWork",
                     true);
        CheckProgram(directory / "ClearWorkChecks.orsc",
                     {ClearWorkChecks::kProgramId, ClearWorkChecks::kLayoutSignature}, profile,
                     binding, std::array{ClearWorkChecks::kDefaultVariantId}, "clearWorkChecks",
                     true);
        CheckProgram(directory / "ConsumeWork.orsc",
                     {ConsumeWork::kProgramId, ConsumeWork::kLayoutSignature}, profile, binding,
                     std::array{ConsumeWork::kDefaultVariantId}, "consumeWork", true);
        CheckProgram(directory / "ClearCompactWork.orsc",
                     {ClearCompactWork::kProgramId, ClearCompactWork::kLayoutSignature}, profile,
                     binding, std::array{ClearCompactWork::kDefaultVariantId}, "clearCompactWork",
                     true);
        CheckProgram(directory / "AppendWork.orsc",
                     {AppendWork::kProgramId, AppendWork::kLayoutSignature}, profile, binding,
                     std::array{AppendWork::kDefaultVariantId}, "appendWork", true);
        CheckProgram(directory / "FinalizeWork.orsc",
                     {FinalizeWork::kProgramId, FinalizeWork::kLayoutSignature}, profile, binding,
                     std::array{FinalizeWork::kDefaultVariantId}, "finalizeWork", false);
        CheckProgram(directory / "ClearMeshGroups.orsc",
                     {ClearMeshGroups::kProgramId, ClearMeshGroups::kLayoutSignature}, profile,
                     binding, std::array{ClearMeshGroups::kDefaultVariantId}, "clearMeshGroups",
                     true);
        CheckProgram(directory / "ExpandMeshGroups.orsc",
                     {ExpandMeshGroups::kProgramId, ExpandMeshGroups::kLayoutSignature}, profile,
                     binding, std::array{ExpandMeshGroups::kDefaultVariantId}, "expandMeshGroups",
                     true);
        CheckProgram(directory / "FinalizeMeshDraw.orsc",
                     {FinalizeMeshDraw::kProgramId, FinalizeMeshDraw::kLayoutSignature}, profile,
                     binding, std::array{FinalizeMeshDraw::kDefaultVariantId}, "finalizeMeshDraw",
                     false);
        CheckVisibility(directory / "MeshVisibility.orsc",
                        {MeshVisibility::kProgramId, MeshVisibility::kLayoutSignature},
                        MeshVisibility::kDefaultVariantId, profile, binding, true);
        CheckVisibility(directory / "ResolveVisibility.orsc",
                        {ResolveVisibility::kProgramId, ResolveVisibility::kLayoutSignature},
                        ResolveVisibility::kDefaultVariantId, profile, binding, false);
        CheckProgram(directory / "ProbeScene.orsc",
                     {ProbeScene::kProgramId, ProbeScene::kLayoutSignature}, profile, binding,
                     probeVariants, "probeScene", false);
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
