#include "Replay.h"

#include <origo/core/Require.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <fstream>
#include <iomanip>
#include <istream>
#include <limits>
#include <ostream>
#include <string>
#include <string_view>
#include <utility>

namespace origo::foundry
{
    namespace
    {
        using core::Require;
        constexpr std::string_view kVersion = "foundry-cpu-1";
        constexpr std::array<std::string_view, 6> kShapes{"plane",    "cube",  "sphere",
                                                          "cylinder", "torus", "mixed"};

        template <typename T> T Read(std::istream& input)
        {
            std::string token;
            Require(static_cast<bool>(input >> token), "Incomplete recording");
            T value{};
            const auto end = token.data() + token.size();
            const auto [last, error] = std::from_chars(token.data(), end, value);
            Require(error == std::errc{} && last == end, "Invalid numeric field");
            return value;
        }

        glm::dvec3 ReadVector(std::istream& input)
        {
            return {Read<double>(input), Read<double>(input), Read<double>(input)};
        }

        EmitterAction ReadAction(std::istream& input)
        {
            std::string action;
            input >> action;
            if (action == "configure" || action == "configure-aligned")
            {
                Payload p;
                p.randomYaw = action == "configure";
                std::string shape;
                input >> shape;
                const auto it = std::ranges::find(kShapes, shape);
                Require(it != kShapes.end(), "Unknown shape");
                p.shape = static_cast<Shape>(it - kShapes.begin());
                const auto random = Read<unsigned>(input);
                Require(random <= 1, "Invalid material flag");
                p.randomMaterial = random != 0;
                p.lifetime = Read<Tick>(input);
                p.size = Read<double>(input);
                p.radius = Read<double>(input);
                p.gravity = Read<double>(input);
                p.origin = ReadVector(input);
                p.velocity = ReadVector(input);
                p.spread = Read<double>(input);
                p.speedSpread = Read<double>(input);
                p.spin = Read<double>(input);
                return p;
            }
            if (action == "burst")
            {
                return Burst{Read<uint32_t>(input)};
            }
            if (action == "rate")
            {
                return Rate{Read<uint32_t>(input)};
            }
            Require(action == "clear", "Unknown event");
            return Clear{};
        }

        std::ostream& operator<<(std::ostream& out, const glm::dvec3& v)
        {
            return out << v.x << ' ' << v.y << ' ' << v.z;
        }

        std::ostream& operator<<(std::ostream& out, const CandidateKey& key)
        {
            return out << key.emitter << '/' << key.emission << '/' << key.ordinal;
        }
    }

    void WriteIntent(std::ostream& out, const Intent& intent)
    {
        out << std::defaultfloat << std::dec
            << std::setprecision(std::numeric_limits<double>::max_digits10) << intent.emitter
            << ' ';
        if (const auto* p = std::get_if<Payload>(&intent.action))
        {
            out << (p->randomYaw ? "configure " : "configure-aligned ")
                << kShapes.at(static_cast<size_t>(p->shape)) << ' '
                << static_cast<int>(p->randomMaterial) << ' ' << p->lifetime << ' ' << p->size
                << ' ' << p->radius << ' ' << p->gravity << ' ' << p->origin << ' ' << p->velocity
                << ' ' << p->spread << ' ' << p->speedSpread << ' ' << p->spin;
        }
        else if (const auto* burst = std::get_if<Burst>(&intent.action))
        {
            out << "burst " << burst->count;
        }
        else if (const auto* rate = std::get_if<Rate>(&intent.action))
        {
            out << "rate " << rate->perSecond;
        }
        else
        {
            out << "clear";
        }
        out << '\n';
    }

    Recording::Recording(Start start, Tick end) : m_Start(start), m_End(end)
    {
        Require(start.tickRate && start.candidateBudget, "Missing tick rate or candidate budget");
        Require(end && end <= std::numeric_limits<uint32_t>::max(), "Invalid final tick");
    }

    void Recording::Record(Event event)
    {
        Validate(event);
        Require(event.tick <= m_End, "Event outside recording");
        Require(m_Events.empty() ||
                    (event.tick >= m_Events.back().tick && event.serial > m_Events.back().serial),
                "Out-of-order event");
        m_Events.push_back(event);
    }

    void Save(std::ostream& output, const Recording& recording)
    {
        const auto start = recording.GetStart();
        output << std::dec << kVersion << ' ' << start.tickRate << ' ' << start.capacity << ' '
               << start.seed << ' ' << start.candidateBudget << ' ' << recording.GetEnd() << ' '
               << recording.GetEvents().size() << '\n';
        for (const auto& event : recording.GetEvents())
        {
            output << event.tick << ' ' << event.serial << ' ';
            WriteIntent(output, {event.emitter, event.action});
        }
        Require(output.good(), "Could not write recording");
    }

    Start ReadStart(std::istream& input)
    {
        return {Read<uint32_t>(input), Read<uint32_t>(input), Read<uint64_t>(input),
                Read<uint32_t>(input)};
    }

    Intent ReadIntent(std::istream& input)
    {
        return {Read<uint32_t>(input), ReadAction(input)};
    }

    Recording Load(std::istream& input)
    {
        std::string version;
        input >> version;
        Require(version == kVersion, "Unknown recording version");
        const auto start = ReadStart(input);
        Recording result(start, Read<Tick>(input));
        const auto count = Read<uint64_t>(input);
        for (uint64_t i = 0; i < count; ++i)
        {
            const auto tick = Read<Tick>(input);
            const auto serial = Read<uint64_t>(input);
            const auto intent = ReadIntent(input);
            result.Record({tick, serial, intent.emitter, intent.action});
        }
        input >> std::ws;
        Require(input.eof() && !input.bad(), "Trailing data or read error");
        return result;
    }

    uint64_t LiveRecording::Commit(const Intent& intent)
    {
        Require(!m_Stopped, "Recording stopped");
        Require(m_World.tick < std::numeric_limits<uint32_t>::max(), "Simulation exhausted");
        const Event event{m_World.tick + 1, m_History.size() + 1, intent.emitter, intent.action};
        Validate(event);
        m_History.push_back(event);
        return event.serial;
    }

    std::optional<Changes> LiveRecording::Advance()
    {
        if (m_Paused || m_Stopped)
        {
            return std::nullopt;
        }
        return Step();
    }

    Changes LiveRecording::Step()
    {
        Require(!m_Stopped, "Recording stopped");
        // Live serials are dense. Only a successful step moves the consumed prefix.
        const auto consumed = static_cast<size_t>(m_World.lastEvent);
        return m_World.Step(std::span<const Event>(m_History).subspan(consumed));
    }

    Recording LiveRecording::Stop()
    {
        Require(!m_Stopped, "Recording stopped");
        Require(m_World.lastEvent == m_History.size(), "Unprocessed events on the next tick");
        Recording result(m_World.start, m_World.tick);
        for (const auto& event : m_History)
        {
            result.Record(event);
        }
        m_Stopped = true;
        return result;
    }

    Replay::Replay(Recording recording) : m_Input(std::move(recording)), m_World(m_Input.GetStart())
    {
    }

    std::optional<Changes> Replay::Advance()
    {
        if (m_Paused || IsComplete())
        {
            return std::nullopt;
        }
        return Step();
    }

    Changes Replay::Step()
    {
        Require(!IsComplete(), "End of recording");
        const auto pending = m_Input.GetEvents().subspan(m_Cursor);
        size_t count = 0;
        while (count < pending.size() && pending[count].tick == m_World.tick + 1)
        {
            ++count;
        }
        auto changes = m_World.Step(pending.first(count));
        m_Cursor += count;
        return changes;
    }

    void WriteCheckpoint(std::ostream& output, const World& world, const Changes& changes)
    {
        output << std::defaultfloat << std::dec
               << std::setprecision(std::numeric_limits<double>::max_digits10);
        const auto line = [&]() -> std::ostream& { return output << "tick " << world.tick << ' '; };
        line() << "event " << world.lastEvent << '\n';
        for (const auto& [source, emitter] : world.emitters)
        {
            line() << "emitter " << source << " config " << emitter.configuration << " emissions "
                   << emitter.emissions << " rate " << emitter.rate << " remainder "
                   << emitter.remainder << '\n';
        }
        constexpr std::array reasons{"clear", "contact", "lifetime"};
        for (const auto& death : changes.deaths)
        {
            line() << "death " << death.id << ' ' << reasons.at(static_cast<size_t>(death.reason))
                   << " position " << death.position << '\n';
        }
        for (const auto& result : changes.candidates)
        {
            line() << "candidate " << result.key << " config " << result.configuration;
            if (result.accepted)
            {
                output << " birth " << result.accepted;
            }
            else
            {
                output << " reject capacity";
            }
            output << '\n';
        }
        line() << "live " << world.active.size() << " births " << world.births << " deaths "
               << world.deaths << " rejected " << world.rejected << '\n';

        std::vector<const Object*> sorted;
        sorted.reserve(world.active.size());
        for (const auto& object : world.active)
        {
            sorted.push_back(&object);
        }
        std::ranges::sort(sorted, {}, &Object::id);
        for (const auto* object : sorted)
        {
            const auto& q = object->current.orientation;
            line() << "object " << object->id << " key " << object->key << " born " << object->birth
                   << " config " << object->configuration << " shape "
                   << kShapes.at(static_cast<size_t>(object->shape)) << " material "
                   << object->material << " size " << object->size << " radius " << object->radius
                   << " velocity " << object->velocity << " spin " << object->angularVelocity
                   << " position " << object->current.position << " rotation " << q.w << ' ' << q.x
                   << ' ' << q.y << ' ' << q.z << '\n';
        }
        Require(output.good(), "Could not write checkpoint");
    }

    void CompareFiles(const char* referencePath, const char* actualPath)
    {
        std::ifstream reference(referencePath, std::ios::binary);
        std::ifstream actual(actualPath, std::ios::binary);
        Require(reference && actual, "Missing comparison trace");
        Compare(reference, actual);
    }

    void Compare(std::istream& reference, std::istream& actual)
    {
        const auto readLine = [](std::istream& stream, std::string& text)
        {
            if (!std::getline(stream, text))
            {
                return false;
            }
            // Only strip CR when getline actually consumed an LF.
            if (!stream.eof() && !text.empty() && text.back() == '\r')
            {
                text.pop_back();
            }
            return true;
        };
        std::string left;
        std::string right;
        for (size_t line = 1;; ++line)
        {
            const bool expected = readLine(reference, left);
            const bool observed = readLine(actual, right);
            Require(!reference.bad() && !actual.bad(), "Trace read failed");
            if (!expected || !observed)
            {
                Require(expected == observed && reference.eof() && actual.eof(),
                        "Incomplete or extra trace records at line " + std::to_string(line));
                return;
            }
            if (left != right)
            {
                throw std::runtime_error("First difference at line " + std::to_string(line) +
                                         "\nreference " + left + "\nactual    " + right);
            }
        }
    }
}
