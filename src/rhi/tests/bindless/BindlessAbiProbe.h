#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace origo::rhi::test
{
    constexpr uint32_t kLaneCount = 4;
    constexpr uint32_t kViewAlignment = 512;
    constexpr uint32_t kPassOffset = kViewAlignment;
    constexpr uint32_t kPassSize = 256;
    constexpr uint32_t kOutputSlot = 9;
    constexpr uint32_t kOutputOffset = kViewAlignment;
    constexpr uint32_t kFirstTextureSlot = 3;
    constexpr uint32_t kTextureWidth = 2;
    constexpr uint32_t kTextureRowPitch = 256;
    constexpr uint32_t kPushSize = 64;
    constexpr uint32_t kTextureOffset = 8 * kViewAlignment;
    constexpr uint32_t kOutputInitializer = 10 * kViewAlignment;

    struct Capacity
    {
        uint32_t resources;
        uint32_t samplers;
    };

    constexpr Capacity kSmallCapacity{kOutputSlot + 1, 3};
    constexpr Capacity kDefaultCapacity{65'536, 2'048};

    struct Record
    {
        std::array<uint32_t, 4> rgba;
        uint32_t raw;
        uint32_t structured;
        uint32_t pass;
        uint32_t push;
    };
    static_assert(sizeof(Record) == 32);

    constexpr uint32_t kOutputSize = kOutputOffset + (kLaneCount + 1) * sizeof(Record);
    constexpr uint32_t kUploadSize = kOutputInitializer + kOutputSize;

    struct BufferView
    {
        uint32_t slot;
        uint32_t offset;
        uint32_t size;
        uint32_t stride;
    };

    constexpr BufferView kWorkListView{1, 2 * kViewAlignment, 5 * 4, 4};
    constexpr BufferView kMaterialTableView{2, 3 * kViewAlignment, 2 * 16, 16};
    constexpr std::array kTableViews{kWorkListView, kMaterialTableView};
    constexpr std::array kRawInputViews{
        BufferView{5, 4 * kViewAlignment, 2 * 4, 0},
        BufferView{6, 5 * kViewAlignment, 2 * 4, 0},
    };
    constexpr std::array kStructuredInputViews{
        BufferView{7, 6 * kViewAlignment, 2 * 16, 16},
        BufferView{8, 7 * kViewAlignment, 2 * 16, 16},
    };
    constexpr std::array<std::span<const BufferView>, 3> kBufferViewGroups{
        kTableViews, kRawInputViews, kStructuredInputViews};

    struct Fixture
    {
        std::array<std::byte, kUploadSize> upload{};
        std::array<uint32_t, kPushSize / sizeof(uint32_t)> push{};
    };

    struct AdapterUnavailable : std::runtime_error
    {
        using std::runtime_error::runtime_error;
    };

    [[nodiscard]] std::vector<std::byte> RunBindlessProbe(std::span<const uint32_t> shader,
                                                          const Fixture& fixture, Capacity capacity,
                                                          std::string_view adapterFilter);
    [[nodiscard]] std::vector<std::byte>
    RunBindlessContainerProbe(std::span<const std::byte> bytes, const Fixture& fixture,
                              Capacity capacity, std::string_view adapterFilter,
                              const std::filesystem::path& pipelineArtifact);
    void RunPipelineBindingsProbe(std::span<const std::byte> bytes, std::string_view adapterFilter);
    void RunGeneratedVerticesProbe(std::span<const std::byte> producer,
                                   std::span<const std::byte> consumer,
                                   std::string_view adapterFilter);
    enum class DrawProbeCase
    {
        VertexCounts,
        ColorAttachmentLifetime,
        SystemValues,
        VertexPulling,
        ReverseZ,
        DualStageSampling,
        AttachmentBlend,
        DepthAttachments,
        DepthAttachmentRollback
    };
    void RunDrawProbe(std::span<const std::byte> bytes, std::string_view adapterFilter,
                      DrawProbeCase probe);
    void RunDrawBindingReplacementProbe(std::span<const std::byte> bytes,
                                        std::string_view adapterFilter);
}
