#pragma once

#include "Pressure.h"

namespace origo::foundry
{
    enum class Experiment
    {
        Crossing,
        Slab,
        Precision,
        Cut
    };

    // Recorded controls, independent of the observer's pose and display history.
    struct SpatialPlan
    {
        Experiment recipe = Experiment::Crossing;
        int plane = 1;
        int shape = 0;
        double position = 3;
        int origin = 0;
        int microns = 10;
        int scalePercent = 100;
        int aspectPercent = 100;
        int degrees = 90;
        int nearPercent = 100;
        bool cull = true;
        int capacity = 14;
        Inspection mode = Inspection::Detailed;
        bool operator==(const SpatialPlan&) const = default;
    };

    constexpr std::array kOrigins{0., 1000., 100000., 1000000.};
    constexpr std::array kLengths{6u, 2u, 6u};
    constexpr uint32_t kSpatialMaps = kLengths[0] + kLengths[1] + kLengths[2];

    struct Body
    {
        render::GeometryId geometry;
        glm::vec3 low, high;
        bool enabled = false;
        glm::dmat4 ideal{1.};
        glm::mat4 matrix{1.f};
    };

    struct Faces
    {
        std::array<double, 5> maxima;
        std::array<double, 5> margin;
        bool containsCorner = false;
    };

    Faces Measure(const Body& body, const glm::dmat4& clip, bool ideal);

    struct Frustum
    {
        static LiveRecording Start();
        void Create(render::RenderScene& scene);
        void LoadPlan(const nlohmann::json& data, size_t count);
        nlohmann::json Schedule() const;
        void Controls(Storm& storm);
        void Sweep();
        void Prepare(Storm& storm, render::SceneViewRequest& request, nlohmann::json& edits);
        nlohmann::json Record(Storm& storm, const render::SceneViewReceipt& frame);
        void Deliver(Storm& storm, const render::GeometryWorkResult& work, bool closing);

        SpatialPlan plan;
        std::vector<SpatialPlan> frames;
        std::deque<SpatialPlan> scan;
        std::array<Body, 3> bodies;
        std::optional<WorkSample> sample;
        glm::dmat4 idealClip{1.};
        std::optional<glm::mat4> actualClip;
        uint32_t focus = 0;
        bool publish = true;
        bool moving = false;
        float azimuth = 0, tilt = 15, zoom = 1;
    };
}
