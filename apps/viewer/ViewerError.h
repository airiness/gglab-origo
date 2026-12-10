#pragma once

#include <origo/render/SceneSession.h>

#include <format>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>

namespace origo::viewer
{
    inline std::string Describe(const render::SceneError& error)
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

    inline std::string Describe(const rhi::RhiError& error)
    {
        return std::format("{}: {}", error.operation, error.message);
    }

    inline std::string Describe(const rendergraph::GraphDiagnostic& error)
    {
        return std::format("graph diagnostic {} (layer {})", static_cast<int>(error.code),
                           static_cast<int>(error.layer));
    }

    inline std::string Describe(const rendergraph::CaptureDiagnostic& error)
    {
        return std::format("capture diagnostic {} (request {})", static_cast<int>(error.code),
                           error.request);
    }

    inline std::string Describe(const render::SceneSessionError& error)
    {
        using Kind = render::SceneSessionErrorKind;
        const auto kind = error.kind == Kind::Retry                 ? "retry"
                          : error.kind == Kind::CancellationPending ? "cancellation pending"
                          : error.kind == Kind::InvalidWork         ? "invalid work"
                                                                    : "terminal";
        const auto cause =
            std::visit([](const auto& value) { return Describe(value); }, error.cause);
        const auto query = error.queryIndex ? std::format(" (probe {})", *error.queryIndex) : "";
        return std::format("{}: {}{}", kind, cause, query);
    }

    inline void Require(bool condition, const char* message)
    {
        if (!condition)
        {
            throw std::runtime_error(message);
        }
    }

    template <typename Value, typename... Errors> Value Take(std::variant<Value, Errors...> result)
    {
        return std::visit(
            [](auto&& value) -> Value
            {
                if constexpr (std::is_same_v<std::remove_cvref_t<decltype(value)>, Value>)
                {
                    return std::move(value);
                }
                else
                {
                    throw std::runtime_error(Describe(value));
                }
            },
            std::move(result));
    }
}
