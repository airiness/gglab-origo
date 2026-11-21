#pragma once

#include <origo/rhi/Instance.h>
#include <origo/rhi/Surface.h>

#include "VulkanAdapters.h"

#include <origo/core/DevAssert.h>

#if ORIGO_DEVELOPMENT_BUILD
#include <thread>
#endif
#include <variant>
#include <vector>

namespace origo::rhi::vulkan
{
    // Development builds count the objects that borrow an owner's state, so that destroying the
    // owner first is reported.
    struct BorrowCount
    {
#if ORIGO_DEVELOPMENT_BUILD
        size_t live = 0;
#endif
    };

    // A borrowed owner state whose type has a `BorrowCount borrowers` member.
    template <class Owner> class Borrowed
    {
    public:
        explicit Borrowed(Owner& owner) : m_Owner(&owner)
        {
#if ORIGO_DEVELOPMENT_BUILD
            ++owner.borrowers.live;
#endif
        }
        Borrowed(const Borrowed&) = delete;
        Borrowed& operator=(const Borrowed&) = delete;
        ~Borrowed()
        {
#if ORIGO_DEVELOPMENT_BUILD
            --m_Owner->borrowers.live;
#endif
        }

        [[nodiscard]] Owner& operator*() const { return *m_Owner; }
        [[nodiscard]] Owner* operator->() const { return m_Owner; }

    private:
        Owner* m_Owner;
    };

    // The platform's surface source defines it.
    [[nodiscard]] const char* GetPlatformSurfaceExtension();
}

namespace origo::rhi
{
    struct Instance::State
    {
        ~State();

        // Returns the adapter that `id` names, or an error for an id from another instance or an
        // earlier enumeration.
        [[nodiscard]] std::variant<vulkan::PhysicalAdapter, RhiError>
        FindAdapter(const AdapterId& id) const;

        vulkan::UniqueInstance instance;
        ApiVersion loaderVersion{};
        // Enabled instance extensions. Every name has static storage duration.
        std::vector<const char*> extensions;
        // The adapters of the latest enumeration, with the details its query reported, indexed
        // by AdapterId.
        std::vector<vulkan::PhysicalAdapter> adapters;
        uint64_t enumeration = 0;
        // Set when a borrower kept native objects whose GPU use was never confirmed complete.
        // Those objects and the instance then stay alive until process exit.
        bool retainUntilExit = false;
        vulkan::BorrowCount borrowers;
#if ORIGO_DEVELOPMENT_BUILD
        std::thread::id ownerThread = std::this_thread::get_id();
#endif
    };

    struct Surface::State
    {
        explicit State(Instance::State& owner) : instance(owner) {}
        ~State();

        vulkan::Borrowed<Instance::State> instance;
        VkSurfaceKHR surface = VK_NULL_HANDLE;
        vulkan::BorrowCount borrowers;
    };
}
