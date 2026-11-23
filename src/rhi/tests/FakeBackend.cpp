#include "FakeBackend.h"

#include <algorithm>
#include <array>
#include <format>
#include <limits>
#include <memory>
#include <span>
#include <stdexcept>
#include <utility>

namespace origo::rhi::fake
{
    namespace
    {
        constexpr Extent2D kMaxColorExtent{4096, 4096};
        constexpr uint64_t kMaxBufferSize = uint64_t{1} << 28;

        RhiError TakeError(Outcome outcome)
        {
            return std::get<RhiError>(std::move(outcome));
        }

        // A destroyed wrapper frees its native object unless its device was retained.
        void DestroyDeviceObject(Gpu& gpu, size_t& live, uint64_t lastUse, const char* kind)
        {
            if (gpu.retainDevice)
            {
                return;
            }
            if (gpu.InUse(lastUse))
            {
                gpu.RecordViolation(
                    std::format("destroyed a {} that submitted work still uses", kind));
            }
            --live;
        }

        // A native resource that recorded commands can name.
        class Resource
        {
        public:
            Resource(Gpu& gpu, size_t LiveObjects::* live, const char* kind)
                : m_Gpu(gpu), m_Live(live), m_Kind(kind), m_Id(gpu.nextResource++)
            {
                gpu.resourceUses[m_Id] = 0;
                ++(gpu.live.*live);
            }
            Resource(const Resource&) = delete;
            Resource& operator=(const Resource&) = delete;
            ~Resource()
            {
                const auto use = m_Gpu.resourceUses.find(m_Id);
                DestroyDeviceObject(m_Gpu, m_Gpu.live.*m_Live, use->second, m_Kind);
                m_Gpu.resourceUses.erase(use);
            }

            [[nodiscard]] Gpu& GetGpu() const { return m_Gpu; }
            [[nodiscard]] uint64_t GetId() const { return m_Id; }
            [[nodiscard]] uint64_t GetLastUse() const { return m_Gpu.resourceUses.at(m_Id); }

        private:
            Gpu& m_Gpu;
            size_t LiveObjects::* m_Live;
            const char* m_Kind;
            uint64_t m_Id;
        };

        struct Texture final : detail::TextureBackend
        {
            explicit Texture(Gpu& gpu) : resource(gpu, &LiveObjects::textures, "texture") {}

            Resource resource;
        };

        struct Buffer final : detail::BufferBackend
        {
            Buffer(Gpu& gpu, uint64_t size)
                : resource(gpu, &LiveObjects::buffers, "readback buffer"),
                  memory(static_cast<size_t>(size))
            {
            }

            std::variant<std::span<const std::byte>, RhiError> Map(uint64_t offset,
                                                                   size_t size) override
            {
                auto& gpu = resource.GetGpu();
                if (auto planned = gpu.Record(Operation::Map))
                {
                    return TakeError(std::move(*planned));
                }
                if (gpu.InUse(resource.GetLastUse()))
                {
                    gpu.RecordViolation("mapped a readback buffer that submitted work still uses");
                }
                if (offset > memory.size() || size > memory.size() - offset)
                {
                    gpu.RecordViolation("mapped past the end of a readback buffer");
                    return RhiError{"map readback", "the range exceeds the fake buffer"};
                }
                return std::span<const std::byte>(memory).subspan(static_cast<size_t>(offset),
                                                                  size);
            }
            void Unmap() override {}

            Resource resource;
            std::vector<std::byte> memory;
        };

        struct Commands final : detail::CommandStorage
        {
            enum class State
            {
                Initial,
                Recording,
                Executable
            };

            explicit Commands(Gpu& gpu) : gpu(gpu) { ++gpu.live.storages; }
            ~Commands() override
            {
                DestroyDeviceObject(gpu, gpu.live.storages, lastUse, "command storage");
            }

            std::optional<RhiError> Reset() override
            {
                if (auto planned = gpu.Record(Operation::Reset))
                {
                    return TakeError(std::move(*planned));
                }
                if (gpu.InUse(lastUse))
                {
                    gpu.RecordViolation("reset a command storage that submitted work still uses");
                }
                state = State::Initial;
                resources.clear();
                return {};
            }

            std::optional<RhiError> Begin() override
            {
                if (auto planned = gpu.Record(Operation::Begin))
                {
                    return TakeError(std::move(*planned));
                }
                Expect(State::Initial, "began a command storage that was not reset");
                state = State::Recording;
                return {};
            }

            std::optional<RhiError> End() override
            {
                if (auto planned = gpu.Record(Operation::End))
                {
                    return TakeError(std::move(*planned));
                }
                Expect(State::Recording, "ended a command storage that was not recording");
                state = State::Executable;
                return {};
            }

            void Barrier(detail::TextureBackend& texture, const TextureTransition&) override
            {
                Use(static_cast<Texture&>(texture).resource);
            }

            void Barrier(detail::BufferBackend& buffer, AccessScope, AccessScope) override
            {
                Use(static_cast<Buffer&>(buffer).resource);
            }

            void BeginClear(detail::TextureBackend& texture, const TextureDesc&,
                            const std::array<float, 4>&) override
            {
                Use(static_cast<Texture&>(texture).resource);
            }

            void EndClear() override { Expect(State::Recording, "recorded outside recording"); }

            void Copy(detail::TextureBackend& texture, const TextureDesc&,
                      detail::BufferBackend& buffer, BufferImageLayout) override
            {
                Use(static_cast<Texture&>(texture).resource);
                Use(static_cast<Buffer&>(buffer).resource);
            }

            void Expect(State expected, const char* violation)
            {
                if (state != expected)
                {
                    gpu.RecordViolation(violation);
                }
            }

            void Use(const Resource& resource)
            {
                Expect(State::Recording, "recorded outside recording");
                resources.push_back(resource.GetId());
            }

            Gpu& gpu;
            State state = State::Initial;
            // The resources the recorded commands name, by id.
            std::vector<uint64_t> resources;
            uint64_t lastUse = 0;
        };

        struct Queue final : detail::QueueBackend
        {
            explicit Queue(Gpu& gpu) : gpu(gpu) {}

            std::variant<std::unique_ptr<detail::CommandStorage>, RhiError> CreateStorage() override
            {
                if (auto planned = gpu.Record(Operation::CreateStorage))
                {
                    return TakeError(std::move(*planned));
                }
                return std::make_unique<Commands>(gpu);
            }

            std::variant<uint64_t, RhiError> Query() override
            {
                if (auto planned = gpu.Record(Operation::Query))
                {
                    return TakeError(std::move(*planned));
                }
                return gpu.completed;
            }

            std::variant<CompletionStatus, RhiError>
            Wait(uint64_t value, uint64_t timeoutNs, detail::WaitKind kind, const char*) override
            {
                const auto operation =
                    kind == detail::WaitKind::Work ? Operation::Wait : Operation::ShutdownWait;
                if (auto planned = gpu.Record(operation, value))
                {
                    if (std::holds_alternative<RhiError>(*planned))
                    {
                        return TakeError(std::move(*planned));
                    }
                    return std::get<CompletionStatus>(*planned);
                }
                // A blocking wait lets the GPU finish the submitted work. A zero timeout only
                // polls, and a value that was never submitted never completes.
                if (timeoutNs && value <= gpu.submitted)
                {
                    gpu.completed = std::max(gpu.completed, value);
                }
                return value <= gpu.completed ? CompletionStatus::Completed
                                              : CompletionStatus::Timeout;
            }

            RhiError DescribeTimeout(const char* context) const override
            {
                return {"fake timeline wait", context};
            }

            std::variant<std::monostate, detail::NativeNotEnqueued, RhiError>
            Submit(detail::CommandStorage& storage, uint64_t value, const detail::SubmissionSync*,
                   const char*) override
            {
                auto& commands = static_cast<Commands&>(storage);
                if (auto planned = gpu.Record(Operation::Submit, value))
                {
                    if (auto* notEnqueued = std::get_if<detail::NativeNotEnqueued>(&*planned))
                    {
                        return std::move(*notEnqueued);
                    }
                    // Any other failure leaves the execution of the work unknown, so the fake
                    // treats it as submitted.
                    Enqueue(commands, value);
                    return TakeError(std::move(*planned));
                }
                Enqueue(commands, value);
                return std::monostate{};
            }

            void Enqueue(Commands& commands, uint64_t value)
            {
                commands.Expect(Commands::State::Executable,
                                "submitted a command storage that was not ended");
                if (value <= gpu.submitted)
                {
                    gpu.RecordViolation("a submission did not advance the timeline");
                }
                for (const uint64_t id : commands.resources)
                {
                    const auto use = gpu.resourceUses.find(id);
                    if (use == gpu.resourceUses.end())
                    {
                        gpu.RecordViolation("submitted commands that name a destroyed resource");
                        continue;
                    }
                    use->second = std::max(use->second, value);
                }
                commands.lastUse = value;
                gpu.submitted = std::max(gpu.submitted, value);
            }

            Gpu& gpu;
        };

        struct Device final : detail::DeviceBackend
        {
            explicit Device(Gpu& gpu) : gpu(gpu), graphics(gpu) { ++gpu.live.devices; }
            ~Device() override
            {
                DestroyDeviceObject(gpu, gpu.live.devices, gpu.submitted, "device");
            }

            detail::QueueBackend& Graphics() override { return graphics; }
            Extent2D MaxColorExtent() const override { return kMaxColorExtent; }
            uint64_t MaxBufferSize() const override { return kMaxBufferSize; }
            uint32_t CopyRowAlignment() const override { return detail::kRgba8BytesPerTexel; }
            uint32_t CopyOffsetAlignment() const override { return detail::kRgba8BytesPerTexel; }
            uint32_t MaxCopyRowPitch() const override
            {
                return std::numeric_limits<uint32_t>::max();
            }

            std::variant<std::unique_ptr<detail::TextureBackend>, RhiError>
            CreateTexture(const TextureDesc&) override
            {
                if (auto planned = gpu.Record(Operation::CreateTexture))
                {
                    return TakeError(std::move(*planned));
                }
                return std::make_unique<Texture>(gpu);
            }

            std::variant<std::unique_ptr<detail::BufferBackend>, RhiError>
            CreateReadbackBuffer(uint64_t size) override
            {
                if (auto planned = gpu.Record(Operation::CreateBuffer))
                {
                    return TakeError(std::move(*planned));
                }
                return std::make_unique<Buffer>(gpu, size);
            }

            std::variant<std::unique_ptr<detail::SwapchainBackend>, RhiError>
            CreateSwapchain(detail::SurfaceBackend&, const SwapchainDesc&) override
            {
                return RhiError{"create swapchain", "the fake backend has no presentation"};
            }

            void RetainNativeUntilExit() override { gpu.retainDevice = true; }
            // The fake has no injected faults to switch off.
            void DisableSimulation() override {}

            Gpu& gpu;
            Queue graphics;
        };

        AdapterInfo DescribeAdapter()
        {
            AdapterInfo info;
            info.name = "Fake GPU";
            return info;
        }

        struct Instance final : detail::InstanceBackend
        {
            explicit Instance(Gpu& gpu) : gpu(gpu) { ++gpu.live.instances; }

            ~Instance() override
            {
                if (!retainNative)
                {
                    --gpu.live.instances;
                }
            }

            const std::vector<BackendDetail>& GetBackendDetails() const override { return details; }

            std::variant<std::vector<AdapterCandidate>, RhiError>
            Enumerate(const detail::SurfaceBackend* surface,
                      const std::optional<TextureDesc>&) override
            {
                AdapterCandidate candidate;
                candidate.adapter = DescribeAdapter();
                if (surface)
                {
                    candidate.rejectionReasons.push_back("the fake backend has no presentation");
                }
                return std::vector{std::move(candidate)};
            }

            std::variant<detail::CreatedDevice, AdapterRejection, RhiError>
            CreateDevice(uint32_t, const detail::SurfaceBackend*,
                         const std::optional<TextureDesc>&) override
            {
                if (auto planned = gpu.Record(Operation::CreateDevice))
                {
                    return TakeError(std::move(*planned));
                }
                if (gpu.live.devices)
                {
                    return RhiError{"create device", "the fake GPU has one device at a time"};
                }
                // A new device starts a new timeline.
                gpu.submitted = 0;
                gpu.completed = 0;
                gpu.lost = false;
                return detail::CreatedDevice{std::make_unique<Device>(gpu), DescribeAdapter()};
            }

            std::variant<std::unique_ptr<detail::SurfaceBackend>, RhiError>
            CreateSurface(Win32WindowHandle) override
            {
                return RhiError{"create surface", "the fake backend has no presentation"};
            }

            void RetainNativeUntilExit() override { retainNative = true; }

            Gpu& gpu;
            bool retainNative = false;
            std::vector<BackendDetail> details;
        };
    }

    void Gpu::Plan(Operation operation, uint64_t call, Outcome outcome, bool andLater)
    {
        const bool wait = operation == Operation::Wait || operation == Operation::ShutdownWait;
        const auto* status = std::get_if<CompletionStatus>(&outcome);
        const bool accepted = std::holds_alternative<RhiError>(outcome) ||
                              (operation == Operation::Submit &&
                               std::holds_alternative<detail::NativeNotEnqueued>(outcome)) ||
                              (wait && status && *status == CompletionStatus::Timeout);
        if (!call || !accepted)
        {
            throw std::invalid_argument("the fake operation cannot report this outcome");
        }
        plans.push_back({operation, call, std::move(outcome), andLater});
    }

    void Gpu::Complete(uint64_t value)
    {
        if (value > submitted)
        {
            throw std::invalid_argument("the fake GPU cannot complete work that was not submitted");
        }
        completed = std::max(completed, value);
    }

    size_t Gpu::CountCalls(Operation operation) const
    {
        return static_cast<size_t>(std::ranges::count(calls, operation, &Call::operation));
    }

    std::optional<Outcome> Gpu::Record(Operation operation, uint64_t value)
    {
        calls.push_back({operation, value});
        const uint64_t call = CountCalls(operation);
        for (const auto& plan : plans)
        {
            if (plan.operation != operation ||
                (plan.call != call && !(plan.andLater && plan.call < call)))
            {
                continue;
            }
            const auto* error = std::get_if<RhiError>(&plan.outcome);
            if (error && error->kind == RhiErrorKind::DeviceLost)
            {
                lost = true;
            }
            return plan.outcome;
        }
        return std::nullopt;
    }

    rhi::Instance CreateInstance(Gpu& gpu)
    {
        return InstanceAssembly::Assemble(BackendKind::Vulkan, std::make_unique<Instance>(gpu));
    }
}
