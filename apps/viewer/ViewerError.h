#pragma once

#include <origo/render/SceneSession.h>
#include <origo/rhi/RhiError.h>

#include <format>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>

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

    inline void CheckObservations(const render::ScenePublishReceipt& receipt)
    {
        if (receipt.observationDiagnostic)
        {
            throw std::runtime_error(std::format("scene submission {}: {}", receipt.sequence,
                                                 FormatError(*receipt.observationDiagnostic)));
        }
    }

    inline std::string FormatError(const rendergraph::GraphDiagnostic& error)
    {
        return std::format("graph diagnostic {} (layer {})", static_cast<int>(error.code),
                           static_cast<int>(error.layer));
    }

    inline std::string FormatError(const rendergraph::CaptureDiagnostic& error)
    {
        return std::format("capture diagnostic {} (request {})", static_cast<int>(error.code),
                           error.request);
    }

    inline std::string FormatError(const render::SceneDescriptorCapacityError& error)
    {
        return std::format("scene needs {} resource descriptors (capacity {})", error.required,
                           error.capacity);
    }

    inline std::string FormatError(const render::GeometryWorkError& error)
    {
        const auto item = error.itemIndex ? std::format("[{}]", *error.itemIndex) : "";
        return std::format("{}{}: {} is {} (expected {})", error.resource, item, error.field,
                           error.actual, error.expected);
    }

    inline std::string FormatError(const render::GeometryWorkBudgetError& error)
    {
        return std::format(
            "work observation needs {} bytes in {} groups (capacity {} bytes, {} groups)",
            error.requiredBytes, error.requiredGroups, error.capacity.maxOutstandingBytes,
            error.capacity.maxOutstandingGroups);
    }

    inline std::string FormatError(const render::SceneResidencyError& error)
    {
        return std::format("geometry {}:{} needs {} bytes (reason {}, capacity {}, free {}, "
                           "largest {}, retiring {})",
                           error.geometry.GetSlot(), error.geometry.GetGeneration(),
                           error.requiredBlockBytes, static_cast<int>(error.reason),
                           error.before.blockCapacityBytes, error.before.freeBytes,
                           error.before.largestFreeBytes, error.before.retiringBytes);
    }

    inline std::string FormatError(const render::SceneSessionError& error)
    {
        using Kind = render::SceneSessionErrorKind;
        const auto kind = error.kind == Kind::Retry                 ? "retry"
                          : error.kind == Kind::CancellationPending ? "cancellation pending"
                          : error.kind == Kind::InvalidWork         ? "invalid work"
                                                                    : "terminal";
        const auto cause =
            std::visit([](const auto& value) { return FormatError(value); }, error.cause);
        const auto query = error.queryIndex ? std::format(" (probe {})", *error.queryIndex) : "";
        return std::format("{}: {}{}", kind, cause, query);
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
                    throw std::runtime_error(FormatError(value));
                }
            },
            std::move(result));
    }
}
