#pragma once

#include "Replay.h"
#include "Pressure.h"
#include "Frustum.h"
#include "Study.h"

#include <origo/app/ImGuiSession.h>
#include <origo/app/Window.h>
#include <origo/app/WindowSubmission.h>
#include <origo/geometry-foundry/Run.h>
#include <origo/core/Require.h>
#include <origo/geometry/ProceduralGeometry.h>
#include <origo/render/SceneSession.h>
#include <origo/rhi/Instance.h>
#include <origo/rhi/Swapchain.h>

#include <nlohmann/json.hpp>

#include <array>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <source_location>
#include <span>
#include <sstream>
#include <vector>

namespace origo::foundry
{
    namespace fs = std::filesystem;
    using Json = nlohmann::json;
    using Clock = std::chrono::steady_clock;
    using core::Require;

    template <typename T, typename... E>
    T Check(std::variant<T, E...> result,
            std::source_location where = std::source_location::current())
    {
        if (result.index() == 0)
        {
            return std::get<0>(std::move(result));
        }
        if constexpr ((std::is_same_v<E, rhi::RhiError> || ...))
        {
            if (auto* e = std::get_if<rhi::RhiError>(&result))
            {
                throw std::runtime_error(rhi::FormatError(*e));
            }
        }
        throw std::runtime_error(std::string(where.function_name()) + " line " +
                                 std::to_string(where.line()) + " failed");
    }

    struct Launch
    {
        fs::path replay;
        fs::path output;
        bool paused = false;
        bool diagnostics = false;
        bool observe = true;
        bool exitAtEnd = false;
        bool hideControls = false;
        bool pressure = false;
        bool frustum = false;
        bool study = false;
        bool rain = false;
        bool allowGap = false;
        bool afterRemoval = false;
        bool share = false;
        bool restricted = false;
        Json previous;
        uint32_t capacity = 6;
        uint64_t budget = kPairBudget;
        bool mesh = false;
        bool offscreen = false;
    };

    struct Binding
    {
        render::InstanceId instance;
        render::GeometryId geometry;
        glm::mat4 transform;
        uint64_t first;
    };

    struct Selection
    {
        ObjectId id;
        CandidateKey candidate;
        Tick birth;
        Tick picked;
        Binding binding;
        uint32_t section;
        glm::vec3 hit;
        std::optional<Tick> death;
    };

    class StormScene
    {
    public:
        explicit StormScene(uint32_t capacity, bool pressure, Frustum* frustum,
                            uint32_t overrideSection = 1);
        void BindSecond(bool uneven, uint64_t sequence, Json& edits);
        render::RenderScene scene;
        std::map<ObjectId, Binding> active;
        std::optional<Selection> selected;
        std::optional<Selection> bookmark;
        std::optional<render::SceneBindingInputs> inputs;
        bool stale = false;
        void Apply(const World& world, uint64_t sequence, Json& edits);
        void Pick(const World& world, glm::vec3 origin, glm::vec3 direction);
        std::optional<render::SceneSection> Inspect() const;
        void Published(const render::ScenePublishReceipt& receipt);

    private:
        uint32_t m_OverrideSection;
        std::optional<render::MaterialId> m_Override;
        std::array<geometry::ProceduralGeometry, 5> m_Meshes;
        std::array<std::array<render::GeometryId, 4>, 5> m_Geometry;
    };

    std::string Digest(std::span<std::byte> bytes);

    struct Storm
    {
        explicit Storm(const Launch& options);
        const World& State() const { return live ? live->GetWorld() : replay->GetWorld(); }
        void Queue(const Intent& intent);
        void Advance();
        bool InViewport(glm::ivec2 point) const;
        void SetView(rhi::Extent2D size);
        void Frame(app::ImGuiSession& ui, rhi::Extent2D size);
        void Collect(render::SceneSession& session, bool closing);
        void SavePrefix(const fs::path& path) const;
        void SaveRequested();
        void Log(const Json& item);
        void Draw(app::Window& window, rhi::Device& device, rhi::Swapchain& chain,
                  app::ImGuiSession& ui, render::SceneSession& session);
        bool WindowFrame(rhi::Device& device, render::SceneSession& session,
                         app::WindowSubmission& output, const rhi::SwapchainInfo& info,
                         app::ImGuiSession* ui);
        bool DrawFrame(rhi::Device& device, render::SceneSession& session,
                       app::WindowSubmission* output, const rhi::SwapchainInfo* swap,
                       app::ImGuiSession* ui);
        void WritePressure(rhi::Device& device, render::SceneSession& session,
                           render::SceneViewReceipt& frame,
                           rendergraph::ExecutionObservation& trace, rhi::Extent2D size);
        void ReplayPressure(rhi::Device& device, render::SceneSession& session);
        void Seal(bool cancelled);
        std::optional<Launch> next;
        std::unique_ptr<Study> study;
        std::optional<Pressure> pressure;
        std::unique_ptr<Frustum> frustum;
        Launch options;
        uint64_t run;
        rendergraph::ExecutionIds ids{run};
        uint32_t indirectDraws = 0;
        std::optional<LiveRecording> live;
        std::optional<Replay> replay;
        std::unique_ptr<StormScene> stage;
        std::ofstream journal;
        std::ofstream checkpoints;
        std::vector<Tick> plan;
        uint64_t planned = 0;
        std::vector<Tick> targets;
        std::vector<std::array<uint32_t, 2>> extents;
        bool paused = false;
        bool step = false;
        bool pending = false;
        bool inspect = false;
        std::optional<glm::ivec2> press;
        struct Click
        {
            glm::ivec2 down;
            glm::ivec2 up;
        };
        std::vector<Click> clicks;
        bool save = false;
        uint64_t absentWork = 0;
        bool resetClock = true;
        bool end = false;
        int burst = 256;
        int rate = 240;
        int shape = static_cast<int>(Shape::Mixed);
        float speed = 12;
        float spread = 2;
        glm::dvec3 origin{0, 0.5, 0};
        render::SceneViewDesc view;
        Clock::time_point last{};
        double credit = 0;
        double discarded = 0;
        uint64_t sequence = 0;
        uint64_t consumed = 0;
        uint64_t drawn = 0;
        uint64_t uploaded = 0;
        uint64_t peak = 0;
        uint64_t workSequence = 0;
        std::optional<Tick> lastEmission;
        std::optional<Tick> drained;
        std::optional<uint64_t> recovery;
        std::string notice;
        std::optional<rhi::SyncPoint> outputPoint;
    };

    void RunSession(Storm& storm, rhi::Device& device, const fs::path& root, app::RunResult& result,
                    const std::function<void(render::SceneSession&)>& body);
}
