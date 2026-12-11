#include <origo/core/Require.h>
#include <origo/rhi/Instance.h>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <algorithm>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Creates and closes a Vulkan, a D3D12 and again a Vulkan instance in one process. Checks that
// D3D12 loaded the runtime deployed next to this executable and reports the adapters that both
// backends identify by the same LUID.
namespace
{
    namespace rhi = origo::rhi;

    template <typename T> T Take(std::variant<T, rhi::RhiError> result)
    {
        if (const auto* error = std::get_if<rhi::RhiError>(&result))
        {
            auto text = error->operation + ": " + error->message;
            if (error->backendCode)
            {
                text += " (" + error->backendCode->text + ')';
            }
            throw std::runtime_error(text);
        }
        return std::get<T>(std::move(result));
    }

    struct Enumeration
    {
        std::vector<rhi::BackendDetail> details;
        std::vector<rhi::AdapterCandidate> candidates;
    };

    // The instance is closed before this returns.
    Enumeration Enumerate(rhi::BackendKind backend)
    {
        auto instance = Take(rhi::Instance::Create({.backend = backend}));
        origo::core::Require(instance.GetBackendKind() == backend,
                             "instance reports another backend");
        auto candidates = Take(instance.EnumerateAdapters());
        return {instance.GetBackendDetails(), std::move(candidates)};
    }

    const std::string& RequireDetail(const std::vector<rhi::BackendDetail>& details,
                                     std::string_view key)
    {
        const auto detail = std::ranges::find(details, key, &rhi::BackendDetail::key);
        origo::core::Require(detail != details.end(), "missing detail " + std::string(key));
        return detail->value;
    }

    std::filesystem::path GetExecutableDirectory()
    {
        constexpr DWORD kMaxModulePathChars = 32'768;
        std::wstring path(kMaxModulePathChars, L'\0');
        const DWORD length =
            GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
        origo::core::Require(length != 0 && length < path.size(), "executable path unavailable");
        path.resize(length);
        return std::filesystem::path(path).parent_path();
    }

    void CheckRuntime(const std::vector<rhi::BackendDetail>& details)
    {
        const auto& requested = RequireDetail(details, "requestedSdkVersion");
        const auto& loaded = RequireDetail(details, "sdkVersion");
        const auto& core = RequireDetail(details, "corePath");
        std::cout << "D3D12SDKVersion requested " << requested << ", loaded " << loaded << " from "
                  << core << '\n';
        origo::core::Require(requested != "none" && requested == loaded,
                             "the loaded runtime differs from the requested D3D12SDKVersion");
        const std::filesystem::path loadedPath(reinterpret_cast<const char8_t*>(core.c_str()));
        origo::core::Require(std::filesystem::equivalent(loadedPath, GetExecutableDirectory() /
                                                                         "D3D12" / "D3D12Core.dll"),
                             "D3D12Core.dll did not come from this executable's deployment");
    }

    const char* FormatKind(rhi::AdapterKind kind)
    {
        switch (kind)
        {
        case rhi::AdapterKind::Discrete:
            return "discrete";
        case rhi::AdapterKind::Integrated:
            return "integrated";
        case rhi::AdapterKind::Other:
            return "other";
        }
        return "unknown";
    }

    void CompareLuids(const std::vector<rhi::AdapterCandidate>& vulkan,
                      const std::vector<rhi::AdapterCandidate>& d3d12)
    {
        for (const auto& candidate : d3d12)
        {
            const auto& adapter = candidate.adapter;
            origo::core::Require(!adapter.deviceUuid, "D3D12 reported a UUID for " + adapter.name);
            origo::core::Require(adapter.deviceLuid.has_value(),
                                 "D3D12 reported no LUID for " + adapter.name);
            const auto luid = rhi::FormatAdapterLuid(*adapter.deviceLuid);
            std::vector<const rhi::AdapterInfo*> matches;
            for (const auto& other : vulkan)
            {
                if (other.adapter.deviceLuid == adapter.deviceLuid)
                {
                    matches.push_back(&other.adapter);
                }
            }
            // Only a unique match names the same adapter in both backends.
            if (matches.size() == 1)
            {
                std::cout << "Same adapter, LUID " << luid << ": Vulkan \"" << matches[0]->name
                          << "\" (" << FormatKind(matches[0]->kind) << "), D3D12 \"" << adapter.name
                          << "\" (" << FormatKind(adapter.kind) << ")\n";
            }
            else
            {
                std::cout << "No same-adapter result for LUID " << luid << " (" << adapter.name
                          << "): " << matches.size() << " Vulkan matches\n";
            }
        }
    }
}

int main()
{
    try
    {
        const auto vulkan = Enumerate(rhi::BackendKind::Vulkan);
        const auto d3d12 = Enumerate(rhi::BackendKind::D3D12);
        const auto vulkanAgain = Enumerate(rhi::BackendKind::Vulkan);
        std::cout << "Vulkan adapters: " << vulkan.candidates.size()
                  << ", D3D12 adapters: " << d3d12.candidates.size() << '\n';
        origo::core::Require(vulkanAgain.candidates.size() == vulkan.candidates.size(),
                             "Vulkan lists other adapters after the D3D12 instance closed");
        CheckRuntime(d3d12.details);
        CompareLuids(vulkan.candidates, d3d12.candidates);
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
