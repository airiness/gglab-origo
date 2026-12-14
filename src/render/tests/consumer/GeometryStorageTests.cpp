#include "SceneTestSupport.h"

#include "GeometryStorage.h"

#include <origo/core/Bytes.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <stdexcept>

namespace origo::render::test
{
    namespace
    {
        using namespace detail;
        using Bytes = std::span<const std::byte>;
        constexpr uint64_t kMax = std::numeric_limits<uint64_t>::max();

        GeometryData Cube()
        {
            GeometryData data;
            data.positions = {{1, -1, 1},  {1, -1, -1},  {1, 1, -1},   {1, 1, 1},   {-1, -1, -1},
                              {-1, -1, 1}, {-1, 1, 1},   {-1, 1, -1},  {-1, 1, 1},  {1, 1, 1},
                              {1, 1, -1},  {-1, 1, -1},  {-1, -1, -1}, {1, -1, -1}, {1, -1, 1},
                              {-1, -1, 1}, {-1, -1, 1},  {1, -1, 1},   {1, 1, 1},   {-1, 1, 1},
                              {1, -1, -1}, {-1, -1, -1}, {-1, 1, -1},  {1, 1, -1}};
            const glm::vec3 normals[]{{1, 0, 0},  {-1, 0, 0}, {0, 1, 0},
                                      {0, -1, 0}, {0, 0, 1},  {0, 0, -1}};
            uint32_t first = 0;
            for (auto normal : normals)
            {
                data.normals.insert(data.normals.end(), 4, normal);
                data.triangleIndices.insert(
                    data.triangleIndices.end(),
                    {first, first + 1, first + 2, first, first + 2, first + 3});
                first += 4;
            }
            return data;
        }

        std::array<GeometrySection, 6> Faces(MaterialId material)
        {
            std::array<GeometrySection, 6> faces{};
            for (uint32_t i = 0; i < faces.size(); ++i)
            {
                faces[i] = {2 * i, 2, material};
            }
            return faces;
        }

        void CheckLimits()
        {
            constexpr auto fourGiB = uint64_t{1} << 32;
            core::Require(PlanGeometryStorage(5, fourGiB - 16, kMax, kMax).value().sizeBytes ==
                                  0xfffffff0u &&
                              !PlanGeometryStorage(5, fourGiB, kMax, kMax) &&
                              !PlanGeometryStorage(5, 1009, kMax, kMax) &&
                              !PlanGeometryStorage(5, 144, kMax, kMax) &&
                              !PlanGeometryStorage(kMax, 1024, kMax, kMax) &&
                              !PlanGeometryStorage(0, 1024, kMax, kMax),
                          "Reject invalid directory sizes and lengths before narrowing");
            for (const auto limit : {std::pair{1023ull, 4096ull}, std::pair{4096ull, 1023ull}})
            {
                core::Require(PlanGeometryStorage(5, 1008, limit.first, limit.second) &&
                                  !PlanGeometryStorage(5, 1024, limit.first, limit.second),
                              "Round down only the limiting view or allocation size");
            }
            core::Require(!PlanGeometryBlock(kMax, 1, 1, false) &&
                              !PlanGeometryBlock(kMax / 12, 1, 1, false) &&
                              !PlanGeometryBlock((kMax - 23) / 12, 1, 1, false) &&
                              !PlanGeometryBlock(fourGiB / 12, 1, 1, false) &&
                              !PlanGeometryBlock(3, 1, 2, false),
                          "Reject multiplication, addition, alignment and address overflow");
        }

        template <typename T> T Read(Bytes bytes, uint64_t offset)
        {
            if (offset > bytes.size() || sizeof(T) > bytes.size() - offset)
            {
                throw std::out_of_range("Incomplete geometry load");
            }
            T value;
            std::memcpy(&value, bytes.data() + offset, sizeof(value));
            return value;
        }

        // Reconstruct dense tables from the initial scatter without using shader record types.
        std::vector<std::byte> Table(const FrozenSceneUpdate& update, SceneTable table,
                                     uint32_t count, uint32_t stride)
        {
            const auto encoded = EncodeSceneScatterBatch(update, {table, 0, count, 0, 0, {}});
            std::vector<std::byte> bytes(count * stride);
            for (uint32_t i = 0; i < count; ++i)
            {
                const auto offset = i * (16 + stride);
                core::Require(Read<uint32_t>(encoded, offset) == i &&
                                  encoded.size() >= offset + 16 + stride,
                              "Expected dense initial scatter records");
                std::memcpy(bytes.data() + i * stride, encoded.data() + offset + 16, stride);
            }
            return bytes;
        }

        struct Tables
        {
            Bytes instances;
            Bytes geometries;
            Bytes maps;
            Bytes materials;
            Bytes storage;
        };

        struct Corner
        {
            uint32_t vertex;
            glm::vec3 position;
            std::optional<glm::vec3> normal;
            uint32_t material;
            uint32_t map;
            uint64_t sectionAddress;
            uint64_t indexAddress;
            uint64_t positionAddress;
            uint64_t normalAddress;
        };

        // The byte offsets and widths here are the independent wire-format specification.
        Corner Decode(const Tables& tables, uint32_t instance, uint32_t section, uint32_t triangle,
                      uint32_t corner)
        {
            const auto i = uint64_t{instance} * 96;
            const auto slot = Read<uint32_t>(tables.instances, i + 4);
            const auto generation = Read<uint32_t>(tables.instances, i + 8);
            const auto g = uint64_t{slot} * 48;
            if (!Read<uint32_t>(tables.instances, i) || !generation ||
                generation != Read<uint32_t>(tables.geometries, g) ||
                section >= Read<uint32_t>(tables.geometries, g + 12))
            {
                throw std::out_of_range("Invalid geometry or section");
            }
            const auto a = Read<std::array<uint32_t, 8>>(tables.storage, uint64_t{slot} * 32);
            if (generation != a[0] || !(a[3] & 1) || a[1] < tables.geometries.size() / 48 * 32 ||
                a[1] > tables.storage.size() || a[2] > tables.storage.size() - a[1])
            {
                throw std::out_of_range("Invalid geometry identity or block");
            }
            const auto block = tables.storage.subspan(a[1], a[2]);
            const auto sectionOffset = a[7] + uint64_t{section} * 8;
            const auto range = Read<std::array<uint32_t, 2>>(block, sectionOffset);
            const auto face = uint64_t{range[0]} + triangle;
            if (triangle >= range[1] || corner >= 3 ||
                face >= Read<uint32_t>(tables.geometries, g + 8))
            {
                throw std::out_of_range("Invalid triangle corner");
            }
            const auto indexOffset = a[5] + (3 * face + corner) * 4;
            const auto vertex = Read<uint32_t>(block, indexOffset);
            if (vertex >= Read<uint32_t>(tables.geometries, g + 4))
            {
                throw std::out_of_range("Invalid vertex");
            }
            const auto map = uint64_t{Read<uint32_t>(tables.instances, i + 80)} + section;
            const auto material = Read<uint32_t>(tables.maps, map * 16);
            const auto materialGeneration = Read<uint32_t>(tables.maps, map * 16 + 4);
            if (!materialGeneration ||
                materialGeneration != Read<uint32_t>(tables.materials, uint64_t{material} * 32))
            {
                throw std::out_of_range("Invalid material");
            }
            const auto vector = [&](uint64_t offset)
            {
                const auto v = Read<std::array<float, 3>>(block, offset);
                return glm::vec3(v[0], v[1], v[2]);
            };
            const auto offset = uint64_t{vertex} * 12;
            const bool normals = (a[3] & 2) != 0;
            return {vertex,
                    vector(a[4] + offset),
                    normals ? std::optional{vector(a[6] + offset)} : std::nullopt,
                    material,
                    static_cast<uint32_t>(map),
                    a[1] + sectionOffset,
                    a[1] + indexOffset,
                    a[1] + (a[4] + offset),
                    normals ? a[1] + (a[6] + offset) : 0};
        }
    }

    void CheckGeometryStorage()
    {
        CheckLimits();
        const auto faces = Faces({});
        const auto mesh = std::make_shared<GeometryData>(Cube());
        const SceneGeometryRecord cube{1, 24, 12, 6, {-1, -1, -1}, {1, 1, 1}, mesh};
        const auto description = EncodeGeometryDescription(cube);
        const auto header = core::Bytes(description);
        core::Require(
            header.size() == 48 &&
                Read<std::array<uint32_t, 4>>(header, 0) == std::array<uint32_t, 4>{1, 24, 12, 6} &&
                Read<std::array<float, 4>>(header, 16) == std::array<float, 4>{-1, -1, -1, 0} &&
                Read<std::array<float, 4>>(header, 32) == std::array<float, 4>{1, 1, 1, 0},
            "Bounds and counts must fill exactly three rows");
        auto metadata = cube;
        metadata.data.reset();
        const auto storage = PlanGeometryStorage(5, 65536 + 768, kMax, kMax).value();
        core::Require(
            std::ranges::equal(header, core::Bytes(EncodeGeometryDescription(metadata))) &&
                !PackGeometry(metadata, faces, storage, 160),
            "Counts alone provide a description but never a valid address");
        const auto exact = PlanGeometryStorage(5, 928, kMax, kMax).value();
        const auto reference = PackGeometry(cube, faces, exact, 160).value();
        core::Require(
            exact.directoryBytes == 160 && reference.block.size() == 768 &&
                !PackGeometry(cube, faces, PlanGeometryStorage(5, 912, kMax, kMax).value(), 160) &&
                !PackGeometry(cube, faces, storage, 144) &&
                !PackGeometry(cube, faces, storage, 161) &&
                !PackGeometry(cube, faces, storage, uint64_t{1} << 32),
            "Validate the entire block after the directory before narrowing its address");
        for (const auto base : {160u, 4096u, 65536u})
        {
            const auto packed = PackGeometry(cube, faces, storage, base).value();
            core::Require(packed.block == reference.block &&
                              Read<std::array<uint32_t, 8>>(core::Bytes(packed.address), 0) ==
                                  std::array<uint32_t, 8>{1, base, 768, 3, 0, 288, 432, 720},
                          "Relocation may only change the directory base");
        }
        auto invalid = faces;
        invalid[2].firstTriangle++;
        core::Require(!PackGeometry(cube, invalid, storage, 160), "Reject a section gap");
        invalid = faces;
        invalid.back().triangleCount--;
        core::Require(!PackGeometry(cube, invalid, storage, 160), "Reject incomplete coverage");
    }

    void CheckGeometryAddressing()
    {
        auto scene = Take(RenderScene::Create({9, 5, 6, 25}), "Create address fixture");
        std::array<MaterialId, 6> materials;
        for (auto& material : materials)
        {
            material = Take(scene.CreateMaterial({}), "Create material");
        }
        const auto sand = materials[3];
        const auto glass = materials[5];
        const auto ground = MakeGeometry(scene, {sand});
        const auto plinth = MakeGeometry(scene, {sand, sand, sand});
        const auto ring = MakeGeometry(scene, {sand});
        auto cube = Cube();
        for (auto& position : cube.positions)
        {
            position *= 0.7f;
        }
        const auto faces = Faces(sand);
        const GeometryDesc desc{24, 12, glm::vec3(-0.7f), glm::vec3(0.7f), faces};
        const GeometryDataView data{cube.positions, cube.triangleIndices, cube.normals};
        const auto block = Take(scene.CreateGeometry(desc, data), "Create cube");
        const std::array triangle{GeometrySection{0, 1, sand}};
        const GeometryDesc flatDesc{3, 1, {-1, -1, -1}, {1, 1, 1}, triangle};
        const auto flat =
            Take(scene.CreateGeometry(flatDesc, {std::span(cube.positions).first(3),
                                                 std::span(cube.triangleIndices).first(3),
                                                 {}}),
                 "Create triangle without normals");
        MakeInstance(scene, ground);
        MakeInstance(scene, plinth);
        MakeInstance(scene, ring);
        MakeInstance(scene, plinth);
        const auto amber = MakeInstance(scene, block);
        MakeInstance(scene, plinth);
        const auto unlit = MakeInstance(scene, flat);
        const std::array overrides{MaterialOverride{4, glass}};
        const auto echo =
            Take(scene.CreateInstance({.geometry = block, .materialOverrides = overrides}),
                 "Create shared instance");
        MakeInstance(scene, flat);

        auto& state = RenderSceneTestAccess::Edit(scene);
        const auto candidate = Take(state.Freeze(), "Freeze the address fixture");
        const auto& update = candidate.Get();
        auto instances = Table(update, SceneTable::Instance, 9, 96);
        const auto maps = Table(update, SceneTable::MaterialMap, 25, 16);
        const auto colors = Table(update, SceneTable::Material, 6, 32);
        std::vector<std::byte> descriptions(5 * 48);
        std::vector<std::byte> bytes(8192);
        const auto storage = PlanGeometryStorage(5, bytes.size(), kMax, kMax).value();
        for (const auto& write : update.geometries)
        {
            const auto description = EncodeGeometryDescription(write.record);
            std::memcpy(descriptions.data() + write.slot * 48, &description, 48);
            if (!write.record.data)
            {
                continue;
            }
            const auto base = write.slot == block.GetSlot() ? 4096u : 160u;
            const auto& sections = state.geometries[write.slot].value->sections;
            const auto packed = PackGeometry(write.record, sections, storage, base).value();
            std::memcpy(bytes.data() + write.slot * 32, &packed.address, 32);
            std::memcpy(bytes.data() + base, packed.block.data(), packed.block.size());
        }
        const Tables tables{instances, descriptions, maps, colors, bytes};
        core::Require(Read<std::array<uint32_t, 8>>(bytes, 128) ==
                              std::array<uint32_t, 8>{1, 160, 64, 1, 0, 36, 0, 48} &&
                          Read<uint64_t>(bytes, 160 + 56) == 0,
                      "Missing normals have no stream and the eight padding bytes must be zero");
        const auto last = Decode(tables, unlit.GetSlot(), 0, 0, 2);
        core::Require(!last.normal && last.vertex == 2 && last.position == cube.positions[2],
                      "Do not load a missing normal from the position stream");

        for (const auto id : {amber, echo})
        {
            for (uint32_t section = 0; section < faces.size(); ++section)
            {
                const auto& face = faces[section];
                const auto material = id == echo && section == 4 ? glass : sand;
                for (uint32_t t = 0; t < face.triangleCount; ++t)
                {
                    for (uint32_t k = 0; k < 3; ++k)
                    {
                        const auto v = cube.triangleIndices.at(3 * (face.firstTriangle + t) + k);
                        const auto actual = Decode(tables, id.GetSlot(), section, t, k);
                        core::Require(
                            actual.vertex == v && actual.position == cube.positions[v] &&
                                actual.normal == cube.normals[v] &&
                                actual.material == material.GetSlot(),
                            "Byte decoding disagrees with the original corner or override");
                    }
                }
            }
        }
        const auto sandCorner = Decode(tables, amber.GetSlot(), 4, 0, 2);
        const auto glassCorner = Decode(tables, echo.GetSlot(), 4, 0, 2);
        core::Require(
            sandCorner.map == 12 && sandCorner.material == 3 && glassCorner.map == 22 &&
                glassCorner.material == 5 && glassCorner.sectionAddress == 4848 &&
                glassCorner.indexAddress == 4488 && glassCorner.vertex == 18 &&
                glassCorner.positionAddress == 4312 && glassCorner.normalAddress == 4744 &&
                glassCorner.position == glm::vec3(0.7f) && glassCorner.normal == glm::vec3(0, 0, 1),
            "Check each addressing unit on the shared positive Z face");

        const auto reject = [&]
        {
            try
            {
                static_cast<void>(Decode(tables, echo.GetSlot(), 4, 0, 2));
            }
            catch (const std::out_of_range&)
            {
                return;
            }
            throw std::runtime_error("An invalid directory entry was dereferenced");
        };
        // Vertex 18 starts inside the block, but its 12 bytes extend past the end.
        const uint32_t truncated = 768 - 18 * 12 - 4;
        std::memcpy(bytes.data() + 96 + 24, &truncated, 4);
        reject();
        const uint32_t original = 432;
        std::memcpy(bytes.data() + 96 + 24, &original, 4);

        core::Require(!state.Settle(candidate, {SceneSubmitStatus::Submitted, {1, 1}}) &&
                          !scene.DestroyInstance(amber) && !scene.DestroyInstance(echo) &&
                          !scene.DestroyGeometry(block),
                      "Delete the shared cube");
        const auto deletion = Take(state.Freeze(), "Freeze deletion");
        core::Require(!state.Settle(deletion, {SceneSubmitStatus::Submitted, {1, 2}}) &&
                          !state.CollectCompleted([](SceneCompletionPoint)
                                                  { return SceneCompletionStatus::Completed; }),
                      "Retire old slots");
        const auto replacement = Take(scene.CreateGeometry(desc, data), "Recycle geometry slot");
        const auto generation = replacement.GetGeneration();
        core::Require(replacement.GetSlot() == 3 && generation == 2, "Expected a reused slot");
        // Isolate the stale directory by matching both other generation fields.
        std::memcpy(descriptions.data() + 3 * 48, &generation, 4);
        std::memcpy(instances.data() + echo.GetSlot() * 96 + 8, &generation, 4);
        reject();
    }
}
