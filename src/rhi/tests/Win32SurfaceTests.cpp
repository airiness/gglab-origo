#include <origo/core/Require.h>
#include <origo/rhi/win32/Surface.h>
#include <origo/rhi/test/ResultTestSupport.h>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#if ORIGO_RHI_HAS_VULKAN
#include <vulkan/vulkan.h>
#include <vulkan/vulkan_win32.h>
#endif

#include <algorithm>
#include <iostream>
#include <span>
#include <string_view>
#include <type_traits>
#include <vector>

namespace
{
    using namespace origo::rhi;
    using origo::core::Require;
    using tests::Take;
    template <typename T>
    concept HasCreationMember = requires(Instance& instance) { T::Create(instance, {}); };

    static_assert(!HasCreationMember<Surface>);
    using Create = std::variant<Surface, RhiError> (*)(Instance&, Win32WindowHandle);
    static_assert(std::is_same_v<decltype(&win32::CreateSurface), Create>);

    struct Window
    {
        HINSTANCE module = GetModuleHandleW(nullptr);
        HWND handle = CreateWindowExW(0, L"STATIC", L"Surface", WS_POPUP, 0, 0, 32, 32, nullptr,
                                      nullptr, module, nullptr);
        ~Window() { DestroyWindow(handle); }
    };

    void CheckDisabled(BackendKind backend, const Window& window)
    {
        auto instance = Take(Instance::Create({backend, false}));
        auto result = win32::CreateSurface(instance, {window.handle, window.module});
        const auto& error = std::get<RhiError>(result);
        Require(error.kind == RhiErrorKind::InvalidUsage && !error.backendCode &&
                    error.operation == "surface creation" &&
                    error.message.find("without presentation") != std::string::npos,
                FormatError(error));
    }
}

#if ORIGO_RHI_HAS_VULKAN
// Substitute loader entry points only in this executable. No synthetic handle reaches a driver.
namespace
{
    constexpr auto kCommon = VK_KHR_SURFACE_EXTENSION_NAME;
    constexpr auto kPlatform = VK_KHR_WIN32_SURFACE_EXTENSION_NAME;
    struct Calls
    {
        std::vector<VkExtensionProperties> available;
        uint32_t extensionQueries = 0;
        VkResult enumeration = VK_SUCCESS;
        VkResult instance = VK_SUCCESS;
        VkResult surface = VK_SUCCESS;
        VkResult adapters = VK_SUCCESS;
        std::string order;
    };
    Calls calls;
    const auto kInstance = reinterpret_cast<VkInstance>(&calls.instance);
    const auto kSurface = reinterpret_cast<VkSurfaceKHR>(&calls.surface);

    void CheckFailure(const RhiError& error, std::string_view operation, VkResult result)
    {
        Require(error.kind == RhiErrorKind::Backend && error.operation == operation &&
                    error.backendCode && error.backendCode->type == "VkResult" &&
                    error.backendCode->value == result,
                FormatError(error));
        std::cout << FormatError(error) << '\n';
    }

    void CheckMissing(bool common, bool platform)
    {
        calls = {};
        if (common)
        {
            calls.available.push_back({VK_KHR_SURFACE_EXTENSION_NAME});
        }
        if (platform)
        {
            calls.available.push_back({VK_KHR_WIN32_SURFACE_EXTENSION_NAME});
        }
        auto result = Instance::Create({BackendKind::Vulkan, true});
        Require(calls.order.empty(), "called vkCreateInstance with missing extensions");
        const auto& error = std::get<RhiError>(result);
        Require(error.kind == RhiErrorKind::Backend && !error.backendCode &&
                    error.operation == "instance creation" &&
                    (error.message.find(kCommon) == std::string::npos) == common &&
                    (error.message.find(kPlatform) == std::string::npos) == platform,
                FormatError(error));
        std::cout << FormatError(error) << '\n';
    }

    void CheckCreation(const Window& window)
    {
        CheckMissing(true, false);
        CheckMissing(false, true);
        CheckMissing(false, false);
        calls.available = {{VK_KHR_SURFACE_EXTENSION_NAME}, {VK_KHR_WIN32_SURFACE_EXTENSION_NAME}};
        calls.enumeration = VK_ERROR_OUT_OF_HOST_MEMORY;
        CheckFailure(std::get<RhiError>(Instance::Create({BackendKind::Vulkan, true})),
                     "vkEnumerateInstanceExtensionProperties", calls.enumeration);
        Require(calls.order.empty(), "created an instance despite enumeration failure");
        calls.enumeration = VK_SUCCESS;
        calls.instance = VK_ERROR_INITIALIZATION_FAILED;
        CheckFailure(std::get<RhiError>(Instance::Create({BackendKind::Vulkan, true})),
                     "vkCreateInstance", calls.instance);
        Require(calls.order == "create ", "destroyed a failed instance");
        calls.instance = VK_SUCCESS;

        for (auto result : {VK_ERROR_OUT_OF_HOST_MEMORY, VK_SUCCESS})
        {
            calls.order.clear();
            {
                auto instance = Take(Instance::Create({BackendKind::Vulkan, true}));
                const Win32WindowHandle handle{window.handle, window.module};
                calls.surface = VK_ERROR_NATIVE_WINDOW_IN_USE_KHR;
                CheckFailure(std::get<RhiError>(win32::CreateSurface(instance, handle)),
                             "vkCreateWin32SurfaceKHR", calls.surface);
                Require(calls.order == "create surface ", "destroyed a failed surface");
                calls.surface = VK_SUCCESS;
                calls.adapters = result;
                {
                    auto surface = Take(win32::CreateSurface(instance, handle));
                    auto queried = instance.EnumerateAdapters({&surface});
                    if (result == VK_SUCCESS)
                    {
                        Require(Take(std::move(queried)).empty(), "unexpected candidate");
                    }
                    else
                    {
                        CheckFailure(std::get<RhiError>(queried), "vkEnumeratePhysicalDevices",
                                     result);
                    }
                }
                Require(IsWindow(window.handle), "the backend destroyed the host window");
                Require(calls.order == "create surface surface enumerate release ",
                        "surface was not released exactly once before instance destruction");
            }
            Require(calls.order == "create surface surface enumerate release destroy ",
                    "invalid instance lifetime");
            std::cout << calls.order << '\n';
        }
    }
}

extern "C" VKAPI_ATTR VkResult VKAPI_CALL vkEnumerateInstanceExtensionProperties(
    const char*, uint32_t* count, VkExtensionProperties* properties)
{
    ++calls.extensionQueries;
    if (properties)
    {
        Require(*count >= calls.available.size(), "extension array too small");
        std::ranges::copy(calls.available, properties);
    }
    *count = static_cast<uint32_t>(calls.available.size());
    return calls.enumeration;
}

extern "C" VKAPI_ATTR VkResult VKAPI_CALL vkCreateInstance(const VkInstanceCreateInfo* info,
                                                           const VkAllocationCallbacks*,
                                                           VkInstance* instance)
{
    calls.order += "create ";
    if (!calls.available.empty())
    {
        const std::span names(info->ppEnabledExtensionNames, info->enabledExtensionCount);
        Require(names.size() == 2 && std::ranges::count(names, std::string_view(kCommon)) == 1 &&
                    std::ranges::count(names, std::string_view(kPlatform)) == 1,
                "unexpected required extensions");
    }
    else
    {
        Require(info->enabledExtensionCount == 0, "offscreen instance requested extensions");
    }
    *instance = kInstance;
    return calls.instance;
}

extern "C" VKAPI_ATTR void VKAPI_CALL vkDestroyInstance(VkInstance instance,
                                                        const VkAllocationCallbacks*)
{
    Require(instance == kInstance, "wrong instance");
    calls.order += "destroy ";
}

extern "C" VKAPI_ATTR VkResult VKAPI_CALL
vkCreateWin32SurfaceKHR(VkInstance instance, const VkWin32SurfaceCreateInfoKHR* info,
                        const VkAllocationCallbacks*, VkSurfaceKHR* surface)
{
    Require(instance == kInstance && IsWindow(info->hwnd) &&
                info->hinstance == GetModuleHandleW(nullptr),
            "wrong instance or window");
    calls.order += "surface ";
    *surface = kSurface;
    return calls.surface;
}

extern "C" VKAPI_ATTR void VKAPI_CALL vkDestroySurfaceKHR(VkInstance instance, VkSurfaceKHR surface,
                                                          const VkAllocationCallbacks*)
{
    Require(instance == kInstance && surface == kSurface, "wrong surface");
    calls.order += "release ";
}

extern "C" VKAPI_ATTR VkResult VKAPI_CALL vkEnumeratePhysicalDevices(VkInstance, uint32_t* count,
                                                                     VkPhysicalDevice*)
{
    calls.order += "enumerate ";
    *count = 0;
    return calls.adapters;
}
#endif

int main()
{
    try
    {
        const Window window;
        Require(IsWindow(window.handle), "expected a valid host window");
#if ORIGO_RHI_HAS_VULKAN
        CheckDisabled(BackendKind::Vulkan, window);
        Require(!calls.extensionQueries && calls.order == "create destroy ",
                "offscreen instance queried extensions or attempted native surface creation");
        CheckCreation(window);
#endif
#if ORIGO_RHI_HAS_D3D12
        CheckDisabled(BackendKind::D3D12, window);
        auto instance = Take(Instance::Create({BackendKind::D3D12, true}));
        {
            [[maybe_unused]] auto surface =
                Take(win32::CreateSurface(instance, {window.handle, window.module}));
        }
        Require(IsWindow(window.handle), "DXGI took ownership of the window");
#endif
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
