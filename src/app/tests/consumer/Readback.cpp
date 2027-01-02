#include "Device.h"

#include <cstring>
#include <format>
#include <fstream>

namespace consumer
{
    Readback::Readback(rhi::Device& gpu)
        : device(gpu), color(Take(device.CreateTexture(desc))), state(color.GetHandle()),
          footprint(Take(device.GetCopyFootprint(desc))),
          buffer(Take(device.CreateReadbackBuffer(footprint.sizeBytes))), host(buffer.GetHandle())
    {
    }

    rg::TextureVersion Readback::Import()
    {
        auto version =
            graph.ImportTexture(desc.debugName, color.GetHandle(), desc, state.GetSnapshot());
        imports.push_back({version.GetResourceIndex(), state});
        return version;
    }

    void Readback::Copy(rg::TextureVersion source)
    {
        const auto target =
            graph.ImportBuffer("Host", buffer.GetHandle(),
                               Take(device.GetBufferDesc(buffer.GetHandle())), host.GetSnapshot());
        imports.push_back({target.GetResourceIndex(), host});
        const auto pass = graph.AddPass("Read pixels", rg::PassKind::Copy);
        const auto read = graph.Read(pass, source, {rg::Usage::CopySource}, rg::TextureRange{});
        std::array<rhi::BufferRange, kExtent.height> rows;
        for (size_t row = 0; row < rows.size(); ++row)
        {
            rows[row] = {row * footprint.rowPitchBytes, kExtent.width * sizeof(Pixel)};
        }
        const auto write = graph.Write(pass, target, {rg::Usage::CopyDestination}, rows,
                                       rg::WriteCoverage::FullOverwrite);
        callbacks.push_back(
            {pass, rg::CopyCallback{[this, read, write](rg::CopyContext& copy)
                                    {
                                        if (auto error = copy.CopyTextureToReadback(
                                                read, write.token, {0, footprint.rowPitchBytes}))
                                        {
                                            throw std::runtime_error(rhi::FormatError(*error));
                                        }
                                    }}});
        graph.Export(write.version, {rg::Usage::HostRead}, rows);
    }

    void Readback::Check(const rg::SubmittedGraph& submitted, bool scene)
    {
        Require(submitted.readbacks.size() == 1 && host.GetLastUse() &&
                    host.GetLastUse()->GetValue() == submitted.point.GetValue(),
                "Wrong readback receipt");
        auto mapping =
            Take(device.MapReadback(buffer.GetHandle(), submitted.readbacks.front().record));
        std::ofstream image("output.rgba", std::ios::binary);
        image.exceptions(std::ios::badbit | std::ios::failbit);
        const auto pitch = mapping.GetLayout().rowPitchBytes;
        for (size_t y = 0; y < kExtent.height; ++y)
        {
            const auto row = mapping.GetBytes().subspan(y * pitch, kExtent.width * sizeof(Pixel));
            image.write(reinterpret_cast<const char*>(row.data()), row.size());
            for (size_t x = 0; x < kExtent.width; ++x)
            {
                // At z = -2 with a 90 degree vertical field of view the square fills the center half.
                const bool inside = x >= kExtent.width / 4 && x < 3 * kExtent.width / 4 &&
                                    y >= kExtent.height / 4 && y < 3 * kExtent.height / 4;
                const Pixel expected =
                    scene && inside ? Pixel{255, 0, 0, 255} : Pixel{0, 0, 255, 255};
                Pixel pixel;
                std::memcpy(&pixel, row.data() + x * sizeof(Pixel), sizeof(pixel));
                if (pixel != expected)
                {
                    throw std::runtime_error(
                        std::format("Pixel ({}, {}) got {},{},{},{} expected {},{},{},{}", x, y,
                                    pixel[0], pixel[1], pixel[2], pixel[3], expected[0],
                                    expected[1], expected[2], expected[3]));
                }
            }
        }
        image.close();
        std::cout << "pixels=" << kExtent.width * kExtent.height << " pitch=" << pitch << '\n';
    }
}
