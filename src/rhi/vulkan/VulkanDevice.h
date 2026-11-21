#pragma once

#include <origo/rhi/Device.h>

#include "VulkanInstance.h"

#include <list>

namespace origo::rhi::vulkan
{
    constexpr uint32_t kRgba8BytesPerTexel = 4;
    constexpr VkImageUsageFlags kColorTargetUsage =
        VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;

    [[nodiscard]] uint64_t TakeObjectId();
    [[nodiscard]] RhiError UsageError(const char* operation, const char* message);
    [[nodiscard]] bool IsColorTexture(const TextureDesc& desc);
    [[nodiscard]] std::optional<RhiError> CheckColorReadback(const PhysicalAdapter& gpu,
                                                             const TextureDesc& desc,
                                                             std::vector<std::string>& reasons);
    [[nodiscard]] bool IsCopyRowPitch(uint32_t pitch, uint64_t rowBytes);
    [[nodiscard]] uint64_t GetCopySize(const TextureDesc& desc, uint32_t rowPitchBytes);

    // A batch retains shared references to the native allocations it has recorded. Destroying
    // the public owner leaves those references to keep the allocation alive.
    struct ResourceUse
    {
        uint64_t lastSubmittedUse = 0;
    };

    struct CommandStorage
    {
        VkCommandPool pool = VK_NULL_HANDLE;
        VkCommandBuffer commands = VK_NULL_HANDLE;
        uint64_t lastSubmission = 0;
    };
}

namespace origo::rhi
{
    struct Device::State
    {
        explicit State(Instance::State& owner);
        ~State();

        void CheckThread() const;
        [[nodiscard]] RhiError Error(const char* operation, const char* message, VkResult result,
                                     bool executionUnknown = false);
        [[nodiscard]] std::optional<RhiError> Drain();

        vulkan::Borrowed<Instance::State> instance;
        VkDevice device = VK_NULL_HANDLE;
        VkPhysicalDeviceMemoryProperties memory{};
        VkExtent2D maxColorExtent{};
        VkDeviceSize maxBufferSize = 0;
        AdapterInfo adapter;
        size_t liveChildren = 0;
        std::optional<RhiError> fault;
        bool drained = false;
        bool retainNative = false;
        Queue graphics;
    };

    struct Texture::State : vulkan::ResourceUse
    {
        State(Device::State& owner, TextureDesc desc) : owner(owner), desc(desc) {}
        ~State();

        Device::State& owner;
        TextureDesc desc;
        VkImage image = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
    };

    struct Buffer::State : vulkan::ResourceUse
    {
        struct Copy
        {
            TextureDesc texture;
            BufferImageLayout layout;
            size_t sizeBytes;
            uint64_t serial;
            uint64_t completion = 0;
            bool hostReadBarrier = false;
        };

        State(Device::State& owner, uint64_t size) : owner(owner), sizeBytes(size) {}
        ~State();

        Device::State& owner;
        uint64_t sizeBytes;
        uint64_t id = vulkan::TakeObjectId();
        uint64_t copySerial = 0;
        VkBuffer buffer = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        bool coherent = false;
        bool mapped = false;
        std::optional<Copy> latestCopy;
    };

    struct Queue::State
    {
        enum class Recording
        {
            Open,
            Executable,
            Invalid
        };

        struct Batch
        {
            uint64_t value;
            size_t storage;
            Recording recording = Recording::Open;
            bool rendering = false;
            std::vector<std::shared_ptr<vulkan::ResourceUse>> uses;
            // These pointers are kept alive by uses and are only consumed at batch settlement.
            std::vector<Buffer::State*> readbacks;

            void Use(const std::shared_ptr<vulkan::ResourceUse>& resource);
            [[nodiscard]] bool Uses(const vulkan::ResourceUse* resource) const;
        };

        explicit State(Device::State& owner) : owner(owner) {}
        ~State();

        [[nodiscard]] std::variant<size_t, RhiError> AcquireStorage();
        void CompleteThrough(uint64_t value);
        [[nodiscard]] std::optional<RhiError> Poll();
        [[nodiscard]] std::variant<CompletionStatus, RhiError> Wait(uint64_t value,
                                                                    uint64_t timeoutNs);
        [[nodiscard]] VkCommandBuffer Commands() const;
        void Settle(bool enqueued);
        void Quarantine();

        Device::State& owner;
        VkQueue queue = VK_NULL_HANDLE;
        VkSemaphore timeline = VK_NULL_HANDLE;
        uint32_t familyIndex = 0;
        uint64_t id = vulkan::TakeObjectId();
        uint64_t submitted = 0;
        uint64_t completed = 0;
        std::vector<vulkan::CommandStorage> storages;
        // Submitted batches are ordered by timeline. A pending batch, when present, is last.
        std::list<Batch> batches;
        bool pending = false;
    };
}
