#pragma once

#include <origo/math/Math.h>

#include <glm/gtc/quaternion.hpp>

#include <cstdint>
#include <map>
#include <span>
#include <unordered_map>
#include <variant>
#include <vector>

namespace origo::foundry
{
    using Tick = uint64_t;
    using ObjectId = uint64_t;

    enum class Shape
    {
        Plane,
        Cube,
        Sphere,
        Cylinder,
        Torus,
        Mixed
    };

    struct Start
    {
        uint32_t tickRate;
        uint32_t capacity;
        uint64_t seed;
        uint32_t candidateBudget; // Maximum generated per tick, independent of live capacity.
    };

    struct Payload
    {
        Shape shape = Shape::Cube;
        bool randomMaterial = false;
        Tick lifetime = 0;     // Zero disables age expiry.
        double size = 0.5;     // Uniform size of the unit mesh in metres.
        double radius = 0.25;  // Independent contact proxy in metres.
        double gravity = 9.81; // Downward acceleration in metres per second squared.
        glm::dvec3 origin{0, 1, 0};
        glm::dvec3 velocity{0};
        double spread = 0;
        double speedSpread = 0;
        double spin = 0; // Maximum absolute radians per second.
        bool randomYaw = true;
    };

    struct Burst
    {
        uint32_t count;
    };
    struct Rate
    {
        uint32_t perSecond;
    };
    struct Clear
    {
    };

    using EmitterAction = std::variant<Payload, Burst, Rate, Clear>;

    struct Event
    {
        Tick tick;
        uint64_t serial;
        uint32_t emitter;
        EmitterAction action;
    };

    struct CandidateKey
    {
        uint32_t emitter;
        uint64_t emission;
        uint32_t ordinal;

        bool operator==(const CandidateKey&) const = default;
    };

    struct Pose
    {
        glm::dvec3 position;
        glm::dquat orientation;
    };

    struct Object
    {
        ObjectId id;
        CandidateKey key;
        uint64_t configuration;
        Tick birth;
        Tick lifetime;
        Shape shape;
        uint32_t material;
        double size;
        double radius;
        double gravity;
        Pose initial;
        glm::dvec3 velocity;
        glm::dvec3 axis;
        double angularVelocity;
        Pose current;
    };

    enum class DeathReason
    {
        Clear,
        Contact,
        Lifetime
    };

    struct Death
    {
        ObjectId id;
        DeathReason reason;
        glm::dvec3 position;
    };

    struct Candidate
    {
        CandidateKey key;
        uint64_t configuration;
        ObjectId accepted; // Zero is a capacity rejection. IDs start at one.
    };

    struct Changes
    {
        std::vector<Death> deaths;
        std::vector<Candidate> candidates;
    };

    struct Emitter
    {
        Payload payload;
        uint64_t configuration = 0;
        uint64_t emissions = 0;
        uint32_t rate = 0;
        uint32_t remainder = 0;
    };

    // Internal state of one empty-start simulation. Only IDs survive a step.
    struct World
    {
        explicit World(Start start);

        Start start;
        Tick tick = 0;
        uint64_t lastEvent = 0;
        uint64_t births = 0;
        uint64_t deaths = 0;
        uint64_t rejected = 0;
        std::map<uint32_t, Emitter> emitters;
        std::vector<Object> active;
        std::unordered_map<ObjectId, size_t> indices;

        const Object* Find(ObjectId id) const;
        Changes Step(std::span<const Event> events);
    };

    void Validate(const Event& event);
}
