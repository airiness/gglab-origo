#include "D3D12Diagnostics.h"

#include "D3D12Results.h"

#include <cstddef>
#include <cstdio>
#include <iterator>
#include <vector>

namespace origo::rhi::d3d12
{
    namespace
    {
        template <typename Message, typename Severity, typename ReadMessage>
        void ReportMessages(const char* scope, UINT64 count, UINT64 dropped, Severity warning,
                            ReadMessage read, std::optional<unsigned> allowedWarning = {})
        {
            if (dropped)
            {
                std::fprintf(stderr, "ORIGO_D3D12_VALIDATION %s failed: messages were dropped\n",
                             scope);
            }
            for (UINT64 index = 0; index < count; ++index)
            {
                SIZE_T size = 0;
                auto result = read(index, nullptr, &size);
                if (SUCCEEDED(result) && size >= sizeof(Message))
                {
                    std::vector<std::byte> storage(size);
                    auto* message = reinterpret_cast<Message*>(storage.data());
                    result = read(index, message, &size);
                    if (SUCCEEDED(result))
                    {
                        if (message->Severity <= warning)
                        {
                            const auto id = static_cast<unsigned>(message->ID);
                            const bool allowed =
                                message->Severity == warning && allowedWarning == id;
                            std::fprintf(stderr, "ORIGO_D3D12_VALIDATION %s %s %u %s\n", scope,
                                         allowed ? "allowed warning" : "failed: message", id,
                                         message->pDescription);
                        }
                        continue;
                    }
                }
                std::fprintf(stderr, "ORIGO_D3D12_VALIDATION %s failed: GetMessage %s\n", scope,
                             Code(result).text.c_str());
            }
            std::fprintf(stderr, "ORIGO_D3D12_VALIDATION %s checked %llu\n", scope, count);
        }
    }

    std::optional<RhiError> DeviceDiagnostics::Start(ID3D12Device& device)
    {
        const auto result = device.QueryInterface(IID_PPV_ARGS(&messages));
        if (FAILED(result))
        {
            return RhiError{"ID3D12InfoQueue", scope, Code(result)};
        }
        return {};
    }

    DeviceDiagnostics::~DeviceDiagnostics()
    {
        if (messages)
        {
            ReportMessages<D3D12_MESSAGE>(
                scope, messages->GetNumStoredMessages(),
                messages->GetNumMessagesDiscardedByMessageCountLimit(),
                D3D12_MESSAGE_SEVERITY_WARNING,
                [this](UINT64 index, D3D12_MESSAGE* message, SIZE_T* size)
                { return messages->GetMessage(index, message, size); },
                // The same texture is cleared to two different colors. Without an optimized
                // clear value, this warning concerns clear performance, not correctness.
                D3D12_MESSAGE_ID_CLEARRENDERTARGETVIEW_MISMATCHINGCLEARVALUE);
        }
    }

    std::optional<RhiError> DxgiDiagnostics::Start(ID3D12DeviceFactory& devices)
    {
        wchar_t setting[2]{};
        if (GetEnvironmentVariableW(L"ORIGO_D3D12_DEBUG_LAYER", setting,
                                    static_cast<DWORD>(std::size(setting))) != 1 ||
            setting[0] != L'1')
        {
            return {};
        }

        ComPtr<ID3D12Debug> debug;
        auto result = devices.GetConfigurationInterface(CLSID_D3D12Debug, IID_PPV_ARGS(&debug));
        if (FAILED(result))
        {
            return RhiError{"ID3D12Debug", "enable the Debug Layer before creating devices",
                            Code(result)};
        }
        debug->EnableDebugLayer();
        result = DXGIGetDebugInterface1(0, IID_PPV_ARGS(&messages));
        if (FAILED(result))
        {
            return RhiError{"DXGIGetDebugInterface1", "IDXGIInfoQueue", Code(result)};
        }
        return {};
    }

    DxgiDiagnostics::~DxgiDiagnostics()
    {
        if (messages)
        {
            ReportMessages<DXGI_INFO_QUEUE_MESSAGE>(
                "dxgi", messages->GetNumStoredMessages(DXGI_DEBUG_ALL),
                messages->GetNumMessagesDiscardedByMessageCountLimit(DXGI_DEBUG_ALL),
                DXGI_INFO_QUEUE_MESSAGE_SEVERITY_WARNING,
                [this](UINT64 index, DXGI_INFO_QUEUE_MESSAGE* message, SIZE_T* size)
                { return messages->GetMessage(DXGI_DEBUG_ALL, index, message, size); });
        }
    }
}
