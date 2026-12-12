#pragma once

#include <origo/rhi/RhiError.h>

#include <optional>
#include <stdexcept>
#include <type_traits>
#include <utility>
#include <variant>

namespace origo::rhi::tests
{
    [[noreturn]] inline void CheckError(const RhiError& error)
    {
        throw std::runtime_error(FormatError(error));
    }

    inline void Check(const std::optional<RhiError>& error)
    {
        if (error)
        {
            CheckError(*error);
        }
    }

    template <typename Expected = void, typename First, typename... Results>
    auto Take(std::variant<First, Results...> result)
    {
        using Value = std::conditional_t<std::is_void_v<Expected>, First, Expected>;
        if (auto* value = std::get_if<Value>(&result))
        {
            return std::move(*value);
        }
        if (const auto* error = std::get_if<RhiError>(&result))
        {
            CheckError(*error);
        }
        throw std::runtime_error("unexpected RHI result");
    }
}
