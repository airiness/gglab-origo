#include "D3D12PresentProbe.h"

#include "../d3d12/D3D12Device.h"
#include "../d3d12/D3D12Instance.h"
#include "RhiTestAccess.h"
#include "SwapchainTestSupport.h"

#include <origo/core/Require.h>

#include <iostream>
#include <stdexcept>

namespace origo::rhi::tests
{
    using origo::core::Require;

    void ObserveDxgiPresentation(Device& device)
    {
        auto& native = static_cast<d3d12::Device&>(detail::RhiTestAccess::GetDeviceBackend(device));
        auto& factory = native.instance.factory;
        factory.Attach(MakeRecordingFactory(factory.Get()));
    }

    namespace
    {
        RhiError TryCreate(PresentMode mode, DxgiProbe& probe)
        {
            d3d12::Instance instance;
            instance.factory.Attach(MakeProbeFactory(probe));
            d3d12::Device device(instance);
            device.device.Attach(MakeProbeDevice());
            d3d12::Surface surface(nullptr);
            auto result = device.CreateSwapchain(surface, {kClientExtent, mode});
            const auto* error = std::get_if<RhiError>(&result);
            Require(error, "the controlled factory never creates a swapchain");
            std::cout << GetPresentModeName(mode) << ": queries " << probe.queries << ", creates "
                      << probe.creates << ", flags " << probe.flags << ": " << FormatError(*error)
                      << std::endl;
            return *error;
        }

        void CheckQueryFailure(HRESULT result, RhiErrorKind kind, bool supported)
        {
            DxgiProbe probe{.queryResult = result, .supported = supported};
            const auto error = TryCreate(PresentMode::Immediate, probe);
            Require(probe.queries == 1 && !probe.creates && error.kind == kind &&
                        error.operation == "IDXGIFactory5::CheckFeatureSupport" &&
                        error.backendCode && error.backendCode->type == "HRESULT" &&
                        error.backendCode->value == result,
                    "a failed tearing query was lost or treated as lack of support");
        }

        void CheckCreation(PresentMode mode, unsigned queries, UINT flags)
        {
            DxgiProbe probe{.supported = true};
            const auto error = TryCreate(mode, probe);
            Require(probe.queries == queries && probe.creates == 1 && probe.flags == flags &&
                        error.operation == "IDXGIFactory2::CreateSwapChainForHwnd" &&
                        error.backendCode && error.backendCode->value == E_ABORT &&
                        error.message.find(GetPresentModeName(mode)) != std::string::npos,
                    "wrong DXGI query count, creation arguments or failure diagnostic");
        }
    }

    bool CheckDxgiPresentation()
    {
        try
        {
            DxgiProbe absent;
            const auto error = TryCreate(PresentMode::Immediate, absent);
            Require(absent.queries == 1 && !absent.creates && !error.backendCode &&
                        error.kind == RhiErrorKind::Backend &&
                        error.operation == "create swapchain" &&
                        error.message == "DXGI does not support tearing for IMMEDIATE",
                    "unsupported tearing was not rejected before creation");
            CheckQueryFailure(E_FAIL, RhiErrorKind::Backend, false);
            CheckQueryFailure(DXGI_ERROR_DEVICE_REMOVED, RhiErrorKind::DeviceLost, true);
            CheckCreation(PresentMode::Immediate, 1, DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING);
            CheckCreation(PresentMode::Fifo, 0, 0);
            DxgiProbe mailbox;
            Require(TryCreate(PresentMode::Mailbox, mailbox).kind == RhiErrorKind::InvalidUsage &&
                        !mailbox.queries && !mailbox.creates,
                    "MAILBOX must fail without a tearing query or native creation");
            return true;
        }
        catch (const std::exception& error)
        {
            std::cerr << error.what() << '\n';
            return false;
        }
    }
}
