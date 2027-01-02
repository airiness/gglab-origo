#include "Squares.h"

#include <iostream>

namespace
{
    using namespace standalone;

    template <typename Id>
    void Rejected(std::optional<render::SceneError> error, render::SceneErrorKind kind, Id id,
                  std::string_view expected)
    {
        Require(error && error->kind == kind && error->object == decltype(error->object){id},
                expected);
        std::cout << expected << " scene=" << id.GetSceneId() << " slot=" << id.GetSlot()
                  << " generation=" << id.GetGeneration() << '\n';
    }
}

int main()
try
{
    using enum render::SceneErrorKind;
    Squares pair;
    Squares other;
    auto& scene = pair.scene;
    const auto old = pair.right;
    const auto foreign = other.right;
    Require(old.GetSlot() == foreign.GetSlot() && old.GetGeneration() == foreign.GetGeneration() &&
                old.GetSceneId() != foreign.GetSceneId(),
            "Expected matching slots and generations in distinct scenes");
    Rejected(scene.SetTransform(foreign, Place(4)), ForeignScene, foreign, "ForeignScene");
    Rejected(scene.DestroyGeometry(pair.mesh), InUse, pair.mesh, "Shared mesh in use");
    Rejected(scene.DestroyMaterial(pair.blue), InUse, pair.blue, "Override in use");

    std::optional<render::SceneOverrideEdit> edit;
    // Three materials, one mesh, two instances and the original override.
    constexpr uint64_t kInitialRevision = 7;
    Require(!scene.SetMaterialOverride(old, 1, std::nullopt, &edit) && edit &&
                edit->revision == kInitialRevision + 1 && edit->previousOverride == pair.blue &&
                edit->binding ==
                    render::SceneSectionBinding{
                        {old, 1}, pair.mesh, pair.green, std::nullopt, pair.green},
            "Right did not recover its default");
    const auto revision = edit->revision;
    Require(!scene.DestroyInstance(old), "Cannot remove Right");
    Rejected(scene.DestroyGeometry(pair.mesh), InUse, pair.mesh, "Left still owns the mesh");
    // A CPU-only host cannot publish and retire the deletion to recycle its slot.
    const auto attempted = scene.CreateInstance({pair.mesh, Place(2)});
    const auto* full = std::get_if<render::SceneError>(&attempted);
    Require(full && full->kind == OutOfCapacity && full->field == "instanceCapacity",
            "Reused an unretired slot");
    std::cout << "OutOfCapacity field=" << full->field << '\n';
    Rejected(scene.SetMaterialOverride(old, 1, pair.blue, &edit), StaleId, old, "StaleId");
    Require(!edit, "Rejected override returned an accepted edit");
    Require(!scene.SetMaterialOverride(pair.left, 1, pair.blue, &edit) && edit &&
                edit->revision == revision + 2 && !edit->previousOverride &&
                edit->binding ==
                    render::SceneSectionBinding{
                        {pair.left, 1}, pair.mesh, pair.green, pair.blue, pair.blue},
            "Only removal and the valid override may advance the revision");
    Require(!scene.SetTransform(pair.left, Place(4)) &&
                !scene.SetMaterialColor(pair.green, {1, 1, 0, 1}) &&
                !scene.DestroyInstance(pair.left) && !scene.DestroyGeometry(pair.mesh) &&
                !scene.DestroyMaterial(pair.red) && !scene.DestroyMaterial(pair.green) &&
                !scene.DestroyMaterial(pair.blue),
            "Cannot edit or release shared resources");
    std::cout << "revision=" << edit->revision << " released=ok\n";
    return 0;
}
catch (const std::exception& error)
{
    std::cerr << error.what() << '\n';
    return 1;
}
