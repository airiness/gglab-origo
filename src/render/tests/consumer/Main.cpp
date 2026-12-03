#include <origo/render/RenderScene.h>

#include <iostream>
#include <limits>
#include <optional>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>

namespace
{
    using namespace origo::render;

    static_assert(!std::is_same_v<GeometryId, InstanceId>);
    static_assert(!std::is_same_v<GeometryId, MaterialId>);
    static_assert(!std::is_same_v<InstanceId, MaterialId>);

    bool Check(bool condition, std::string_view message)
    {
        if (!condition)
        {
            std::cerr << message << '\n';
        }
        return condition;
    }

    bool CheckIdError(const std::optional<SceneError>& error, SceneErrorKind kind, MaterialId id,
                      std::string_view message)
    {
        const auto* reportedId = error ? std::get_if<MaterialId>(&error->object) : nullptr;
        return Check(reportedId && *reportedId == id && error->kind == kind, message);
    }
}

int main()
{
    const auto invalidScene =
        RenderScene::Create({.instanceCapacity = 1, .geometryCapacity = 1, .materialCapacity = 1});
    const auto* invalidCapacity = std::get_if<SceneError>(&invalidScene);
    bool ok = Check(invalidCapacity && invalidCapacity->kind == SceneErrorKind::InvalidCapacity &&
                        invalidCapacity->field == "materialMapCapacity",
                    "A scene with zero material map capacity must be rejected");

    constexpr SceneDesc desc{.instanceCapacity = 2,
                             .geometryCapacity = 1,
                             .materialCapacity = 1,
                             .materialMapCapacity = 2};
    auto leftScene = RenderScene::Create(desc);
    auto rightScene = RenderScene::Create(desc);
    auto* left = std::get_if<RenderScene>(&leftScene);
    auto* right = std::get_if<RenderScene>(&rightScene);
    if (!Check(left && right, "Both scenes must be created"))
    {
        return 1;
    }

    constexpr MaterialDesc red{{1, 0, 0, 1}};
    constexpr MaterialDesc green{{0, 1, 0, 1}};
    const MaterialDesc invalidColor{{0, 0, 0, std::numeric_limits<float>::quiet_NaN()}};
    const auto invalidMaterial = left->CreateMaterial(invalidColor);
    const auto* colorError = std::get_if<SceneError>(&invalidMaterial);
    ok &= Check(colorError && colorError->kind == SceneErrorKind::NonFiniteColor,
                "A non-finite color must be rejected without consuming a slot");

    const auto leftMaterial = left->CreateMaterial(red);
    const auto rightMaterial = right->CreateMaterial(green);
    const auto* leftId = std::get_if<MaterialId>(&leftMaterial);
    const auto* rightId = std::get_if<MaterialId>(&rightMaterial);
    if (!Check(leftId && rightId, "Both materials must be created"))
    {
        return 1;
    }
    ok &= Check(leftId->GetSlot() == 0 && rightId->GetSlot() == 0 && leftId->GetGeneration() == 1 &&
                    rightId->GetGeneration() == 1 && leftId->GetSceneId() != rightId->GetSceneId(),
                "Equal slots and generations must retain distinct scene identities");

    const auto exhausted = left->CreateMaterial(green);
    const auto* capacityError = std::get_if<SceneError>(&exhausted);
    ok &= Check(capacityError && capacityError->kind == SceneErrorKind::OutOfCapacity,
                "Creation beyond material capacity must be rejected");

    ok &= CheckIdError(left->SetMaterialColor(*rightId, green.linearRgba),
                       SceneErrorKind::ForeignScene, *rightId, "Cross-scene color edit must fail");
    ok &= CheckIdError(right->DestroyMaterial(*leftId), SceneErrorKind::ForeignScene, *leftId,
                       "Cross-scene destruction must fail");
    ok &= CheckIdError(left->DestroyMaterial({}), SceneErrorKind::InvalidId, {},
                       "Default material ID must be rejected");
    ok &= CheckIdError(left->SetMaterialColor(*leftId, invalidColor.linearRgba),
                       SceneErrorKind::NonFiniteColor, *leftId, "Non-finite color edit must fail");

    auto movedLeft = std::move(*left);
    ok &= CheckIdError(left->DestroyMaterial(*leftId), SceneErrorKind::InvalidScene, *leftId,
                       "A moved-from scene must reject edits");
    ok &= Check(!movedLeft.SetMaterialColor(*leftId, green.linearRgba), "Own material must update");
    ok &= Check(!movedLeft.DestroyMaterial(*leftId), "Own material must be destroyed");
    ok &= CheckIdError(movedLeft.SetMaterialColor(*leftId, red.linearRgba), SceneErrorKind::StaleId,
                       *leftId, "A deleted material ID must not update");
    ok &= CheckIdError(movedLeft.DestroyMaterial(*leftId), SceneErrorKind::StaleId, *leftId,
                       "A deleted material ID must not be destroyed twice");
    ok &= Check(!right->SetMaterialColor(*rightId, red.linearRgba),
                "The other scene's material must remain editable");
    ok &= Check(!right->DestroyMaterial(*rightId), "The other scene's material must be destroyed");
    return ok ? 0 : 1;
}
