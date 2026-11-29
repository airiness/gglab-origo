#pragma once

#include "FakeBackend.h"

#include <algorithm>
#include <format>
#include <initializer_list>
#include <optional>
#include <ranges>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>

namespace origo::rhi::tests
{
    namespace rhi = origo::rhi;
    using fake::Operation;
    using rhi::CompletionStatus;
    using rhi::RhiErrorKind;

    constexpr uint64_t kWaitTimeoutNs = 1'000'000;

    // Each runner returns true if it ran the named contract.
    bool RunWindowContract(std::string_view name);
    bool RunResourceContract(std::string_view name);
    bool RunBindlessContract(std::string_view name);
    bool RunPipelineContract(std::string_view name);
    bool RunCommandRecordingContract(std::string_view name);

    inline void Require(bool condition, const std::string& message)
    {
        if (!condition)
        {
            throw std::runtime_error(message);
        }
    }

    [[noreturn]] inline void CheckError(const rhi::RhiError& error)
    {
        throw std::runtime_error(error.operation + ": " + error.message);
    }

    inline void Check(const std::optional<rhi::RhiError>& error)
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
        if (const auto* error = std::get_if<rhi::RhiError>(&result))
        {
            CheckError(*error);
        }
        throw std::runtime_error("unexpected RHI result");
    }

    inline rhi::Device CreateDevice(rhi::Instance& instance, const rhi::Surface* surface = nullptr,
                                    std::optional<rhi::BindlessDesc> bindless = {})
    {
        const auto candidates =
            Take(instance.EnumerateAdapters({.surface = surface, .bindless = bindless}));
        Require(candidates.size() == 1 && candidates.front().rejectionReasons.empty(),
                "the fake adapter is not usable");
        return Take(instance.CreateDevice(candidates.front().id,
                                          {.presentation = surface, .bindless = bindless}));
    }

    inline void RequireNoViolations(const fake::Gpu& gpu)
    {
        if (!gpu.violations.empty())
        {
            throw std::runtime_error("native rule broken: " + gpu.violations.front());
        }
    }

    inline void RequireClean(const fake::Gpu& gpu)
    {
        RequireNoViolations(gpu);
        const auto& live = gpu.live;
        Require(!live.instances && !live.devices && !live.storages && !live.textures &&
                    !live.buffers && !live.surfaces && !live.swapchains && !live.swapchainImages &&
                    !live.bindless && !live.descriptors && !live.pipelines,
                "native objects remained after teardown");
    }

    inline void RequireCalls(const fake::Gpu& gpu, Operation operation,
                             std::initializer_list<uint64_t> expected, const char* message)
    {
        const auto matches = [operation](const fake::Call& call)
        { return call.operation == operation; };
        auto values =
            gpu.calls | std::views::filter(matches) | std::views::transform(&fake::Call::value);
        Require(std::ranges::equal(values, expected), message);
    }

    inline void RequireError(const rhi::RhiError& actual, const rhi::RhiError& expected)
    {
        Require(actual.kind == expected.kind && actual.operation == expected.operation &&
                    actual.message == expected.message,
                std::format("expected {}: {}, got {}: {}", expected.operation, expected.message,
                            actual.operation, actual.message));
    }

    inline void RequireShutdownError(rhi::Device& device, rhi::RhiError expected,
                                     uint64_t submitted, uint64_t confirmed)
    {
        const auto error = std::move(device).Shutdown();
        Require(error.has_value(), "device shutdown did not report the fault");
        expected.message += std::format("; last submitted timeline {}, last confirmed timeline {}",
                                        submitted, confirmed);
        RequireError(*error, expected);
    }

}
