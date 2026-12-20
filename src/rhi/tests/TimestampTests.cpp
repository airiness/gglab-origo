#include "TestExitCode.h"

#include <origo/core/Require.h>
#include <origo/rhi/Instance.h>
#include <origo/rhi/test/ResultTestSupport.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <string_view>

namespace
{
    using namespace origo::rhi;
    using namespace origo::rhi::tests;
    using origo::core::Require;
    using Clock = std::chrono::steady_clock;

    constexpr uint64_t kWaitTimeoutNs = 5'000'000'000;
    constexpr uint32_t kCopies = 256;
    constexpr uint32_t kBytes = 256;
    constexpr uint32_t kCapacity = kCopies + 2;
    constexpr AccessScope kCopyRead{PipelineStage::Copy, Access::CopyRead};
    constexpr AccessScope kCopyWrite{PipelineStage::Copy, Access::CopyWrite};

    uint64_t Elapsed(Clock::time_point start)
    {
        return static_cast<uint64_t>(
            std::chrono::ceil<std::chrono::nanoseconds>(Clock::now() - start).count());
    }

    void Wait(Queue& queue, SyncPoint point)
    {
        Require(queue.Owns(point) &&
                    Take(queue.Wait(point, kWaitTimeoutNs)) == CompletionStatus::Completed,
                "timestamp submission did not complete");
    }

    double Period(const TimestampCapabilities& clock)
    {
        return clock.stage == TimestampStage::AllCommands
                   ? clock.nanosecondsPerTick
                   : 1e9 / static_cast<double>(clock.ticksPerSecond);
    }

    TimestampDelta Delta(const TimestampCapabilities& clock, TimestampRecording id,
                         std::span<const uint64_t> ticks, uint32_t from, uint32_t to,
                         uint64_t bound)
    {
        auto result = MeasureTimestamps(clock, {id, from, ticks[from]}, {id, to, ticks[to]}, bound);
        Require(std::holds_alternative<TimestampDelta>(result),
                "ambiguous or invalid timestamp interval");
        return std::get<TimestampDelta>(result);
    }

    void CheckPages(Device& device, Queue& queue, const TimestampCapabilities& clock)
    {
        auto first = Take(device.CreateTimestampPage(queue, kCapacity));
        auto second = Take(device.CreateTimestampPage(queue, kCapacity));
        auto record = [&](TimestampPage& page, uint32_t count, bool cancel)
        {
            auto list = Take(queue.Begin());
            const auto id = Take(list.BeginTimestamps(page, count));
            for (uint32_t i = 0; i < count; ++i)
            {
                Check(list.WriteTimestamp(id, i));
            }
            Check(list.EndTimestamps(id));
            if (cancel)
            {
                Require(!Take(queue.Cancel(std::move(list))), "cancellation signalled a point");
                return std::pair{id, std::optional<SyncPoint>{}};
            }
            return std::pair{id, std::optional{Take(queue.Submit(std::move(list)))}};
        };
        const auto cancelled = record(first, 2, true).first;
        uint64_t lastPoint = 0;
        for (uint32_t pass = 0; pass < 8; ++pass)
        {
            const auto start = Clock::now();
            const auto [a, one] = record(first, pass % 2 == 0 ? 2u : kCapacity, false);
            const auto [b, two] = record(second, pass % 2 == 0 ? 9u : 2u, false);
            Require(a.generation == pass + 2 && b.generation == pass + 1 &&
                        one->GetValue() > lastPoint && two->GetValue() > one->GetValue(),
                    "wrong generation or queue point");
            lastPoint = two->GetValue();
            Wait(queue, *two);
            const auto bound = Elapsed(start);
            std::array<uint64_t, kCapacity> raw{};
            Require(std::holds_alternative<RhiError>(
                        queue.TryReadTimestamps(first, cancelled, *one, std::span(raw).first(2))),
                    "cancelled recording accepted");
            auto check = [&](TimestampPage& page, TimestampRecording id, SyncPoint point)
            {
                auto ticks = std::span(raw).first(id.count);
                Require(Take(queue.TryReadTimestamps(page, id, point, ticks)) ==
                            CompletionStatus::Completed,
                        "queue completion must cover the submitted prefix");
                uint64_t sum = 0;
                for (uint32_t i = 1; i < id.count; ++i)
                {
                    const auto d = Delta(clock, id, ticks, i - 1, i, bound);
                    Require(d.ticks <= UINT64_MAX - sum, "nonmonotonic adjacent timestamps");
                    sum += d.ticks;
                }
                const auto full = Delta(clock, id, ticks, 0, id.count - 1, bound);
                Require(full.ticks == sum &&
                            full.nanoseconds <= static_cast<double>(bound) + Period(clock),
                        "adjacent intervals disagree with the submitted range");
                std::cout << "page," << id.page << ',' << id.generation << ',' << point.GetValue()
                          << ',' << id.count << ',' << ticks.front() << ',' << ticks.back() << ','
                          << full.ticks << ',' << bound << '\n';
            };
            check(second, b, *two);
            check(first, a, *one);
        }
    }

    enum class Placement
    {
        Off,
        Cluster,
        Spread
    };

    struct Mode
    {
        Placement placement;
        uint32_t inner;
    };

    class Workload
    {
        static constexpr uint32_t kSize = kCopies * kBytes;

    public:
        explicit Workload(Device& device)
            : m_Device(device), m_Queue(device.GetGraphicsQueue()),
              m_Clock(Take(m_Queue.GetTimestampCapabilities())),
              m_Page(Take(device.CreateTimestampPage(m_Queue, kCapacity))),
              m_Upload(Take(
                  device.CreateBuffer({2 * kSize, MemoryUsage::Upload, BufferUsage::CopySource}))),
              m_Target(Take(
                  device.CreateBuffer({kSize, MemoryUsage::GpuOnly,
                                       BufferUsage::CopySource | BufferUsage::CopyDestination}))),
              m_Readback(Take(device.CreateReadbackBuffer(kSize)))
        {
            // Distinguish every copy and byte. The other half poisons old results between batches.
            std::array<std::byte, kSize> poison{};
            for (size_t i = 0; i < m_Expected.size(); ++i)
            {
                m_Expected[i] = static_cast<std::byte>((i + i / kBytes) & UINT8_MAX);
                poison[i] = ~m_Expected[i];
            }
            Check(device.WriteBuffer(m_Upload.GetHandle(), 0, m_Expected));
            Check(device.WriteBuffer(m_Upload.GetHandle(), kSize, poison));
        }

        TimestampDelta Execute(Mode mode, bool checkAll)
        {
            auto list = Take(m_Queue.Begin());
            const bool timed = mode.placement != Placement::Off;
            TimestampRecording id{};
            uint32_t next = 0;
            auto mark = [&] { Check(list.WriteTimestamp(id, next++)); };
            if (timed)
            {
                id = Take(list.BeginTimestamps(m_Page, mode.inner + 2));
                mark();
                if (mode.placement == Placement::Cluster)
                {
                    for (uint32_t i = 0; i < mode.inner; ++i)
                    {
                        mark();
                    }
                }
            }
            for (uint32_t i = 0; i < kCopies; ++i)
            {
                const auto offset = i * kBytes;
                Check(list.CopyBuffer(m_Upload.GetHandle(), m_Target.GetHandle(),
                                      {offset, offset, kBytes}));
                if (mode.placement == Placement::Spread && mode.inner &&
                    (i + 1) % (kCopies / mode.inner) == 0)
                {
                    mark();
                }
            }
            Check(list.Barrier(m_Target.GetHandle(), kCopyWrite, kCopyWrite));
            if (timed)
            {
                mark();
                Require(next == id.count, "wrong timestamp density");
                Check(list.EndTimestamps(id));
            }
            const auto start = Clock::now();
            const auto point = Take(m_Queue.Submit(std::move(list)));
            Wait(m_Queue, point);
            const auto bound = Elapsed(start);
            if (!timed)
            {
                return {};
            }
            auto ticks = std::span(m_Ticks).first(id.count);
            Require(Take(m_Queue.TryReadTimestamps(m_Page, id, point, ticks)) ==
                        CompletionStatus::Completed,
                    "missing submitted timestamps");
            const auto full = Delta(m_Clock, id, ticks, 0, id.count - 1, bound);
            Require(full.nanoseconds <= static_cast<double>(bound) + Period(m_Clock),
                    "GPU interval exceeds submission bound");
            if (checkAll)
            {
                uint64_t sum = 0;
                for (uint32_t i = 1; i < id.count; ++i)
                {
                    const auto part = Delta(m_Clock, id, ticks, i - 1, i, bound);
                    Require(part.ticks <= full.ticks - sum, "out of order timestamp");
                    sum += part.ticks;
                }
                Require(sum == full.ticks, "wrong full range");
            }
            return full;
        }

        // Verify all 256 disjoint destination ranges outside the measured loop.
        void Verify()
        {
            auto list = Take(m_Queue.Begin());
            const auto target = m_Target.GetHandle();
            const auto buffer = m_Readback.GetHandle();
            Check(list.Barrier(target, kCopyWrite, kCopyRead));
            const auto copy = Take(list.CopyBufferToReadback(target, buffer, {0, 0, kSize}));
            Check(list.Barrier(buffer, kCopyWrite, {PipelineStage::Host, Access::HostRead}));
            Check(list.Barrier(target, kCopyRead, kCopyWrite));
            Check(list.CopyBuffer(m_Upload.GetHandle(), target, {kSize, 0, kSize}));
            Check(list.Barrier(target, kCopyWrite, kCopyWrite));
            Wait(m_Queue, Take(m_Queue.Submit(std::move(list))));
            auto mapped = Take(m_Device.MapReadback(buffer, copy));
            Require(std::ranges::equal(mapped.GetBytes(), m_Expected), "copy workload changed");
        }

    private:
        Device& m_Device;
        Queue& m_Queue;
        TimestampCapabilities m_Clock;
        TimestampPage m_Page;
        OwnedBuffer m_Upload;
        OwnedBuffer m_Target;
        OwnedBuffer m_Readback;
        std::array<std::byte, kSize> m_Expected{};
        std::array<uint64_t, kCapacity> m_Ticks{};
    };
    constexpr std::array<uint32_t, 6> kDensities{0, 2, 8, 32, 128, 256};

    const char* Name(Placement p)
    {
        return p == Placement::Off ? "off" : p == Placement::Cluster ? "cluster" : "spread";
    }

    void CheckWork(Workload& work)
    {
        static_cast<void>(work.Execute({Placement::Off, 0}, false));
        work.Verify();
        for (const auto placement : {Placement::Cluster, Placement::Spread})
        {
            for (const auto inner : kDensities)
            {
                const auto delta = work.Execute({placement, inner}, true);
                work.Verify();
                std::cout << "work," << Name(placement) << ',' << inner << ',' << inner + 2 << ','
                          << delta.ticks << ',' << delta.nanoseconds << '\n';
            }
        }
    }

    // The outer clock also measures reset, command recording, resolve, wait and host collection.
    // Every trial drains before the next. Store observations and print after the timed loop.
    void Benchmark(Workload& work, unsigned block)
    {
        constexpr size_t warmup = 120;
        constexpr size_t samples = 300;
        std::array<uint64_t, samples> ticks{};
        for (size_t i = 0; i < warmup; ++i)
        {
            static_cast<void>(work.Execute({Placement::Spread, kCopies}, false));
        }
        work.Verify();
        constexpr size_t cases = kDensities.size() * 2 + 1;
        constexpr size_t rotation = 5; // Coprime with the case count to vary the starting density.
        for (size_t index = 0; index < cases; ++index)
        {
            const auto group = (index + block * rotation) % cases;
            const Mode off{Placement::Off, 0};
            const Mode candidate = group == 0 ? off
                                              : Mode{group <= kDensities.size() ? Placement::Cluster
                                                                                : Placement::Spread,
                                                     kDensities[(group - 1) % kDensities.size()]};
            for (unsigned phase = 0; phase < 4; ++phase)
            {
                const bool useB = (phase == 1 || phase == 2) != ((block + group) % 2 != 0);
                const auto mode = useB ? candidate : off;
                const auto start = Clock::now();
                for (auto& value : ticks)
                {
                    value = work.Execute(mode, false).ticks;
                }
                const auto elapsed = Elapsed(start);
                work.Verify();
                std::cout << "batch," << block << ',' << Name(candidate.placement) << ','
                          << candidate.inner << ',' << phase << ',' << (useB ? "B" : "A") << ','
                          << Name(mode.placement) << ',' << elapsed << ',' << samples;
                if (mode.placement != Placement::Off)
                {
                    for (auto tick : ticks)
                    {
                        std::cout << ',' << tick;
                    }
                }
                std::cout << '\n';
            }
        }
    }
}

int main(int argc, char** argv)
{
    try
    {
        InstanceDesc desc;
        std::optional<AdapterRequest> request;
        std::optional<unsigned> block;
        Require(argc >= 2, "expected vulkan or d3d12");
        const std::string_view backend = argv[1];
        Require(backend == "vulkan" || backend == "d3d12", "unknown backend");
        desc.backend = backend == "vulkan" ? BackendKind::Vulkan : BackendKind::D3D12;
        for (int i = 2; i < argc; ++i)
        {
            const std::string_view option = argv[i];
            if (option == "--adapter" && i + 1 < argc)
            {
                request = ParseAdapterRequest(argv[++i]);
                Require(request.has_value(), "bad adapter identity");
            }
            else if (option == "--benchmark" && i + 1 < argc)
            {
                const std::string_view number = argv[++i];
                Require(number.size() == 1 && number[0] >= '0' && number[0] <= '2',
                        "expected block 0, 1 or 2");
                block = static_cast<unsigned>(number[0] - '0');
            }
            else
            {
                throw std::runtime_error("unexpected timestamp argument");
            }
        }
        auto instance = Take(Instance::Create(desc));
        auto selection = SelectAdapters(Take(instance.EnumerateAdapters()), request);
        for (auto index : selection.attempts)
        {
            auto& candidate = selection.candidates[index];
            auto created = instance.CreateDevice(candidate.id, {});
            if (std::holds_alternative<AdapterRejection>(created))
            {
                continue;
            }
            auto device = Take(std::move(created));
            auto& queue = device.GetGraphicsQueue();
            const auto& adapter = device.GetAdapterInfo();
            const auto clock = Take(queue.GetTimestampCapabilities());
            std::cout << std::setprecision(17) << "device," << backend << ','
                      << (adapter.deviceLuid ? "luid:" + FormatAdapterLuid(*adapter.deviceLuid)
                                             : "none")
                      << ','
                      << (adapter.deviceUuid ? FormatAdapterUuid(*adapter.deviceUuid) : "none")
                      << ',' << adapter.name << '\n';
            for (const auto& detail : adapter.backendDetails)
            {
                std::cout << "detail," << detail.key << ',' << detail.value << '\n';
            }
            std::cout << "clock," << clock.domain << ',' << clock.validBits << ','
                      << clock.nanosecondsPerTick << ',' << clock.ticksPerSecond << ','
                      << clock.maxCount << ','
                      << (clock.stage == TimestampStage::AllCommands ? "all-commands"
                                                                     : "end-of-pipe")
                      << '\n';
            if (clock.Support() != TimestampSupport::Supported)
            {
                std::cout << "timestamps unsupported: "
                          << (clock.validBits ? "invalid clock" : "no valid bits") << '\n';
                Check(std::move(device).Shutdown());
                return static_cast<int>(ExitCode::NoAdapter);
            }
            Require(clock.maxCount >= kCapacity, "timestamp density exceeds capacity");
            if (!block)
            {
                CheckPages(device, queue, clock);
            }
            {
                Workload work(device);
                if (block)
                {
                    Benchmark(work, *block);
                }
                else
                {
                    CheckWork(work);
                }
            }
            Check(std::move(device).Shutdown());
            std::cout << "passed\n";
            return 0;
        }
        std::cerr << DescribeSelectionFailure(selection, "timestamp device").message << '\n';
        return static_cast<int>(ExitCode::NoAdapter);
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
