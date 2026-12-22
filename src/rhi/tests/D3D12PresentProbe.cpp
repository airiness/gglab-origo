#include "D3D12PresentProbe.h"

// Use the SDK's C interfaces for narrow COM test doubles. Only the calls made by the
// swapchain backend are implemented. No native object's method table is modified.
#define CINTERFACE
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <d3d12.h>
#include <dxgi1_6.h>

#include <cstdio>

namespace origo::rhi::tests
{
    namespace
    {
        // All calls, including teardown, run on the test's window thread.
        template <typename Interface, typename Object> struct ProbeObject : Interface
        {
            static ULONG STDMETHODCALLTYPE AddRef(Interface* self)
            {
                return ++static_cast<Object*>(self)->references;
            }

            static ULONG STDMETHODCALLTYPE Release(Interface* self)
            {
                auto* object = static_cast<Object*>(self);
                const auto count = --object->references;
                if (!count)
                {
                    delete object;
                }
                return count;
            }

            ULONG references = 1;
        };

        struct Chain : ProbeObject<IDXGISwapChain3, Chain>
        {
            explicit Chain(IDXGISwapChain3* swapchain) : native(swapchain)
            {
                static IDXGISwapChain3Vtbl methods{.QueryInterface = Query,
                                                   .AddRef = AddRef,
                                                   .Release = Release,
                                                   .Present = Present,
                                                   .GetBuffer = GetBuffer,
                                                   .ResizeBuffers = Resize,
                                                   .GetCurrentBackBufferIndex = Index};
                lpVtbl = &methods;
            }
            ~Chain() { IDXGISwapChain3_Release(native); }

            static HRESULT STDMETHODCALLTYPE Query(IDXGISwapChain3* self, REFIID id, void** out)
            {
                if (id != IID_IDXGISwapChain3 && id != IID_IDXGISwapChain1 && id != IID_IUnknown)
                {
                    *out = nullptr;
                    return E_NOINTERFACE;
                }
                *out = self;
                AddRef(self);
                return S_OK;
            }

            static HRESULT STDMETHODCALLTYPE Present(IDXGISwapChain3* self, UINT interval,
                                                     UINT flags)
            {
                std::printf("DXGI Present: interval %u, flags %u\n", interval, flags);
                return IDXGISwapChain3_Present(static_cast<Chain*>(self)->native, interval, flags);
            }

            static HRESULT STDMETHODCALLTYPE Resize(IDXGISwapChain3* self, UINT count, UINT width,
                                                    UINT height, DXGI_FORMAT format, UINT flags)
            {
                std::printf("DXGI ResizeBuffers: %ux%u, flags %u\n", width, height, flags);
                return IDXGISwapChain3_ResizeBuffers(static_cast<Chain*>(self)->native, count,
                                                     width, height, format, flags);
            }

            static HRESULT STDMETHODCALLTYPE GetBuffer(IDXGISwapChain3* self, UINT index, REFIID id,
                                                       void** out)
            {
                return IDXGISwapChain3_GetBuffer(static_cast<Chain*>(self)->native, index, id, out);
            }

            static UINT STDMETHODCALLTYPE Index(IDXGISwapChain3* self)
            {
                return IDXGISwapChain3_GetCurrentBackBufferIndex(static_cast<Chain*>(self)->native);
            }

            IDXGISwapChain3* native;
        };

        struct Factory : ProbeObject<IDXGIFactory6, Factory>
        {
            Factory(IDXGIFactory6* factory, DxgiProbe* probe) : native(factory), probe(probe)
            {
                static IDXGIFactory6Vtbl methods{.AddRef = AddRef,
                                                 .Release = Release,
                                                 .MakeWindowAssociation = Associate,
                                                 .CreateSwapChainForHwnd = Create,
                                                 .CheckFeatureSupport = Check};
                lpVtbl = &methods;
                if (native)
                {
                    IDXGIFactory6_AddRef(native);
                }
            }
            ~Factory()
            {
                if (native)
                {
                    IDXGIFactory6_Release(native);
                }
            }

            static HRESULT STDMETHODCALLTYPE Check(IDXGIFactory6* self, DXGI_FEATURE feature,
                                                   void* data, UINT size)
            {
                auto& factory = *static_cast<Factory*>(self);
                if (factory.probe)
                {
                    ++factory.probe->queries;
                }
                auto* supported = static_cast<BOOL*>(data);
                if (feature != DXGI_FEATURE_PRESENT_ALLOW_TEARING || !data ||
                    size != sizeof(BOOL) || *supported != FALSE)
                {
                    return E_INVALIDARG;
                }
                if (auto* probe = factory.probe)
                {
                    *supported = probe->supported;
                    return probe->queryResult;
                }
                const auto result =
                    IDXGIFactory6_CheckFeatureSupport(factory.native, feature, data, size);
                std::printf("DXGI CheckFeatureSupport: PRESENT_ALLOW_TEARING %s\n",
                            FAILED(result) ? "failed" : (*supported ? "yes" : "no"));
                std::fflush(stdout);
                return result;
            }

            static HRESULT STDMETHODCALLTYPE
            Create(IDXGIFactory6* self, IUnknown* queue, HWND window,
                   const DXGI_SWAP_CHAIN_DESC1* desc,
                   const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* fullscreen, IDXGIOutput* output,
                   IDXGISwapChain1** out)
            {
                auto& factory = *static_cast<Factory*>(self);
                if (auto* probe = factory.probe)
                {
                    ++probe->creates;
                    probe->flags = desc->Flags;
                    return E_ABORT;
                }
                std::printf("DXGI CreateSwapChainForHwnd: %ux%u, flags %u\n", desc->Width,
                            desc->Height, desc->Flags);
                IDXGISwapChain1* created = nullptr;
                auto result = IDXGIFactory6_CreateSwapChainForHwnd(
                    factory.native, queue, window, desc, fullscreen, output, &created);
                if (FAILED(result))
                {
                    return result;
                }
                IDXGISwapChain3* chain = nullptr;
                result = IDXGISwapChain1_QueryInterface(created, IID_IDXGISwapChain3,
                                                        reinterpret_cast<void**>(&chain));
                IDXGISwapChain1_Release(created);
                if (SUCCEEDED(result))
                {
                    // IDXGISwapChain3 inherits the complete IDXGISwapChain1 ABI.
                    IDXGISwapChain3* recorded = new Chain(chain);
                    *out = reinterpret_cast<IDXGISwapChain1*>(recorded);
                }
                return result;
            }

            static HRESULT STDMETHODCALLTYPE Associate(IDXGIFactory6* self, HWND window, UINT flags)
            {
                return IDXGIFactory6_MakeWindowAssociation(static_cast<Factory*>(self)->native,
                                                           window, flags);
            }

            IDXGIFactory6* native;
            DxgiProbe* probe;
        };

        struct ProbeDevice : ProbeObject<ID3D12Device10, ProbeDevice>
        {
            ProbeDevice()
            {
                static ID3D12Device10Vtbl methods{
                    .AddRef = AddRef, .Release = Release, .GetDeviceRemovedReason = RemovalReason};
                lpVtbl = &methods;
            }

            static HRESULT STDMETHODCALLTYPE RemovalReason(ID3D12Device10*) { return S_OK; }
        };
    }

    IDXGIFactory6* MakeRecordingFactory(IDXGIFactory6* factory)
    {
        return new Factory(factory, nullptr);
    }

    IDXGIFactory6* MakeProbeFactory(DxgiProbe& probe)
    {
        return new Factory(nullptr, &probe);
    }

    ID3D12Device10* MakeProbeDevice()
    {
        return new ProbeDevice;
    }
}
