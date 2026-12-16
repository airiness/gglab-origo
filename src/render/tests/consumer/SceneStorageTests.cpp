#include "SceneTestSupport.h"

#include "SceneGpuEncoding.h"

#include <origo/core/Bytes.h>
#include <origo/core/CheckedArithmetic.h>
#include <origo/core/Require.h>

#include <algorithm>
#include <cstring>
#include <limits>

namespace origo::render::test
{
    using namespace detail;

    namespace
    {
        constexpr SceneStorageLimits kLimits{512, 256, 256, 256};
        constexpr auto kMaxBytes = std::numeric_limits<uint64_t>::max();

        static_assert(core::TryAdd(kMaxBytes - 1, 1) == kMaxBytes);
        static_assert(!core::TryAdd(kMaxBytes, 1) && !core::TryAdd(1, kMaxBytes));
        static_assert(core::TryMultiply(0, kMaxBytes) == 0);
        static_assert(core::TryMultiply(kMaxBytes, 0) == 0);
        static_assert(core::TryMultiply(kMaxBytes / 3, 3) == kMaxBytes);
        static_assert(!core::TryMultiply(kMaxBytes / 3 + 1, 3));

        static_assert(!core::TryAlignUp(0, 0));
        static_assert(core::TryAlignUp(0, 6) == 0);
        static_assert(core::TryAlignUp(17, 6) == 18);
        static_assert(core::TryAlignUp(kMaxBytes - 1, 3) == kMaxBytes);
        static_assert(core::TryAlignUp(kMaxBytes, 3) == kMaxBytes);
        static_assert(!core::TryAlignUp(kMaxBytes, 2));

        void CheckObjectBytes()
        {
            std::byte payload[]{std::byte{1}, std::byte{2}, std::byte{3}};
            const auto view = core::Bytes(payload);
            core::Require(view.data() == payload && view.size() == sizeof(payload),
                          "The byte view must borrow the entire object");
            payload[1] = std::byte{4};
            core::Require(view[1] == payload[1], "The byte view must reflect writes to its object");
        }

        void CheckTableCapacity()
        {
            const auto tables =
                std::get<SceneTableAllocations>(PlanSceneTables({5, 8, 16, 32}, kLimits));
            core::Require(tables[0].sizeBytes == 480 && tables[1].sizeBytes == 384 &&
                              tables[2].sizeBytes == 512 && tables[3].sizeBytes == 512,
                          "Each table is measured against its own view limit");

            for (const uint32_t count : {9u, 10u})
            {
                const auto valid =
                    std::get<SceneTableAllocations>(PlanSceneTables({1, count, 1, 1}, kLimits));
                core::Require(valid[1].sizeBytes == count * 48, "Geometry uses a 48-byte stride");
            }
            const auto storage =
                std::get<SceneStorageError>(PlanSceneTables({1, 11, 1, 1}, kLimits));
            core::Require(DescribeSceneTable(storage.table).name == "geometries" &&
                              storage.boundary == SceneStorageBoundary::StorageRange &&
                              storage.requestedEntries == 11 && storage.requestedBytes == 528 &&
                              storage.maxEntries == 10,
                          "Storage range overflow must identify the table, request and limit");
            const auto empty = std::get<SceneStorageError>(PlanSceneTables({1, 1, 0, 1}, kLimits));
            core::Require(empty.table == SceneTable::Material &&
                              empty.boundary == SceneStorageBoundary::EmptyTable,
                          "Zero capacity must be rejected before allocating any table");

            auto wide = kLimits;
            wide.maxStorageRangeBytes = std::numeric_limits<uint64_t>::max();
            wide.maxDispatchGroupsX = std::numeric_limits<uint32_t>::max();
            const auto last =
                std::get<SceneTableAllocations>(PlanSceneTables({4'194'240, 65, 65, 65}, wide));
            core::Require(last[0].clear.groupsX == 65'535 && last[0].clear.tailThreads == 64,
                          "The full clear dispatch must fit exactly");
            for (std::size_t i = 1; i < last.size(); ++i)
            {
                core::Require(last[i].clear.groupsX == 2 && last[i].clear.tailThreads == 1,
                              "The final clear group must contain exactly one valid row");
            }
            const auto fixed =
                std::get<SceneTableAllocations>(PlanSceneTables({1, 1, 1, 4'194'240}, wide));
            const auto tooMany =
                std::get<SceneStorageError>(PlanSceneTables({4'194'241, 1, 1, 1}, wide));
            core::Require(fixed[3].sizeBytes == 4'194'240ull * sizeof(SceneAbi::WorkItem) &&
                              fixed[3].clear.groupsX == 65'535 &&
                              tooMany.table == SceneTable::Instance &&
                              tooMany.boundary == SceneStorageBoundary::Dispatch,
                          "Fixed work initialization and generation must fit one dispatch each");
            const auto over =
                std::get<SceneStorageError>(PlanSceneTables({1, 1, 1, 4'194'241}, wide));
            core::Require(over.table == SceneTable::MaterialMap &&
                              over.boundary == SceneStorageBoundary::Dispatch &&
                              over.maxEntries == 4'194'240,
                          "A clear dispatch cannot exceed the portable X limit");
        }

        void CheckScatterGroups()
        {
            auto noStorage = kLimits;
            noStorage.maxStorageRangeBytes = 0;
            const auto uploadOverflow =
                std::get<SceneStorageError>(PlanSceneScatter({kMaxBytes, 0, 0, 0}, noStorage));
            core::Require(uploadOverflow.table == SceneTable::Instance &&
                              uploadOverflow.boundary == SceneStorageBoundary::ByteOverflow &&
                              uploadOverflow.requestedEntries == kMaxBytes &&
                              uploadOverflow.requestedBytes == kMaxBytes &&
                              uploadOverflow.maxEntries == 0,
                          "An overflowing upload size must report the request and limit");

            auto wide = kLimits;
            wide.maxStorageRangeBytes = std::numeric_limits<uint64_t>::max();
            const auto empty = std::get<SceneScatterPlan>(PlanSceneScatter({}, wide));
            core::Require(empty.batches.empty() && empty.bufferBytes == 0 && empty.uploadBytes == 0,
                          "An empty update needs no scatter batch or input range");
            for (const auto count : {1u, 64u, 65u, 4'194'240u})
            {
                const auto plan =
                    std::get<SceneScatterPlan>(PlanSceneScatter({count, 0, 0, 0}, wide));
                const auto expected = count == 4'194'240 ? 65535u : (count == 65 ? 2u : 1u);
                core::Require(
                    plan.batches.size() == 1 && plan.batches[0].dispatch.groupsX == expected &&
                        plan.batches[0].dispatch.tailThreads == (count % 64 == 0 ? 64u : 1u),
                    "Scatter group counts must match the 64-thread kernel");
            }
            core::Require(
                MatchesSceneTableGroup({64, 1, 1}) && !MatchesSceneTableGroup({32, 1, 1}),
                "Reject reflected table kernels whose thread groups disagree with the planner");

            wide.maxDispatchGroupsX = 1;
            const auto split = std::get<SceneScatterPlan>(PlanSceneScatter({0, 0, 0, 65}, wide));
            core::Require(split.batches.size() == 2 && split.batches[0].count == 64 &&
                              split.batches[1].count == 1 && split.batches[1].firstUpdate == 64 &&
                              split.batches[0].dispatch.groupsX == 1 &&
                              split.batches[1].dispatch.groupsX == 1,
                          "A one-group limit splits 65 updates into 64 and 1");

            wide.storageOffsetAlignmentBytes = std::numeric_limits<uint64_t>::max();
            const auto overflow = std::get<SceneStorageError>(PlanSceneScatter({1, 0, 0, 0}, wide));
            core::Require(overflow.boundary == SceneStorageBoundary::ByteOverflow,
                          "An overflowing common alignment must fail cleanly");
        }

        template <typename T>
        T ReadRecord(const std::vector<std::byte>& bytes, std::size_t index = 0)
        {
            core::Require(bytes.size() / sizeof(T) > index,
                          "The serialized record must fit its slice");
            T record{};
            std::memcpy(&record, bytes.data() + index * sizeof(T), sizeof(T));
            return record;
        }

        void CheckRecordEncoding()
        {
            const glm::mat4 transform{{0, 2, 0, 0}, {-3, 0, 0, 0}, {0, 0, 4, 0}, {5, 7, 11, 1}};
            FrozenSceneUpdate update{.revision = 0x123456789abcdef0ull};
            for (uint32_t slot = 0; slot < 5; ++slot)
            {
                update.instances.push_back(
                    {slot, update.revision, {slot + 1, 2, 3, true, transform, 4}});
            }
            const auto plan =
                std::get<SceneScatterPlan>(PlanSceneScatter(CountSceneUpdates(update), kLimits));
            core::Require(
                plan.batches.size() == 2 && plan.bufferBytes == 1904 && plan.uploadBytes == 560,
                "Five instance updates need 560 useful bytes, excluding inter-batch padding");
            const auto& first = plan.batches[0];
            const auto& second = plan.batches[1];
            core::Require(first.firstUpdate == 0 && first.count == 4 && first.offsetBytes == 0 &&
                              first.sizeBytes == 448 && second.firstUpdate == 4 &&
                              second.count == 1 && second.offsetBytes == 1792 &&
                              second.sizeBytes == 112,
                          "4+1 instance SRVs must have exact aligned offsets and useful sizes");
            const auto firstBytes = EncodeSceneScatterBatch(update, first);
            const auto secondBytes = EncodeSceneScatterBatch(update, second);
            const auto head = ReadRecord<SceneAbi::InstanceUpdate>(firstBytes);
            const auto tail = ReadRecord<SceneAbi::InstanceUpdate>(secondBytes);
            core::Require(
                firstBytes.size() + secondBytes.size() == 560 && head.slot == 0 && tail.slot == 4 &&
                    tail.record.generation == 5 && tail.record.geometrySlot == 2 &&
                    tail.record.geometryGeneration == 3 && tail.record.flags == 1 &&
                    tail.record.materialMapBase == 4 && tail.padding0 == 0 && tail.padding1 == 0 &&
                    tail.padding2 == 0 && tail.record.padding0 == 0 && tail.record.padding1 == 0 &&
                    tail.record.padding2 == 0,
                "The encoder writes the frozen identities and clears the explicit padding");
            const auto& columns = tail.record.objectToWorld.columns;
            constexpr std::array<float, 4> point{1, 2, 3, 1};
            constexpr std::array<float, 4> expected{-1, 9, 23, 1};
            for (std::size_t row = 0; row < 4; ++row)
            {
                float value = 0;
                for (std::size_t column = 0; column < 4; ++column)
                {
                    value += columns[column].components[row] * point[column];
                }
                core::Require(value == expected[row], "The encoded matrix must be column major");
            }

            update.instances.clear();
            update.geometries.push_back({2, update.revision, {3, 9, 8, 4, {-2, -3, 1}, {5, 6, 7}}});
            update.materials.push_back({5, update.revision, {6, {2, -1, 0.5f, 1}}});
            update.materialMaps.push_back({7, 2, 4, 3, update.revision, 5, 6});
            const auto mixed =
                std::get<SceneScatterPlan>(PlanSceneScatter(CountSceneUpdates(update), kLimits));
            const auto geometry = ReadRecord<SceneAbi::GeometryUpdate>(
                EncodeSceneScatterBatch(update, mixed.batches[0]));
            const auto material = ReadRecord<SceneAbi::MaterialUpdate>(
                EncodeSceneScatterBatch(update, mixed.batches[1]));
            const auto mapping = ReadRecord<SceneAbi::MaterialMapUpdate>(
                EncodeSceneScatterBatch(update, mixed.batches[2]));
            core::Require(mixed.batches[1].offsetBytes == 768 &&
                              mixed.batches[2].offsetBytes == 1024 && mixed.uploadBytes == 144,
                          "Successive tables must obey their own update stride alignment");
            core::Require(geometry.slot == 2 && geometry.record.generation == 3 &&
                              geometry.record.vertexCount == 9 &&
                              geometry.record.triangleCount == 8 &&
                              geometry.record.sectionCount == 4 &&
                              geometry.record.boundsMin.components[0] == -2 &&
                              geometry.record.boundsMin.components[3] == 0 &&
                              geometry.record.boundsMax.components[2] == 7 &&
                              geometry.record.boundsMax.components[3] == 0,
                          "Geometry fields and the AABB W components must match the shared record");
            core::Require(material.slot == 5 && material.record.generation == 6 &&
                              material.record.baseColor.components[0] == 2 &&
                              material.record.baseColor.components[1] == -1 &&
                              material.record.baseColor.components[2] == 0.5f &&
                              material.record.baseColor.components[3] == 1 && mapping.slot == 7 &&
                              mapping.record.materialSlot == 5 &&
                              mapping.record.materialGeneration == 6,
                          "Material color and material-map references must survive encoding");
        }

        void CheckRootSlice()
        {
            const auto size = PlanSceneRootSlice(kLimits);
            core::Require(size == 256, "Scene root size must be padded to the constant alignment");
            auto narrow = kLimits;
            narrow.maxConstantRangeBytes = 255;
            core::Require(!PlanSceneRootSlice(narrow),
                          "The physical slice must fit the constant range");
            const auto tables =
                std::get<SceneTableAllocations>(PlanSceneTables({5, 2, 3, 8}, kLimits));
            const auto root = EncodeSceneRoot(tables, {11, 22, 33, 44}, 0xfedcba9876543210ull,
                                              0x1122334455667788ull);
            const auto bytes = EncodeSceneRootSlice(root, static_cast<std::size_t>(*size));
            const auto stored = ReadRecord<SceneAbi::SceneRoot>(bytes);
            core::Require(
                stored.instances == 11 && stored.geometries == 22 && stored.materials == 33 &&
                    stored.materialMaps == 44 && stored.instanceCapacity == 5 &&
                    stored.geometryCapacity == 2 && stored.materialCapacity == 3 &&
                    stored.materialMapCapacity == 8 && stored.revisionLow == 0x76543210 &&
                    stored.revisionHigh == 0xfedcba98 && stored.serialLow == 0x55667788 &&
                    stored.serialHigh == 0x11223344 &&
                    std::ranges::all_of(std::span{bytes}.subspan(sizeof(stored)),
                                        [](std::byte value) { return value == std::byte{0}; }),
                "Root must serialize in ABI order and zero the full physical tail");
        }
    }

    void CheckSceneStoragePlan()
    {
        CheckObjectBytes();
        CheckTableCapacity();
        CheckScatterGroups();
        CheckRecordEncoding();
        CheckRootSlice();
    }
}
