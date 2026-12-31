#include "../SceneSelection.h"
#include "../SceneShaders.h"
#include "../ViewerAdapters.h"
#include "../ViewerDiagnostics.h"

#include <origo/shader/ShaderContainer.h>
#include <origo/viewer/CourtyardShot.h>
#include <origo/viewer/OrbitCamera.h>

#include <iostream>
#include <set>

namespace
{
    using namespace origo;
    using namespace origo::viewer;
    using core::Require;
    using Stage = shader::ShaderStage;

    template <typename Check> void ExpectRejection(Check check, std::string_view field)
    {
        try
        {
            check();
        }
        catch (const std::runtime_error& error)
        {
            Require(std::string_view(error.what()).find(field) != std::string_view::npos,
                    "Wrong rejection reason");
            return;
        }
        throw std::runtime_error("Expected Viewer to reject invalid Mesh input");
    }

    void CheckSelection()
    {
        const auto shot = CourtyardShot::Overview;
        const auto scene = ViewerScene::CreateCourtyardForShot(shot);
        const auto camera = OrbitCamera::ForCourtyardShot(shot);
        SceneSelection selection;
        const auto view = [&]
        { return selection.MakeRequest(scene, camera, kCourtyardShotExtent); };
        const auto direct = view();
        Require(!direct.mesh && direct.view.directionalLight && !direct.geometryWork,
                "Default producer changed");
        selection.mesh.emplace();
        ExpectRejection(view, "directional light");
        selection.directionalLight = false;
        const auto mesh = view();
        Require(mesh.mesh && mesh.mesh->frustumCulling && !mesh.mesh->experimentalCapacity &&
                    !mesh.view.directionalLight && !mesh.geometryWork && mesh.probes.empty() &&
                    !mesh.includeGraphDiagnostics &&
                    mesh.view.worldToView == direct.view.worldToView,
                "Mesh view changed the camera, lighting or observation policy");
        selection.mesh->experimentalCapacity = 0;
        Require(view().mesh->experimentalCapacity == 0, "Lost explicit zero capacity");
        selection.mesh.reset();
        Require(!view().mesh && !view().view.directionalLight, "Unlit Direct did not recover");

        Require(!ViewerBindings(false).meshShader && ViewerBindings(true).meshShader,
                "Device request ignored the producer");
        const rhi::AdapterLuid first{1}, second{2};
        std::vector<rhi::AdapterCandidate> adapters(2);
        adapters[0].adapter.deviceLuid = first;
        adapters[1].adapter.deviceLuid = second;
        adapters[1].meshShader.emplace();
        Require(SelectViewerAdapters(adapters, first, true).attempts.empty() &&
                    SelectViewerAdapters(adapters, first, false).attempts.size() == 1,
                "Unsupported Mesh request changed adapter or disabled Direct");
        adapters[0].meshShader.emplace();
        Require(SelectViewerAdapters(adapters, {}, true).attempts.size() == 1 &&
                    SelectViewerAdapters(adapters, {}, false).attempts.size() == 2,
                "Device creation fallback policy changed");
        constexpr auto binding = rhi::BindlessStrategy::VulkanMutableV1;
        rhi::BindlessInfo enabled{.strategy = binding};
        ExpectRejection([&] { CheckMeshBindings({}, binding); }, "bindless");
        ExpectRejection([&] { CheckMeshBindings(enabled, binding); }, "enabled");
        enabled.meshShader.emplace();
        ExpectRejection([&] { CheckMeshBindings(enabled, rhi::BindlessStrategy::D3d12DirectV1); },
                        "bindless");
        CheckMeshBindings(enabled, binding);

        Require(DescribeDrawing(25, 4250, {}) == nlohmann::json{{"draws", 25}, {"triangles", 4250}},
                "Legacy Direct projection changed");
        for (const auto draws : {0u, 1u})
        {
            const render::SceneMeshReceipt recorded{draws ? kCourtyardMapCapacity : 0, true,
                                                    draws == 0, draws};
            const auto json = DescribeDrawing(0, 0, recorded);
            const auto& receipt = json.at("mesh");
            Require(json.at("sceneProducer") == "mesh" && json.at("directDraws") == 0 &&
                        json.at("directTriangles") == 0 && !json.contains("triangles") &&
                        receipt.at("indirectDraws") == draws && receipt.at("groups").is_null() &&
                        receipt.at("triangles").is_null() && receipt.at("frustumCulling") == true &&
                        receipt.at("capacity") == recorded.capacity &&
                        receipt.at("mayTruncate") == recorded.mayTruncate,
                    "Unknown GPU quantities were inferred from recorded commands");
        }
    }

    struct Entry
    {
        Stage stage;
        std::string_view name;
    };

    void CheckProgram(std::span<const std::byte> bytes, std::initializer_list<Entry> expected)
    {
        auto opened = shader::ShaderContainer::Open(bytes);
        const auto* program = std::get_if<shader::ShaderContainer>(&opened);
        Require(program, "Could not open a deployed Mesh program");
        for (const auto profile :
             {shader::TargetProfile::VulkanSpirv16, shader::TargetProfile::D3d12Sm66})
        {
            const bool vk = profile == shader::TargetProfile::VulkanSpirv16;
            if (!(vk ? ORIGO_RHI_HAS_VULKAN : ORIGO_RHI_HAS_D3D12))
            {
                continue;
            }
            const auto binding = vk ? shader::BindingStrategy::VulkanMutableV1
                                    : shader::BindingStrategy::D3d12DirectV1;
            std::set<Stage> stages;
            std::optional<uint64_t> variant;
            for (size_t i = 0; i < program->GetEntryCount(); ++i)
            {
                const auto entry = program->GetEntry(i);
                Require(entry.has_value(), "Unreadable Mesh program entry");
                if (entry->key.profile != profile)
                {
                    continue;
                }
                if (!variant)
                {
                    variant = entry->key.variantId;
                }
                Require(stages.insert(entry->key.stage).second && entry->key.variantId == variant &&
                            entry->key.binding == binding && !entry->bytecode.empty() &&
                            std::ranges::any_of(expected,
                                                [&](const Entry& stage)
                                                {
                                                    return stage.stage == entry->key.stage &&
                                                           stage.name == entry->entryPoint;
                                                }),
                        "Wrong scene program, stage or binding");
                if (entry->key.stage == Stage::Mesh)
                {
                    constexpr uint32_t kTriangles = 16;
                    Require(entry->threadGroupSize == std::array{kTriangles, 1u, 1u} &&
                                entry->maxOutputPrimitives == kTriangles &&
                                entry->maxOutputVertices == kTriangles * 3,
                            "Unexpected Mesh output limits");
                }
            }
            Require(stages.size() == expected.size(), "Missing or extra scene program stage");
        }
    }

    void CheckPrograms(const std::filesystem::path& directory, std::string_view mode)
    {
        const bool mesh = mode == "mesh" || mode == "detailed";
        Require(mesh || mode == "direct" || mode == "statistics", "Unknown test selection");
        using Inspection = render::GeometryWorkInspection;
        std::optional<Inspection> inspection;
        if (mode == "detailed")
        {
            inspection = Inspection::Detailed;
        }
        else if (mode == "statistics")
        {
            inspection = Inspection::Statistics;
        }
        const auto storage = SceneShaders::Load(directory, true, inspection, mesh);
        const auto shaders = storage.GetArtifacts();
        Require(!shaders.probe.empty() && !shaders.geometry.empty() && !shaders.composite.empty() &&
                    !shaders.clearGeometry.empty() && shaders.mesh.has_value() == mesh &&
                    shaders.work.has_value() == (mesh || inspection.has_value()),
                "Wrong scene program set");
        if (shaders.work)
        {
            Require(shaders.work->Complete() &&
                        shaders.work->detailed.has_value() == (mode == "detailed") &&
                        (!shaders.work->detailed || shaders.work->detailed->Complete()),
                    "Wrong Work program set");
        }
        if (mesh)
        {
            Require(shaders.mesh->Complete(), "Incomplete Mesh shaders");
            CheckProgram(shaders.mesh->clearGroups, {{Stage::Compute, "clearMeshGroups"}});
            CheckProgram(shaders.mesh->expandGroups, {{Stage::Compute, "expandMeshGroups"}});
            CheckProgram(shaders.mesh->finalizeDraw, {{Stage::Compute, "finalizeMeshDraw"}});
            CheckProgram(shaders.mesh->visibility,
                         {{Stage::Mesh, "emitMesh"}, {Stage::Fragment, "writeVisibility"}});
            CheckProgram(shaders.mesh->resolve,
                         {{Stage::Vertex, "fullscreen"}, {Stage::Fragment, "resolveVisibility"}});
        }
    }
}

int main(int argc, char** argv)
try
{
    origo::core::Require(argc == 3, "Expected deployment and selection");
    if (std::string_view(argv[2]) == "mesh")
    {
        CheckSelection();
    }
    CheckPrograms(argv[1], argv[2]);
    return 0;
}
catch (const std::exception& error)
{
    std::cerr << error.what() << '\n';
    return 1;
}
