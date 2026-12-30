#include "FakeBackend.h"

#include <origo/core/CheckedArithmetic.h>

#include <algorithm>
#include <array>
#include <format>
#include <limits>
#include <memory>
#include <span>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace origo::rhi::fake
{
    namespace
    {
        constexpr Extent2D kMaxColorExtent{4096, 4096};

        RhiError TakeError(Outcome outcome)
        {
            return std::get<RhiError>(std::move(outcome));
        }

        // The shared code names each timeline wait. Only the names it uses today are accepted,
        // so a renamed wait fails directly instead of moving to another operation's count.
        std::optional<Operation> ClassifyWait(std::string_view context)
        {
            if (context == "graphics timeline")
            {
                return Operation::Wait;
            }
            if (context == "device shutdown" || context == "swapchain shutdown")
            {
                return Operation::ShutdownWait;
            }
            return std::nullopt;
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
                if (m_Gpu.retainDevice)
                {
                    return;
                }
                if (std::ranges::any_of(m_Gpu.descriptorUses, [this](const auto& entry)
                                        { return entry.second.target == m_Id; }))
                {
                    m_Gpu.RecordViolation("destroyed a resource while its descriptor still exists");
                }
                const auto use = m_Gpu.resourceUses.find(m_Id);
                static_cast<void>(m_Gpu.Record(Operation::DestroyResource, m_Id));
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
            explicit Texture(Gpu& gpu)
                : owned(std::in_place, gpu, &LiveObjects::textures, "texture"), id(owned->GetId())
            {
            }
            explicit Texture(uint64_t borrowedId) : id(borrowedId) {}

            std::optional<Resource> owned;
            uint64_t id;
        };

        struct Buffer final : detail::BufferBackend
        {
            Buffer(Gpu& gpu, uint64_t size)
                : resource(gpu, &LiveObjects::buffers, "buffer"), memory(static_cast<size_t>(size))
            {
            }

            std::optional<RhiError> Write(uint64_t offset,
                                          std::span<const std::byte> bytes) override
            {
                auto& gpu = resource.GetGpu();
                if (auto planned = gpu.Record(Operation::WriteBuffer, resource.GetId()))
                {
                    return TakeError(std::move(*planned));
                }
                if (gpu.InUse(resource.GetLastUse()))
                {
                    gpu.RecordViolation("wrote a buffer that submitted work still uses");
                }
                if (bytes.empty() || !core::ContainsByteRange(memory.size(), offset, bytes.size()))
                {
                    gpu.RecordViolation("wrote past the end of a buffer");
                    return RhiError{"write buffer", "the range exceeds the fake buffer"};
                }
                std::ranges::copy(bytes,
                                  std::span(memory).subspan(static_cast<size_t>(offset)).begin());
                return {};
            }

            std::variant<std::span<const std::byte>, RhiError>
            Map(uint64_t offset, size_t size, RhiErrorKind& failureKind) override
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
                if (!core::ContainsByteRange(memory.size(), offset, size))
                {
                    gpu.RecordViolation("mapped past the end of a readback buffer");
                    return RhiError{"map readback", "the range exceeds the fake buffer"};
                }
                if (auto failure = gpu.readbackErrors.extract(resource.GetId()))
                {
                    const auto& fault = failure.mapped();
                    failureKind = fault.kind;
                    gpu.lost |= fault.kind == RhiErrorKind::DeviceLost;
                    if (fault.diagnostic)
                    {
                        fault.diagnostic();
                    }
                    return RhiError{"fake map", "readback mapping failed", {}, fault.kind};
                }
                auto bytes = std::span(memory).subspan(static_cast<size_t>(offset), size);
                if (auto data = gpu.readbackData.find(resource.GetId());
                    data != gpu.readbackData.end())
                {
                    if (data->second.size() != size)
                    {
                        return RhiError{"map readback", "incorrect scripted resource size"};
                    }
                    std::ranges::copy(data->second, bytes.begin());
                    gpu.readbackData.erase(data);
                }
                else if (gpu.nextReadbackBytes)
                {
                    if (gpu.nextReadbackBytes->size() != size)
                    {
                        gpu.RecordViolation("scripted readback has the wrong byte count");
                        return RhiError{"map readback", "unexpected scripted byte count"};
                    }
                    std::ranges::copy(*gpu.nextReadbackBytes, bytes.begin());
                    gpu.nextReadbackBytes.reset();
                }
                return std::span<const std::byte>(bytes);
            }
            void Unmap() override
            {
                static_cast<void>(resource.GetGpu().Record(Operation::Unmap, resource.GetId()));
            }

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
                if (!gpu.retainDevice)
                {
                    static_cast<void>(gpu.Record(Operation::DestroyStorage, lastUse));
                }
                SettleDescriptors();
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
                SettleDescriptors();
                resources.clear();
                compute = {};
                bufferCopies.clear();
                windowClear.reset();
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

            void Barrier(detail::TextureBackend& texture, const TextureTransition& transition,
                         TextureSubresourceRange range) override
            {
                Use(static_cast<Texture&>(texture).id);
                static_cast<void>(gpu.Record(Operation::Barrier));
                gpu.textureBarriers.push_back({transition, range});
            }

            void Barrier(detail::BufferBackend& buffer, AccessScope, AccessScope) override
            {
                Use(static_cast<Buffer&>(buffer).resource.GetId());
                static_cast<void>(gpu.Record(Operation::Barrier));
                ++gpu.bufferBarriers;
            }

            void BeginRendering(detail::TextureBackend& texture, const TextureDesc&,
                                const ColorAttachmentOps& color, TextureSubresource subresource,
                                const std::optional<detail::DepthTarget>& depth) override
            {
                static_cast<void>(gpu.Record(Operation::BeginRendering));
                const auto& target = static_cast<Texture&>(texture);
                Use(target.id);
                auto& recorded =
                    gpu.renderings.emplace_back(RecordedRendering{color, subresource, {}});
                if (depth)
                {
                    Use(static_cast<const Texture&>(depth->texture).id);
                    recorded.depth = RecordedDepthAttachment{depth->subresource, depth->load,
                                                             depth->store, depth->clearDepth};
                }
                if (!target.owned && color.load == AttachmentLoadOp::Clear)
                {
                    windowClear = WindowClear{target.id, color.clearColor};
                }
            }

            void EndRendering() override
            {
                Expect(State::Recording, "recorded outside recording");
                static_cast<void>(gpu.Record(Operation::EndRendering));
            }

            void Dispatch(std::array<uint32_t, 3> groupCount) override
            {
                Expect(State::Recording, "dispatched outside recording");
                gpu.dispatches.push_back(groupCount);
                gpu.dispatchBindings.push_back(compute);
                static_cast<void>(gpu.Record(Operation::Dispatch));
            }

            void Draw(const DrawArguments& arguments) override
            {
                Expect(State::Recording, "drew outside recording");
                gpu.draws.push_back(arguments);
            }

            void DrawMeshIndirect(detail::PipelineBackend&, detail::BufferBackend& buffer,
                                  const DrawMeshIndirectArguments& arguments) override
            {
                Expect(State::Recording, "drew mesh outside recording");
                Use(static_cast<Buffer&>(buffer).resource.GetId());
                gpu.meshDraws.push_back(arguments);
            }

            void Copy(detail::BufferBackend& source, detail::BufferBackend& destination,
                      BufferCopyRegion region) override
            {
                static_cast<void>(gpu.Record(Operation::Copy, region.sizeBytes));
                auto& from = static_cast<Buffer&>(source);
                auto& to = static_cast<Buffer&>(destination);
                const auto sourceId = from.resource.GetId();
                const auto destinationId = to.resource.GetId();
                Use(sourceId);
                Use(destinationId);
                bufferCopies.push_back({&from, &to, sourceId, destinationId, region});
            }

            void Copy(detail::BufferBackend& buffer, detail::TextureBackend& texture,
                      const TextureDesc&, BufferImageLayout, TextureSubresource) override
            {
                static_cast<void>(gpu.Record(Operation::Copy));
                Use(static_cast<Buffer&>(buffer).resource.GetId());
                Use(static_cast<Texture&>(texture).id);
            }

            void Copy(detail::TextureBackend& texture, const TextureDesc&,
                      detail::BufferBackend& buffer, BufferImageLayout, TextureSubresource) override
            {
                static_cast<void>(gpu.Record(Operation::Copy));
                Use(static_cast<Texture&>(texture).id);
                Use(static_cast<Buffer&>(buffer).resource.GetId());
            }

            void Expect(State expected, const char* violation)
            {
                if (state != expected)
                {
                    gpu.RecordViolation(violation);
                }
            }

            void Use(uint64_t id)
            {
                Expect(State::Recording, "recorded outside recording");
                static_cast<void>(gpu.Record(Operation::RecordResource, id));
                resources.push_back(id);
            }

            void UseDescriptor(detail::BoundDescriptor bound)
            {
                const Gpu::DescriptorKey key{bound.kind == DescriptorKind::Sampler, bound.index};
                const auto descriptor = gpu.descriptorUses.find(key);
                if (descriptor == gpu.descriptorUses.end() || descriptor->second.kind != bound.kind)
                {
                    gpu.RecordViolation(
                        "recorded a missing descriptor or the wrong descriptor kind");
                    return;
                }
                if (descriptor->second.target)
                {
                    Use(descriptor->second.target);
                }
                if (!descriptor->second.pending)
                {
                    descriptors.push_back(key);
                    descriptor->second.pending = true;
                }
            }

            void SettleDescriptors(uint64_t submitted = 0)
            {
                for (const auto& key : descriptors)
                {
                    const auto descriptor = gpu.descriptorUses.find(key);
                    if (descriptor == gpu.descriptorUses.end())
                    {
                        gpu.RecordViolation("settled a command that names a destroyed descriptor");
                        continue;
                    }
                    descriptor->second.pending = false;
                    descriptor->second.lastUse = std::max(descriptor->second.lastUse, submitted);
                }
                descriptors.clear();
            }

            struct WindowClear
            {
                uint64_t image;
                std::array<float, 4> color;
            };

            struct BufferCopy
            {
                Buffer* source;
                Buffer* destination;
                uint64_t sourceId;
                uint64_t destinationId;
                BufferCopyRegion region;
            };

            Gpu& gpu;
            State state = State::Initial;
            // The resources the recorded commands name, by id.
            std::vector<uint64_t> resources;
            std::vector<BufferCopy> bufferCopies;
            DispatchBinding compute{};
            std::vector<Gpu::DescriptorKey> descriptors;
            std::optional<WindowClear> windowClear;
            uint64_t lastUse = 0;
        };

        struct Descriptor final : detail::DescriptorBackend
        {
            Descriptor(Gpu& gpu, Gpu::DescriptorKey key) : gpu(gpu), key(key)
            {
                ++gpu.live.descriptors;
            }

            ~Descriptor() override
            {
                if (gpu.retainDevice)
                {
                    return;
                }
                const auto use = gpu.descriptorUses.find(key);
                if (use->second.pending)
                {
                    gpu.RecordViolation("destroyed a descriptor in an unsubmitted command");
                }
                static_cast<void>(gpu.Record(Operation::DestroyDescriptor, key.second));
                DestroyDeviceObject(gpu, gpu.live.descriptors, use->second.lastUse, "descriptor");
                gpu.descriptorUses.erase(use);
            }

            Gpu& gpu;
            Gpu::DescriptorKey key;
        };

        struct Pipeline final : detail::PipelineBackend
        {
            Pipeline(Gpu& gpu, std::optional<ColorBlendMode> blend,
                     std::shared_ptr<const ComputeProgram> program)
                : resource(gpu, &LiveObjects::pipelines, "pipeline"), blend(blend),
                  program(std::move(program))
            {
            }
            void Bind(detail::CommandStorage& storage) override
            {
                auto& commands = static_cast<Commands&>(storage);
                commands.Use(resource.GetId());
                if (blend)
                {
                    commands.gpu.boundColorBlends.push_back(*blend);
                }
                else
                {
                    commands.compute.program = program;
                }
            }
            Resource resource;
            std::optional<ColorBlendMode> blend;
            std::shared_ptr<const ComputeProgram> program;
        };

        struct Bindless final : detail::BindlessBackend
        {
            Bindless(Gpu& gpu, const BindlessDesc& request)
                : gpu(gpu), info{BindlessStrategy::VulkanMutableV1,
                                 request.resourceCapacity,
                                 request.samplerCapacity,
                                 64,
                                 gpu.maxStorageRangeBytes,
                                 512,
                                 128 * 1024}
            {
                if (request.meshShader)
                {
                    info.meshShader = gpu.meshShader;
                }
                ++gpu.live.bindless;
            }

            ~Bindless() override
            {
                if (gpu.retainDevice)
                {
                    return;
                }
                if (!gpu.descriptorUses.empty())
                {
                    gpu.RecordViolation("destroyed bindless storage before its descriptors");
                }
                static_cast<void>(gpu.Record(Operation::DestroyBindless));
                DestroyDeviceObject(gpu, gpu.live.bindless, gpu.submitted, "bindless storage");
            }

            BindlessInfo GetInfo() const override { return info; }
            detail::PipelineResult CreatePipeline(const detail::RasterPipelineDesc& desc) override
            {
                return AllocatePipeline(desc.colorBlend);
            }
            detail::PipelineResult CreatePipeline(const ComputePipelineDesc& desc) override
            {
                const auto& shader = desc.compute;
                return AllocatePipeline({}, std::make_shared<ComputeProgram>(ComputeProgram{
                                                desc.threadGroupSize,
                                                std::string(shader.entryPoint),
                                                {shader.bytecode.begin(), shader.bytecode.end()},
                                                shader.pushSizeBytes}));
            }
            detail::PipelineResult
            AllocatePipeline(std::optional<ColorBlendMode> blend,
                             std::shared_ptr<const ComputeProgram> program = {})
            {
                if (auto planned = gpu.Record(Operation::CreatePipeline))
                {
                    return TakeError(std::move(*planned));
                }
                return std::make_unique<Pipeline>(gpu, blend, std::move(program));
            }

            WriteResult WriteTexture(uint32_t index, detail::TextureBackend& texture,
                                     uint32_t) override
            {
                return Write(index, DescriptorKind::SampledTexture,
                             static_cast<Texture&>(texture).id);
            }

            WriteResult WriteBuffer(uint32_t index, DescriptorKind kind,
                                    detail::BufferBackend& buffer, BufferRange range,
                                    uint32_t stride) override
            {
                return Write(index, kind, static_cast<Buffer&>(buffer).resource.GetId(), range,
                             stride);
            }

            WriteResult WriteSampler(uint32_t index, const SamplerDesc&) override
            {
                return Write(index, DescriptorKind::Sampler, 0);
            }

            void RecordBindings(detail::CommandStorage& storage,
                                const detail::PreparedBindings& bindings,
                                detail::BindPoint point) override
            {
                auto& commands = static_cast<Commands&>(storage);
                commands.Expect(Commands::State::Recording, "recorded bindings outside recording");
                RecordedBindings recorded{.push = bindings.push};
                if (bindings.constants)
                {
                    const auto& constants = *bindings.constants;
                    const auto& buffer = static_cast<const Buffer&>(*constants.buffer);
                    const auto id = buffer.resource.GetId();
                    const auto bytes =
                        std::span(buffer.memory)
                            .subspan(static_cast<size_t>(constants.range.offsetBytes),
                                     static_cast<size_t>(constants.range.sizeBytes));
                    commands.Use(id);
                    recorded.constants =
                        RecordedConstants{id, constants.range, {bytes.begin(), bytes.end()}};
                }
                for (auto bound : bindings.descriptors)
                {
                    commands.UseDescriptor(bound);
                    recorded.descriptors.push_back(bound);
                    const auto target = gpu.descriptorUses.find(
                        {bound.kind == DescriptorKind::Sampler, bound.index});
                    if (target != gpu.descriptorUses.end())
                    {
                        const auto& view = target->second;
                        recorded.targets.push_back(
                            {view.kind, bound.index, view.target, view.range, view.strideBytes});
                    }
                }
                if (point == detail::BindPoint::Compute)
                {
                    commands.compute.bindings = gpu.bindings.size();
                }
                gpu.bindings.push_back(std::move(recorded));
                static_cast<void>(gpu.Record(Operation::RecordBindings));
            }

            void RetainNativeUntilExit() override
            {
                gpu.retainDevice = true;
                static_cast<void>(gpu.Record(Operation::RetainBindless));
            }

            WriteResult Write(uint32_t index, DescriptorKind kind, uint64_t target,
                              BufferRange range = {}, uint32_t stride = 0)
            {
                const bool sampler = kind == DescriptorKind::Sampler;
                const Gpu::DescriptorKey key{sampler, index};
                if (index == 0 ||
                    index >= (sampler ? info.samplerCapacity : info.resourceCapacity) ||
                    !gpu.descriptorUses
                         .try_emplace(key,
                                      Gpu::DescriptorUse{kind, target, 0, false, range, stride})
                         .second)
                {
                    gpu.RecordViolation(
                        "wrote a reserved, occupied or out-of-range descriptor slot");
                    return RhiError{"write descriptor", "invalid slot"};
                }
                auto descriptor = std::make_unique<Descriptor>(gpu, key);
                if (auto planned = gpu.Record(Operation::WriteDescriptor, index))
                {
                    return TakeError(std::move(*planned));
                }
                return descriptor;
            }

            Gpu& gpu;
            BindlessInfo info;
        };

        struct ImageSubmission
        {
            uint64_t point = 0;
            std::optional<std::array<float, 4>> color;
        };

        struct WindowSync final : detail::SubmissionSync
        {
            explicit WindowSync(ImageSubmission& submission) : submission(submission) {}

            ImageSubmission& submission;
            uint64_t image = 0;
        };

        struct Timestamps final : detail::TimestampBackend
        {
            Timestamps(Gpu& gpu, uint32_t size)
                : resource(gpu, &LiveObjects::timestampPages, "timestamp page"), values(size)
            {
            }

            std::optional<RhiError> Reset(detail::CommandStorage& storage, uint32_t count) override
            {
                auto& gpu = resource.GetGpu();
                if (gpu.InUse(resource.GetLastUse()) || count > values.size())
                {
                    gpu.RecordViolation("unsafe timestamp reset");
                }
                static_cast<Commands&>(storage).Use(resource.GetId());
                written = 0;
                active = count;
                if (auto outcome = gpu.Record(Operation::ResetTimestamps, count))
                {
                    return TakeError(std::move(*outcome));
                }
                return {};
            }

            std::optional<RhiError> Write(detail::CommandStorage&, uint32_t index) override
            {
                auto& gpu = resource.GetGpu();
                if (index != written || index >= active)
                {
                    gpu.RecordViolation("noncontiguous timestamp");
                    return RhiError{};
                }
                if (auto outcome = gpu.Record(Operation::WriteTimestamp, index))
                {
                    return TakeError(std::move(*outcome));
                }
                values[written++] = gpu.nextTick++;
                return {};
            }

            std::optional<RhiError> Resolve(detail::CommandStorage&, uint32_t count) override
            {
                auto& gpu = resource.GetGpu();
                if (count != written || count != active)
                {
                    gpu.RecordViolation("resolved an incomplete page");
                }
                if (auto outcome = gpu.Record(Operation::ResolveTimestamps, count))
                {
                    return TakeError(std::move(*outcome));
                }
                return {};
            }

            std::optional<RhiError> Read(std::span<uint64_t> ticks,
                                         RhiErrorKind& failureKind) override
            {
                auto& gpu = resource.GetGpu();
                if (gpu.InUse(resource.GetLastUse()) || ticks.size() != active)
                {
                    gpu.RecordViolation("unsafe timestamp read");
                }
                if (auto failure = std::exchange(gpu.timestampReadFailure, std::nullopt))
                {
                    failureKind = failure->kind;
                    gpu.lost |= failureKind == RhiErrorKind::DeviceLost;
                    ticks.front() = values.front();
                    if (failure->diagnostic)
                    {
                        failure->diagnostic();
                    }
                    return RhiError{"read timestamps", "scripted read error", {}, failureKind};
                }
                if (auto outcome = gpu.Record(Operation::ReadTimestamps, active))
                {
                    ticks.front() = values.front();
                    return TakeError(std::move(*outcome));
                }
                const bool mapped = gpu.clock.stage == TimestampStage::EndOfPipe;
                if (mapped)
                {
                    if (auto error = gpu.Record(Operation::Map, ticks.size_bytes()))
                    {
                        return TakeError(std::move(*error));
                    }
                }
                std::copy_n(values.begin(), active, ticks.begin());
                if (mapped)
                {
                    static_cast<void>(gpu.Record(Operation::Unmap));
                }
                return {};
            }

            Resource resource;
            std::vector<uint64_t> values;
            uint32_t active = 0;
            uint32_t written = 0;
        };

        struct Queue final : detail::QueueBackend
        {
            explicit Queue(Gpu& gpu) : gpu(gpu) {}

            std::variant<TimestampCapabilities, RhiError> TimestampClock() override
            {
                if (auto outcome = gpu.Record(Operation::TimestampClock))
                {
                    return TakeError(std::move(*outcome));
                }
                if (gpu.timestampProbe)
                {
                    gpu.timestampProbe();
                }
                return gpu.clock;
            }

            detail::TimestampPageResult CreateTimestampPage(uint32_t capacity) override
            {
                if (auto outcome = gpu.Record(Operation::CreateTimestampPage, capacity))
                {
                    return TakeError(std::move(*outcome));
                }
                return std::make_unique<Timestamps>(gpu, capacity);
            }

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

            std::variant<CompletionStatus, RhiError> Wait(uint64_t value, uint64_t timeoutNs,
                                                          const char* context,
                                                          RhiErrorKind& failureKind) override
            {
                const auto operation = ClassifyWait(context);
                if (!operation)
                {
                    const auto message = std::format("unknown wait context: {}", context);
                    gpu.RecordViolation(message);
                    return RhiError{"fake timeline wait", message};
                }
                if (auto planned = gpu.Record(*operation, value))
                {
                    if (std::holds_alternative<RhiError>(*planned))
                    {
                        failureKind = std::get<RhiError>(*planned).kind;
                        if (gpu.waitDiagnostic)
                        {
                            gpu.waitDiagnostic();
                        }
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

            void Submit(detail::CommandStorage& storage, uint64_t value,
                        const detail::SubmissionSync* sync, const char*,
                        detail::NativeSubmission& submission) override
            {
                auto& commands = static_cast<Commands&>(storage);
                auto planned = gpu.Record(Operation::Submit, value);
                if (planned && std::holds_alternative<detail::NativeNotEnqueued>(*planned))
                {
                    submission.state = detail::SubmitState::NotEnqueued;
                    submission.error =
                        std::move(std::get<detail::NativeNotEnqueued>(*planned).error);
                }
                else
                {
                    Enqueue(commands, value, sync);
                    if (planned)
                    {
                        submission.error = TakeError(std::move(*planned));
                        submission.state = submission.error.kind == RhiErrorKind::DeviceLost
                                               ? detail::SubmitState::DeviceLost
                                               : detail::SubmitState::ExecutionUnknown;
                    }
                    else
                    {
                        submission.state = detail::SubmitState::Enqueued;
                    }
                }
                if (gpu.afterSubmit)
                {
                    gpu.afterSubmit();
                }
            }

            void Enqueue(Commands& commands, uint64_t value, const detail::SubmissionSync* sync)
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
                for (const auto& copy : commands.bufferCopies)
                {
                    if (gpu.resourceUses.contains(copy.sourceId) &&
                        gpu.resourceUses.contains(copy.destinationId))
                    {
                        const auto bytes =
                            std::span(copy.source->memory)
                                .subspan(static_cast<size_t>(copy.region.sourceOffsetBytes),
                                         static_cast<size_t>(copy.region.sizeBytes));
                        const auto target =
                            std::span(copy.destination->memory)
                                .subspan(static_cast<size_t>(copy.region.destinationOffsetBytes));
                        std::ranges::copy(bytes, target.begin());
                    }
                }
                commands.SettleDescriptors(value);
                commands.lastUse = value;
                gpu.submitted = std::max(gpu.submitted, value);
                if (sync)
                {
                    const auto& window = static_cast<const WindowSync&>(*sync);
                    window.submission.point = value;
                    if (std::ranges::find(commands.resources, window.image) ==
                        commands.resources.end())
                    {
                        gpu.RecordViolation("submitted commands for a different native image");
                    }
                    if (commands.windowClear && commands.windowClear->image == window.image)
                    {
                        window.submission.color = commands.windowClear->color;
                    }
                }
            }

            Gpu& gpu;
        };

        struct Surface final : detail::SurfaceBackend
        {
            Surface(Gpu& gpu, const bool& retainInstance) : gpu(gpu), retainInstance(retainInstance)
            {
                ++gpu.live.surfaces;
            }

            ~Surface() override
            {
                if (!retainInstance)
                {
                    --gpu.live.surfaces;
                }
            }

            Gpu& gpu;
            const bool& retainInstance;
        };

        class WindowSwapchain final : public detail::SwapchainBackend
        {
        public:
            WindowSwapchain(Gpu& gpu, const SwapchainDesc& desc)
                : m_Gpu(gpu),
                  m_Info{desc.extent, kImageCount, TextureFormat::Rgba8Unorm, desc.presentMode, 1}
            {
                AddImages();
                ++m_Gpu.live.swapchains;
            }

            ~WindowSwapchain() override
            {
                if (!m_Gpu.retainDevice && !m_Gpu.lost && m_LastPresented && !m_Drained)
                {
                    m_Gpu.RecordViolation("destroyed a swapchain before draining presentation");
                }
                DestroyDeviceObject(m_Gpu, m_Gpu.live.swapchains, m_Submission.point, "swapchain");
            }

            SwapchainInfo GetInfo() const override { return m_Info; }

            std::unique_ptr<detail::TextureBackend> BorrowImage(uint32_t index) override
            {
                return std::make_unique<Texture>(ImageId(index));
            }

            std::variant<detail::AcquiredIndex, AcquireStatus, RhiError>
            Acquire(uint64_t, detail::QueueProgress&) override
            {
                bool suboptimal = false;
                if (auto planned = m_Gpu.Record(Operation::Acquire))
                {
                    if (const auto* status = std::get_if<AcquireStatus>(&*planned))
                    {
                        return *status;
                    }
                    if (!std::holds_alternative<SuboptimalAcquire>(*planned))
                    {
                        return TakeError(std::move(*planned));
                    }
                    suboptimal = true;
                }
                if (m_Acquired)
                {
                    m_Gpu.RecordViolation("acquired before the previous native image was returned");
                    return RhiError{"fake acquire", "an image is still outstanding"};
                }
                const uint32_t index = m_NextImage;
                m_NextImage = (index + 1) % kImageCount;
                m_Acquired = index;
                m_Sync.image = ImageId(index);
                m_Submission = {};
                return detail::AcquiredIndex{index, suboptimal};
            }

            std::variant<const detail::SubmissionSync*, RhiError>
            PrepareSubmit(uint32_t index) override
            {
                if (m_Acquired != index || m_Submission.point)
                {
                    m_Gpu.RecordViolation("prepared a submission without its native acquire");
                    return RhiError{"fake prepare submit", "the image cannot be submitted"};
                }
                return &m_Sync;
            }

            void Submitted(uint32_t index, uint64_t value) override
            {
                if (m_Acquired != index || m_Submission.point != value)
                {
                    m_Gpu.RecordViolation("acknowledged a submission without a native signal");
                }
            }

            detail::RecordReturnCommands GetReturnRecorder() const override
            {
                return [](detail::CommandStorage& commands, detail::TextureBackend& texture,
                          const TextureDesc& desc)
                {
                    constexpr std::array<float, 4> kReturnColor{0.0f, 0.0f, 0.0f, 1.0f};
                    commands.BeginRendering(texture, desc, {.clearColor = kReturnColor});
                    commands.EndRendering();
                };
            }

            detail::NativePresentResult Present(uint32_t index, detail::QueueProgress&,
                                                detail::SubmitState& disposition) override
            {
                ++m_Gpu.presentAttempts;
                const auto point = m_Submission.point;
                auto planned = m_Gpu.Record(Operation::Present, point);
                if (m_Acquired != index || !point)
                {
                    m_Gpu.RecordViolation("presented without a matching native image submission");
                    return RhiError{"fake present", "the image has no matching submission"};
                }
                if (planned)
                {
                    if (auto* rejected = std::get_if<detail::NativeNotEnqueued>(&*planned))
                    {
                        disposition = detail::SubmitState::NotEnqueued;
                        if (m_Gpu.presentDiagnostic)
                        {
                            m_Gpu.presentDiagnostic();
                        }
                        return std::move(*rejected);
                    }
                    if (const auto* status = std::get_if<PresentStatus>(&*planned))
                    {
                        QueuePresent(point);
                        return *status;
                    }
                    if (auto* failed = std::get_if<detail::NativePresentError>(&*planned))
                    {
                        // A returned image is queued behind the submission but never shown. An
                        // image that was not returned stays acquired.
                        if (failed->returned)
                        {
                            disposition = detail::SubmitState::Enqueued;
                            QueuePresent(point);
                        }
                        if (m_Gpu.presentDiagnostic)
                        {
                            m_Gpu.presentDiagnostic();
                        }
                        return std::move(*failed);
                    }
                    return TakeError(std::move(*planned));
                }
                m_Gpu.presented.push_back({m_Info.generation, index, point, m_Submission.color});
                QueuePresent(point);
                return PresentStatus::Presented;
            }

            std::variant<RebuildStatus, RhiError> Rebuild(Extent2D extent,
                                                          detail::QueueProgress& progress) override
            {
                if (!extent.width || !extent.height)
                {
                    return RebuildStatus::Deferred;
                }
                const auto waited =
                    progress.Wait(progress.LastSubmitted(), detail::kGraphicsWaitTimeoutNs);
                if (const auto* error = std::get_if<RhiError>(&waited))
                {
                    return *error;
                }
                if (std::get<CompletionStatus>(waited) == CompletionStatus::Timeout)
                {
                    return RhiError{"fake rebuild", "work is still pending"};
                }
                AddImages();
                m_Info.extent = extent;
                RetireImageBorrows(m_Info.generation);
                ++m_Info.generation;
                m_NextImage = 0;
                // The scripted result is the collection outcome after publication.
                if (auto planned = m_Gpu.Record(Operation::Rebuild))
                {
                    return TakeError(std::move(*planned));
                }
                return RebuildStatus::Rebuilt;
            }

            std::optional<RhiError> DrainPresentation(detail::QueueProgress& progress) override
            {
                if (auto planned = m_Gpu.Record(Operation::DrainPresentation))
                {
                    if (m_Gpu.drainDiagnostic)
                    {
                        std::exchange(m_Gpu.drainDiagnostic, nullptr)();
                    }
                    return TakeError(std::move(*planned));
                }
                if (!m_Gpu.lost && progress.LastCompleted() < m_LastPresented)
                {
                    m_Gpu.RecordViolation(
                        "drained presentation before confirming its graphics work");
                    return RhiError{"fake drain presentation", "graphics work is still pending"};
                }
                m_Drained = true;
                return {};
            }

        private:
            static constexpr uint32_t kImageCount = 2;

            // The presentation engine owns the image again and waits for its submission.
            void QueuePresent(uint64_t point)
            {
                m_LastPresented = point;
                m_Acquired.reset();
                m_Drained = false;
            }

            void AddImages()
            {
                std::array<std::unique_ptr<Resource>, kImageCount> images;
                for (auto& image : images)
                {
                    image = std::make_unique<Resource>(m_Gpu, &LiveObjects::swapchainImages,
                                                       "swapchain image");
                }
                m_Generations.push_back(std::move(images));
            }

            uint64_t ImageId(uint32_t index) const
            {
                return m_Generations.back().at(index)->GetId();
            }

            Gpu& m_Gpu;
            SwapchainInfo m_Info;
            // Keep all fake images until close. Native generation retirement has its own tests.
            std::vector<std::array<std::unique_ptr<Resource>, kImageCount>> m_Generations;
            std::optional<uint32_t> m_Acquired;
            uint32_t m_NextImage = 0;
            ImageSubmission m_Submission;
            WindowSync m_Sync{m_Submission};
            // The submission that the last queued present waits for.
            uint64_t m_LastPresented = 0;
            bool m_Drained = false;
        };

        struct Device final : detail::DeviceBackend
        {
            explicit Device(Gpu& gpu) : gpu(gpu), graphics(gpu) { ++gpu.live.devices; }
            ~Device() override
            {
                DestroyDeviceObject(gpu, gpu.live.devices, gpu.submitted, "device");
            }

            detail::QueueBackend& Graphics() override { return graphics; }
            detail::ComputeLimits GetComputeLimits() const override { return gpu.computeLimits; }
            Extent2D MaxColorExtent() const override { return kMaxColorExtent; }
            uint64_t MaxBufferSize() const override { return gpu.maxBufferSize; }
            uint32_t CopyRowAlignment() const override { return kRgba8BytesPerTexel; }
            uint32_t CopyOffsetAlignment() const override { return kRgba8BytesPerTexel; }
            uint32_t MaxCopyRowPitch() const override
            {
                return std::numeric_limits<uint32_t>::max();
            }

            std::variant<std::unique_ptr<detail::TextureBackend>, RhiError>
            CreateTexture(const TextureDesc&) override
            {
                auto texture = std::make_unique<Texture>(gpu);
                if (auto planned = gpu.Record(Operation::CreateTexture))
                {
                    return TakeError(std::move(*planned));
                }
                return texture;
            }

            std::variant<std::unique_ptr<detail::BufferBackend>, RhiError>
            CreateBuffer(const BufferDesc& desc) override
            {
                auto buffer = std::make_unique<Buffer>(gpu, desc.sizeBytes);
                if (auto planned = gpu.Record(Operation::CreateBuffer))
                {
                    return TakeError(std::move(*planned));
                }
                if (desc.memoryUsage == MemoryUsage::Readback)
                {
                    gpu.readbackIds.push_back(buffer->resource.GetId());
                }
                return buffer;
            }

            std::variant<std::unique_ptr<detail::SwapchainBackend>, RhiError>
            CreateSwapchain(detail::SurfaceBackend&, const SwapchainDesc& desc) override
            {
                if (auto planned = gpu.Record(Operation::CreateSwapchain,
                                              static_cast<uint64_t>(desc.presentMode)))
                {
                    return TakeError(std::move(*planned));
                }
                return std::make_unique<WindowSwapchain>(gpu, desc);
            }

            void RetainNativeUntilExit() override { gpu.retainDevice = true; }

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
            Enumerate(const detail::SurfaceBackend*) override
            {
                AdapterCandidate candidate;
                candidate.adapter = DescribeAdapter();
                return std::vector{std::move(candidate)};
            }

            std::vector<std::string> CheckBindless(const BindlessDesc& request)
            {
                static_cast<void>(gpu.Record(Operation::CheckBindless));
                std::vector<std::string> reasons;
                if (request.meshShader && !gpu.meshShader)
                {
                    reasons.emplace_back("mesh shaders unavailable");
                }
                if (!gpu.supportsBindless)
                {
                    reasons.emplace_back("bindless feature is unavailable");
                }
                if (request.resourceCapacity > gpu.bindlessLimits.resourceCapacity)
                {
                    reasons.emplace_back("resource descriptor capacity exceeds the adapter limit");
                }
                if (request.samplerCapacity > gpu.bindlessLimits.samplerCapacity)
                {
                    reasons.emplace_back("sampler descriptor capacity exceeds the adapter limit");
                }
                return reasons;
            }

            std::variant<std::vector<AdapterCandidate>, RhiError>
            EnumerateBindless(const detail::SurfaceBackend*, const BindlessDesc& request) override
            {
                return std::vector{
                    AdapterCandidate{{},
                                     DescribeAdapter(),
                                     CheckBindless(request),
                                     request.meshShader ? gpu.meshShader : std::nullopt}};
            }

            std::variant<detail::CreatedDevice, AdapterRejection, RhiError>
            CreateDevice(uint32_t, const detail::SurfaceBackend*) override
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

            std::variant<detail::CreatedDevice, AdapterRejection, RhiError>
            CreateBindlessDevice(uint32_t index, const detail::SurfaceBackend* surface,
                                 const BindlessDesc& request) override
            {
                auto reasons = CheckBindless(request);
                if (!reasons.empty())
                {
                    return AdapterRejection{std::move(reasons)};
                }
                auto result = CreateDevice(index, surface);
                if (auto* created = std::get_if<detail::CreatedDevice>(&result))
                {
                    if (auto planned = gpu.Record(Operation::CreateBindless))
                    {
                        return TakeError(std::move(*planned));
                    }
                    created->bindless = std::make_unique<Bindless>(gpu, request);
                }
                return result;
            }

            std::unique_ptr<detail::SurfaceBackend> MakeSurface()
            {
                return std::make_unique<Surface>(gpu, retainNative);
            }

#if ORIGO_RHI_HAS_PRESENTATION
            std::variant<std::unique_ptr<detail::SurfaceBackend>, RhiError>
            CreateSurface(const detail::WindowBorrow&) override
            {
                return MakeSurface();
            }
#endif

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
        const bool accepted =
            std::holds_alternative<RhiError>(outcome) ||
            ((operation == Operation::Submit || operation == Operation::Present) &&
             std::holds_alternative<detail::NativeNotEnqueued>(outcome)) ||
            (operation == Operation::Present &&
             std::holds_alternative<detail::NativePresentError>(outcome)) ||
            (operation == Operation::Acquire &&
             (std::holds_alternative<AcquireStatus>(outcome) ||
              std::holds_alternative<SuboptimalAcquire>(outcome))) ||
            (operation == Operation::Present && std::get_if<PresentStatus>(&outcome) &&
             std::get<PresentStatus>(outcome) != PresentStatus::Presented) ||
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
            if (const auto* present = std::get_if<detail::NativePresentError>(&plan.outcome))
            {
                error = &present->error;
            }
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

    rhi::Surface CreateSurface(rhi::Instance& instance)
    {
        auto& backend = static_cast<Instance&>(InstanceAssembly::GetBackend(instance));
        return InstanceAssembly::AssembleSurface(instance, backend.MakeSurface());
    }
}
