#include <origo/render/RenderScene.h>

int main()
{
    using namespace origo::render;
    auto result = RenderScene::Create({.instanceCapacity = 1,
                                       .geometryCapacity = 1,
                                       .materialCapacity = 1,
                                       .materialMapCapacity = 1});
    auto* scene = std::get_if<RenderScene>(&result);
    if (!scene)
    {
        return 1;
    }
    const auto material = scene->CreateMaterial({{1, 0, 0, 1}});
    const auto* id = std::get_if<MaterialId>(&material);
    if (!id || scene->DestroyMaterial(*id))
    {
        return 1;
    }
    const auto stale = scene->SetMaterialColor(*id, {0, 1, 0, 1});
    return stale && stale->kind == SceneErrorKind::StaleId ? 0 : 1;
}
