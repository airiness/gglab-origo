#pragma once

#include <origo/rhi/AdapterInfo.h>

#include <cstdint>
#include <optional>
#include <utility>

namespace origo::rhi
{
    class Device;

    enum class BindlessStrategy
    {
        VulkanMutableV1,
        D3d12DirectV1
    };

    struct BindlessDesc
    {
        // Both capacities include their reserved slots.
        uint32_t resourceCapacity = 65'536;
        uint32_t samplerCapacity = 2'048;
        // Use the same request in AdapterQuery and DeviceDesc to enable mesh pipelines.
        bool meshShader = false;
    };

    struct BindlessInfo
    {
        // Resource index zero is reserved for the null descriptor on all strategies.
        static constexpr uint32_t kReservedResourceSlots = 1;
        // Structured views use a nonzero multiple of four bytes up to this common limit.
        static constexpr uint32_t kMaxStructuredViewStrideBytes = 2048;

        BindlessStrategy strategy;
        uint32_t resourceCapacity;
        uint32_t samplerCapacity;
        uint64_t storageOffsetAlignmentBytes;
        uint64_t maxStorageRangeBytes;
        uint64_t constantOffsetAlignmentBytes;
        uint64_t maxConstantRangeBytes;
        // Present only for a logical device created with mesh support enabled.
        std::optional<MeshShaderLimits> meshShader = {};
    };

    enum class DescriptorKind
    {
        SampledTexture,
        RawBufferSrv,
        StructuredBufferSrv,
        StructuredBufferUav,
        Sampler
    };

    namespace detail
    {
        struct BindingAccess;
        class DeviceDescriptors;
        template <typename Handle, typename Slot> class ResourceRegistry;

        class DescriptorIdentity
        {
        public:
            DescriptorIdentity() = default;
            bool operator==(const DescriptorIdentity&) const = default;

        private:
            template <typename Handle, typename Slot> friend class ResourceRegistry;

            DescriptorIdentity(uint64_t deviceId, uint32_t index, uint64_t generation)
                : m_DeviceId(deviceId), m_Generation(generation), m_Index(index)
            {
            }

            uint64_t m_DeviceId = 0;
            uint64_t m_Generation = 0;
            uint32_t m_Index = 0;
        };

        class DescriptorOwner
        {
        public:
            DescriptorOwner() = default;
            DescriptorOwner(DescriptorOwner&& other) noexcept;
            DescriptorOwner& operator=(DescriptorOwner&& other) noexcept;
            ~DescriptorOwner();

            [[nodiscard]] DescriptorIdentity GetIdentity() const { return m_Identity; }
            void Reset() noexcept;

        private:
            friend class DeviceDescriptors;

            DescriptorOwner(DeviceDescriptors& registry, DescriptorIdentity identity);

            DeviceDescriptors* m_Registry = nullptr;
            DescriptorIdentity m_Identity;
        };
    }

    template <DescriptorKind Kind> class DescriptorHandle
    {
    public:
        DescriptorHandle() = default;
        bool operator==(const DescriptorHandle&) const = default;

    private:
        friend class Device;
        friend class SamplerLease;
        friend struct detail::BindingAccess;
        template <DescriptorKind> friend class OwnedDescriptor;

        explicit DescriptorHandle(detail::DescriptorIdentity identity) : m_Identity(identity) {}

        detail::DescriptorIdentity m_Identity;
    };

    using SamplerHandle = DescriptorHandle<DescriptorKind::Sampler>;

    // A shader data value. Zero is reserved in both descriptor pools.
    template <DescriptorKind Kind> class BindlessIndex
    {
    public:
        BindlessIndex() = default;
        [[nodiscard]] uint32_t GetValue() const { return m_Value; }
        bool operator==(const BindlessIndex&) const = default;

    private:
        friend class Device;

        explicit BindlessIndex(uint32_t value) : m_Value(value) {}

        uint32_t m_Value = 0;
    };

    template <DescriptorKind Kind> class OwnedDescriptor
    {
        static_assert(Kind != DescriptorKind::Sampler);

    public:
        OwnedDescriptor() = default;
        [[nodiscard]] DescriptorHandle<Kind> GetHandle() const
        {
            return DescriptorHandle<Kind>(m_Owner.GetIdentity());
        }
        void Reset() noexcept { m_Owner.Reset(); }

    private:
        friend class Device;
        explicit OwnedDescriptor(detail::DescriptorOwner&& owner) : m_Owner(std::move(owner)) {}

        detail::DescriptorOwner m_Owner;
    };

    class SamplerLease
    {
    public:
        SamplerLease() = default;
        [[nodiscard]] SamplerHandle GetHandle() const
        {
            return SamplerHandle(m_Owner.GetIdentity());
        }
        void Reset() noexcept { m_Owner.Reset(); }

    private:
        friend class Device;
        explicit SamplerLease(detail::DescriptorOwner&& owner) : m_Owner(std::move(owner)) {}

        detail::DescriptorOwner m_Owner;
    };

    enum class SamplerFilter
    {
        Point,
        Linear
    };
    enum class SamplerAddress
    {
        Clamp,
        Repeat
    };
    enum class BuiltinSampler
    {
        PointClamp,
        LinearClamp
    };

    struct SamplerDesc
    {
        SamplerFilter filter = SamplerFilter::Point;
        SamplerAddress addressU = SamplerAddress::Clamp;
        SamplerAddress addressV = SamplerAddress::Clamp;
    };
}
