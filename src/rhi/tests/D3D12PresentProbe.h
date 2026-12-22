#pragma once

struct IDXGIFactory6;
struct ID3D12Device10;

namespace origo::rhi
{
    class Device;

    namespace tests
    {
        // CPU cases stop at native creation. The caller owns this record for the factory's lifetime.
        struct DxgiProbe
        {
            long queryResult = 0;
            bool supported = false;
            unsigned queries = 0;
            unsigned creates = 0;
            unsigned flags = 0;
        };

        [[nodiscard]] IDXGIFactory6* MakeRecordingFactory(IDXGIFactory6* factory);
        [[nodiscard]] IDXGIFactory6* MakeProbeFactory(DxgiProbe& probe);
        [[nodiscard]] ID3D12Device10* MakeProbeDevice();

        void ObserveDxgiPresentation(Device& device);
        [[nodiscard]] bool CheckDxgiPresentation();
    }
}
