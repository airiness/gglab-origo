#pragma once

#include "SceneGpuEncoding.h"

#include <origo/render/RenderScene.h>

#include <array>
#include <optional>

namespace origo::render::detail
{
    struct SceneGeometryRecord;

    struct alignas(16) GeometryDescription
    {
        uint32_t generation;
        uint32_t vertexCount;
        uint32_t triangleCount;
        uint32_t sectionCount;
        std::array<float, 4> boundsMin;
        std::array<float, 4> boundsMax;
    };

    struct alignas(16) GeometryAddress
    {
        uint32_t generation;
        uint32_t blockBaseBytes;
        uint32_t blockBytes;
        uint32_t flags;
        uint32_t positionOffsetBytes;
        uint32_t indexOffsetBytes;
        uint32_t normalOffsetBytes;
        uint32_t sectionOffsetBytes;
    };

    inline constexpr uint32_t kGeometryBlockAlignment = 16;
    inline constexpr uint32_t kAddressValid = 1;
    inline constexpr uint32_t kAddressHasNormals = 2;

    struct GeometryStorageLayout
    {
        uint32_t directoryBytes;
        uint32_t sizeBytes;
    };

    struct GeometryBlockLayout
    {
        GeometryLayout streams;
        uint32_t blockBytes;
    };

    struct PackedGeometry
    {
        GeometryAddress address;
        std::vector<std::byte> block;
    };

    [[nodiscard]] std::optional<GeometryStorageLayout>
    PlanGeometryStorage(uint64_t geometryCapacity, uint64_t sizeBytes,
                        uint64_t maxStorageRangeBytes, uint64_t maxBufferBytes) noexcept;

    [[nodiscard]] std::optional<GeometryBlockLayout> PlanGeometryBlock(uint64_t vertexCount,
                                                                       uint64_t triangleCount,
                                                                       uint64_t sectionCount,
                                                                       bool hasNormals) noexcept;

    [[nodiscard]] GeometryDescription
    EncodeGeometryDescription(const SceneGeometryRecord& geometry) noexcept;

    // The scene owns validated, immutable streams. Only topology is copied from the sections.
    [[nodiscard]] std::optional<PackedGeometry>
    PackGeometry(const SceneGeometryRecord& geometry, std::span<const GeometrySection> sections,
                 GeometryStorageLayout storage, uint64_t blockBaseBytes);
}
