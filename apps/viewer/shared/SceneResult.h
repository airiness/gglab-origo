#pragma once

#include <origo/render/RenderScene.h>

#include <format>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>

namespace origo::viewer
{
    inline std::string FormatError(const render::SceneError& error)
    {
        auto text = std::format("{}: {} (scene error {})", error.operation, error.field,
                                static_cast<int>(error.kind));
        if (const auto* instance = std::get_if<render::InstanceId>(&error.object))
        {
            text += std::format(" [instance {}:{}:{}]", instance->GetSceneId(), instance->GetSlot(),
                                instance->GetGeneration());
        }
        return text;
    }

    template <typename T> T TakeScene(std::variant<T, render::SceneError> result)
    {
        if (const auto* error = std::get_if<render::SceneError>(&result))
        {
            throw std::runtime_error(FormatError(*error));
        }
        return std::get<T>(std::move(result));
    }
}
