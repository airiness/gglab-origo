#pragma once

#include <origo/rhi/AdapterSelection.h>
#include <origo/rhi/Device.h>

#include <memory>
#include <optional>
#include <variant>
#include <vector>

namespace origo::rhi
{
    class Surface;

    struct InstanceDesc
    {
        // Enables the native surface extensions. Offscreen runs leave them off.
        bool presentation = false;
    };

    // The capabilities one run needs. Every query also checks the base graphics requirements.
    struct AdapterQuery
    {
        // Graphics and presentation to this surface on one queue. The surface must come from the
        // instance that runs the query.
        const Surface* surface = nullptr;
        // An RGBA8 color target that can be copied into host-visible memory.
        std::optional<TextureDesc> colorReadback;
    };

    class Instance
    {
    public:
        // The calling thread owns the instance and every object created from it.
        [[nodiscard]] static std::variant<Instance, RhiError> Create(const InstanceDesc& desc = {});
        Instance(Instance&&) noexcept;
        // Destroy every surface and device created from this instance first. Development builds
        // check this.
        ~Instance();

        // Instance-wide facts for reports, such as the Vulkan loader version.
        [[nodiscard]] const std::vector<BackendDetail>& GetBackendDetails() const;
        // Reports every adapter in enumeration order with the capabilities this query lacks. A
        // successful call invalidates the AdapterId values of the previous one.
        [[nodiscard]] std::variant<std::vector<AdapterCandidate>, RhiError>
        EnumerateAdapters(const AdapterQuery& query = {});

        [[nodiscard]] std::variant<Device, AdapterRejection, RhiError>
        CreateDevice(const AdapterId& adapter, const DeviceDesc& desc = {});

    private:
        // Objects created from an instance borrow its native state.
        friend class Device;
        friend class Surface;

        struct State;
        explicit Instance(std::unique_ptr<State> state);
        std::unique_ptr<State> m_State;
    };
}
