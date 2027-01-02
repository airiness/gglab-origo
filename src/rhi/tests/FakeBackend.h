#pragma once

#include "Backend.h"

#include <origo/rhi/test/TestDevice.h>

#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

// A test backend without native objects. Tests script the native results and decide when submitted
// work completes, and the shared RHI code runs on top of it unchanged. Presentation uses an
// in-memory surface and images. The fake has one adapter and one device at a time.
namespace origo::rhi::fake
{
    // The native operations that tests script and find in the call log.
    enum class Operation
    {
        TimestampClock,
        CreateTimestampPage,
        ResetTimestamps,
        WriteTimestamp,
        ResolveTimestamps,
        ReadTimestamps,
        CreateDevice,
        CheckBindless,
        CreateBindless,
        DestroyBindless,
        RetainBindless,
        WriteDescriptor,
        DestroyDescriptor,
        RecordBindings,
        Dispatch,
        Barrier,
        Copy,
        BeginRendering,
        EndRendering,
        CreateTexture,
        CreateBuffer,
        CreatePipeline,
        DestroyResource,
        CreateStorage,
        DestroyStorage,
        Reset,
        Begin,
        End,
        Submit,
        Query,
        Wait,
        ShutdownWait,
        WriteBuffer,
        Map,
        Unmap,
        RecordResource,
        CreateSwapchain,
        Acquire,
        Present,
        Rebuild,
        DrainPresentation
    };

    struct SuboptimalAcquire
    {
    };

    // A scripted native result. Submit and Present accept a not-enqueued result, Present also
    // accepts an error that says whether the image was returned, the waits can time out, and all
    // operations can report an error.
    using Outcome = std::variant<RhiError, detail::NativeNotEnqueued, detail::NativePresentError,
                                 CompletionStatus, AcquireStatus, SuboptimalAcquire, PresentStatus>;

    struct Call
    {
        Operation operation;
        // Timeline value, resource id, descriptor index or requested present mode.
        uint64_t value = 0;
    };

    struct PresentedFrame
    {
        uint64_t generation;
        uint32_t imageIndex;
        uint64_t point;
        std::optional<std::array<float, 4>> color;

        bool operator==(const PresentedFrame&) const = default;
    };

    // Native objects that still exist. Objects kept until exit stay counted.
    struct LiveObjects
    {
        size_t instances = 0;
        size_t devices = 0;
        size_t bindless = 0;
        size_t descriptors = 0;
        size_t storages = 0;
        size_t timestampPages = 0;
        size_t textures = 0;
        size_t buffers = 0;
        size_t pipelines = 0;
        size_t surfaces = 0;
        size_t swapchains = 0;
        size_t swapchainImages = 0;
    };

    struct RecordedConstants
    {
        uint64_t resource;
        BufferRange range;
        std::vector<std::byte> bytes;
    };

    struct RecordedBindings
    {
        std::optional<RecordedConstants> constants;
        std::array<std::byte, shader::bindless::kPushDataSizeBytes> push;
        std::vector<detail::BoundDescriptor> descriptors;
        std::vector<test::RecordedDescriptor> targets;
    };

    struct ComputeProgram
    {
        std::array<uint32_t, 3> threads;
        std::string entry;
        std::vector<std::byte> bytes;
        uint32_t pushSizeBytes;
    };

    struct DispatchBinding
    {
        std::shared_ptr<const ComputeProgram> program;
        size_t bindings;
    };

    struct RecordedTextureBarrier
    {
        TextureTransition transition;
        TextureSubresourceRange range;
    };

    struct RecordedDepthAttachment
    {
        TextureSubresource subresource;
        AttachmentLoadOp load;
        AttachmentStoreOp store;
        float clearDepth;
    };

    struct RecordedRendering
    {
        ColorAttachmentOps color;
        TextureSubresource colorSubresource;
        std::optional<RecordedDepthAttachment> depth;
    };

    // The native side of the fake adapter. It must outlive every instance created from it.
    struct Gpu
    {
        // Makes the nth call of an operation, counted from 1, report the outcome. With andLater,
        // every later call reports it too.
        void Plan(Operation operation, uint64_t call, Outcome outcome, bool andLater = false);
        // The GPU finishes the submitted work through the value.
        void Complete(uint64_t value);
        [[nodiscard]] size_t CountCalls(Operation operation) const;

        std::vector<Call> calls;
        std::vector<PresentedFrame> presented;
        std::vector<RecordedBindings> bindings;
        std::vector<RecordedTextureBarrier> textureBarriers;
        size_t bufferBarriers = 0;
        std::vector<RecordedRendering> renderings;
        std::vector<ColorBlendMode> boundColorBlends;
        std::vector<std::array<uint32_t, 3>> dispatches;
        std::vector<DispatchBinding> dispatchBindings;
        std::vector<DrawArguments> draws;
        std::vector<DrawMeshIndirectArguments> meshDraws;
        detail::ComputeLimits computeLimits{{1024, 1024, 64}, 1024, {65535, 65535, 65535}};
        LiveObjects live;
        TimestampCapabilities clock{TimestampStage::AllCommands, 36, 2.0};
        std::function<void()> timestampProbe;
        uint64_t nextTick = 100;
        // Native rules the shared code broke, such as destroying an object that submitted work
        // still uses.
        std::vector<std::string> violations;
        // Supplies GPU result bytes for the next map when the fake cannot run a shader.
        std::optional<std::vector<std::byte>> nextReadbackBytes;
        std::vector<uint64_t> readbackIds;
        std::map<uint64_t, std::vector<std::byte>> readbackData;
        struct ReadbackFailure
        {
            RhiErrorKind kind;
            void (*diagnostic)();
        };
        std::map<uint64_t, ReadbackFailure> readbackErrors;
        std::optional<ReadbackFailure> timestampReadFailure;
        // The graphics timeline: the last submitted value and the last completed value.
        uint64_t submitted = 0;
        size_t presentAttempts = 0;
        uint64_t completed = 0;
        // A reported device loss ends all work at once.
        bool lost = false;
        // The shared code asked to keep the device and its native children until exit.
        bool retainDevice = false;
        // Called after a native disposition is known, before the shared queue sees the result.
        void (*afterSubmit)() = nullptr;
        void (*presentDiagnostic)() = nullptr;
        void (*drainDiagnostic)() = nullptr;
        void (*waitDiagnostic)() = nullptr;
        bool supportsBindless = true;
        std::optional<MeshShaderLimits> meshShader;
        BindlessDesc bindlessLimits;
        uint64_t maxStorageRangeBytes = 64 * 1024;
        uint64_t maxBufferSize = uint64_t{1} << 28;

        struct Planned
        {
            Operation operation;
            uint64_t call;
            Outcome outcome;
            bool andLater;
        };
        // Logs a call and returns the outcome scripted for it, if any.
        [[nodiscard]] std::optional<Outcome> Record(Operation operation, uint64_t value = 0);
        [[nodiscard]] bool InUse(uint64_t lastUse) const { return lastUse > completed && !lost; }
        void RecordViolation(std::string message) { violations.push_back(std::move(message)); }

        std::vector<Planned> plans;
        // Resources that recorded commands can name, by id, with their last submitted use.
        std::map<uint64_t, uint64_t> resourceUses;
        uint64_t nextResource = 1;
        using DescriptorKey = std::pair<bool, uint32_t>;
        struct DescriptorUse
        {
            DescriptorKind kind;
            uint64_t target;
            uint64_t lastUse = 0;
            bool pending = false;
            BufferRange range{};
            uint32_t strideBytes = 0;
        };
        std::map<DescriptorKey, DescriptorUse> descriptorUses;
    };

    // An instance whose single adapter is the GPU. The instance reports the Vulkan backend kind,
    // which only labels it.
    [[nodiscard]] rhi::Instance CreateInstance(Gpu& gpu);
    [[nodiscard]] rhi::Surface CreateSurface(rhi::Instance& instance);
}
