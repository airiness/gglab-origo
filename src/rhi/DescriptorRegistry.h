#pragma once

#include "ResourceRegistry.h"

namespace origo::rhi::detail
{
    struct DescriptorSlot : ResourceUse
    {
        [[nodiscard]] ResourceUse* Target() const
        {
            return texture ? static_cast<ResourceUse*>(texture) : buffer;
        }

        DescriptorKind kind;
        uint32_t physicalIndex = 0;
        size_t leases = 0;
        size_t samplerKey = 0;
        bool builtin = false;
        TextureSlot* texture = nullptr;
        uint32_t mip = 0;
        BufferSlot* buffer = nullptr;
        BufferViewRange range;
        uint32_t strideBytes = 0;
        std::string debugName;
        std::unique_ptr<DescriptorBackend> payload;
    };

#if ORIGO_DEVELOPMENT_BUILD
    struct DescriptorPoolStats
    {
        uint32_t capacity;
        uint32_t reserved;
        uint32_t free;
        uint32_t active;
        uint32_t retiring;
        uint32_t peak;
        uint64_t exhaustions;
    };

    struct DescriptorSnapshot
    {
        DescriptorKind kind;
        uint64_t generation;
        std::string debugName;
        std::string resourceName;
        bool retiring;
        bool pending;
        uint64_t lastSubmittedUse;
        bool resourceRetiring;
        size_t resourcePins;
    };
#endif

    class DeviceDescriptors
    {
    public:
        DeviceDescriptors(Device::Impl& owner, uint64_t id,
                          std::unique_ptr<BindlessBackend> backend);
        [[nodiscard]] std::optional<RhiError> Initialize();
        [[nodiscard]] BindlessInfo GetInfo() const { return m_Info; }
        [[nodiscard]] BindlessBackend& GetBackend() { return *m_Backend; }
        [[nodiscard]] std::variant<DescriptorOwner, RhiError>
        CreateView(TextureHandle texture, uint32_t mip, std::string_view debugName);
        [[nodiscard]] std::variant<DescriptorOwner, RhiError>
        CreateView(DescriptorKind kind, BufferHandle buffer, BufferViewRange range,
                   uint32_t strideBytes, std::string_view debugName);
        [[nodiscard]] std::variant<DescriptorOwner, RhiError>
        AcquireSampler(const SamplerDesc& desc);
        [[nodiscard]] std::variant<DescriptorIdentity, RhiError>
        GetBuiltinSampler(BuiltinSampler sampler) const;
        [[nodiscard]] DescriptorSlot* Find(DescriptorKind kind, DescriptorIdentity identity);
        void Collect(uint64_t completed);
        void RetainNativeUntilExit();
        void Close();
        void RecordBindings(CommandStorage& storage, const PreparedBindings& bindings,
                            BindPoint point);

#if ORIGO_DEVELOPMENT_BUILD
        [[nodiscard]] DescriptorPoolStats GetStats(bool samplers) const;
        [[nodiscard]] std::optional<DescriptorSnapshot> Inspect(bool samplers,
                                                                uint32_t index) const;
#endif

    private:
        friend class DescriptorOwner;
        friend struct RhiTestAccess;

        struct Pool
        {
            explicit Pool(uint32_t capacity, uint32_t reserved);
            [[nodiscard]] uint32_t Take();
            void Publish();
            void Retire();
            void Release(uint32_t index) noexcept;

            std::vector<uint32_t> free;
            uint32_t capacity;
            uint32_t reserved;
            uint32_t active = 0;
            uint32_t retiring = 0;
#if ORIGO_DEVELOPMENT_BUILD
            uint32_t peak = 0;
            uint64_t exhaustions = 0;
#endif
        };

        static constexpr size_t kLinearFilterBit = 1 << 0;
        static constexpr size_t kRepeatUBit = 1 << 1;
        static constexpr size_t kRepeatVBit = 1 << 2;
        static constexpr size_t kSamplerCacheSize =
            (kLinearFilterBit | kRepeatUBit | kRepeatVBit) + 1;

        [[nodiscard]] static std::optional<size_t> GetSamplerKey(const SamplerDesc& desc);
        [[nodiscard]] Pool& GetPool(DescriptorKind kind);
        [[nodiscard]] std::variant<DescriptorIdentity, RhiError>
        Publish(DescriptorSlot slot, const char* operation, const SamplerDesc* sampler = nullptr);
        static void ReleasePayload(DescriptorSlot& slot) noexcept;
        void Reclaim(DescriptorSlot& slot) noexcept;
        void Release(DescriptorIdentity identity) noexcept;

        Device::Impl& m_Owner;
        std::unique_ptr<BindlessBackend> m_Backend;
        BindlessInfo m_Info;
        ResourceRegistry<DescriptorIdentity, DescriptorSlot> m_Registry;
        Pool m_Resources;
        Pool m_Samplers;
        std::array<DescriptorIdentity, kSamplerCacheSize> m_SamplerCache{};
    };
}
