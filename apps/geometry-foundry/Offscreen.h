#pragma once

#include <origo/core/Require.h>
#include <origo/render/SceneSession.h>
#include <origo/rhi/Instance.h>

#include <nlohmann/json.hpp>

#include <chrono>
#include <bit>
#include <filesystem>
#include <iostream>
#include <source_location>

namespace origo::foundry
{
    using core::Require;
    using Json = nlohmann::json;
    namespace rg = rendergraph;
    namespace fs = std::filesystem;

    inline constexpr rhi::Extent2D kExtent{64, 64};
    inline constexpr auto kTimeout = std::chrono::seconds(15);
    inline constexpr uint32_t kSections = 6;
    inline constexpr uint32_t kFace = 1; // Q's -X face points towards the camera.
    inline constexpr uint32_t kBurst = 1024;

    inline constexpr uint32_t kCubes = 2;
    inline constexpr uint32_t kDispatchCubes = 10;
    inline constexpr uint32_t kDispatchMaps = (kDispatchCubes + 1) * kSections;

    struct Plan
    {
        std::string name;
        fs::path recipe;
        fs::path destination;
        bool observe;
        size_t workGroups;
        bool output;
        render::GeometryWorkInspection inspection = render::GeometryWorkInspection::Detailed;
        std::optional<uint32_t> workCapacity{};
        std::optional<uint64_t> pairBudget{};
        std::optional<render::SceneMeshRequest> mesh{};

        bool NeedsDetailedShaders() const
        {
            // Legacy observations load the complete Work set.
            return observe && (!mesh || inspection == render::GeometryWorkInspection::Detailed);
        }

        bool IsPressure() const
        {
            return name == "two-cubes" || name == "uneven" || name == "empty" ||
                   name == "disabled" || name == "outside" || name == "ten-cubes";
        }

        uint32_t PressureSlots() const { return name == "ten-cubes" ? kDispatchCubes : kCubes; }
        uint32_t PressureMaps() const
        {
            // Leave six mappings free to vary list capacity across a 64-thread boundary.
            return name == "ten-cubes" ? kDispatchMaps : kCubes * kSections;
        }
    };

    template <typename T, typename... E>
    T Take(std::variant<T, E...> result,
           std::source_location where = std::source_location::current())
    {
        if (result.index() == 0)
        {
            return std::get<0>(std::move(result));
        }
        if constexpr ((std::is_same_v<E, rhi::RhiError> || ...))
        {
            if (auto* error = std::get_if<rhi::RhiError>(&result))
            {
                throw std::runtime_error(rhi::FormatError(*error));
            }
        }
        throw std::runtime_error(std::string(where.function_name()) + " line " +
                                 std::to_string(where.line()) + " error index " +
                                 std::to_string(result.index()));
    }

    // Never unwind through a list or lease whose ownership is unresolved.
    [[noreturn]] inline void StopPending(const char* message)
    {
        std::cerr << message << '\n';
        std::_Exit(EXIT_FAILURE);
    }

    void Complete(rhi::Queue& queue, rhi::SyncPoint point);
    void ReplayOffscreen(const Plan& plan, rhi::Device& device,
                         const render::SceneShaderArtifacts& shaders);
}
