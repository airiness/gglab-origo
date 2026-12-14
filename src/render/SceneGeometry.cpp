#include "SceneGeometry.h"

#include <origo/core/Bytes.h>
#include <origo/core/DevAssert.h>
#include <origo/rhi/Device.h>

#include <algorithm>
#include <map>
#include <numeric>

namespace origo::render::detail
{
    namespace
    {
        namespace rg = rendergraph;
        constexpr auto kCompute = rhi::PipelineStage::ComputeShader;
        constexpr auto kReaders = rhi::PipelineStage::VertexShader | kCompute;
        constexpr uint64_t kStride = sizeof(SceneAbi::GeometryClearRecord);
    }

    SceneGeometry::Buffer::Buffer(rhi::BufferDesc description, rhi::OwnedBuffer owned)
        : desc(std::move(description)), owner(std::move(owned)), state(owner.GetHandle())
    {
    }

    rg::BufferVersion SceneGeometry::Buffer::Import(rg::Graph& graph,
                                                    std::vector<rg::ImportBinding>& imports)
    {
        auto version =
            graph.ImportBuffer(desc.debugName, owner.GetHandle(), desc, state.GetSnapshot());
        rg::AddImportBinding(imports, {version.GetResourceIndex(), state});
        return version;
    }

    SceneGeometry::SceneGeometry(rhi::Device& device, uint64_t sceneId, uint64_t queue,
                                 GeometryStorageLayout layout, rhi::ComputePipelineHandle clear)
        : m_Device(device), m_Layout(layout), m_Residency(sceneId, queue, layout), m_Clear(clear),
          m_MaxGroups(std::min(device.GetMaxDispatchGroups()[0], kSceneMaxDispatchGroupsX))
    {
    }

    SceneGeometry::Transaction::~Transaction()
    {
        if (m_Reservation)
        {
            [[maybe_unused]] const bool cancelled = m_Store.m_Residency.Cancel(*m_Reservation);
            ORIGO_DEV_ASSERT(cancelled);
        }
    }

    void SceneGeometry::Transaction::Commit(SceneCompletionPoint point) noexcept
    {
        if (m_Reservation)
        {
            [[maybe_unused]] const bool committed =
                m_Store.m_Residency.Commit(*m_Reservation, point);
            ORIGO_DEV_ASSERT(committed);
            m_Store.m_Initialized |= m_Source.has_value();
            m_Reservation.reset();
        }
    }

    void SceneGeometry::Collect(SceneCompletionPoint point) noexcept
    {
        [[maybe_unused]] const bool collected = m_Residency.Collect(point);
        ORIGO_DEV_ASSERT(collected);
    }

    std::variant<std::monostate, SceneError, ResidencyError, rhi::RhiError> SceneGeometry::Prepare(
        Transaction& transaction, rg::Graph& graph, std::vector<rg::ImportBinding>& imports,
        std::vector<rg::PassCallback>& callbacks, std::span<const RasterInstance> instances,
        std::span<const GeometryId> deletions, uint64_t otherDescriptors)
    {
        if (instances.empty() && deletions.empty())
        {
            return std::monostate{};
        }
        std::vector<GeometryBlockRequest> reads;
        reads.reserve(instances.size());
        for (const auto& instance : instances)
        {
            const auto& record = instance.record;
            const auto block =
                PlanGeometryBlock(record.vertexCount, record.triangleCount, record.sectionCount,
                                  !record.data->normals.empty());
            if (!block)
            {
                return SceneError{SceneErrorKind::InvalidGeometry, "prepare geometry",
                                  "geometryBlockBytes", instance.geometry};
            }
            reads.push_back({instance.geometry, block->blockBytes});
        }
        auto plan = m_Residency.Prepare(reads, deletions);
        if (const auto* error = std::get_if<ResidencyError>(&plan))
        {
            return *error;
        }
        transaction.m_Reservation = std::get<GeometryResidency::Reservation>(plan);
        if (instances.empty())
        {
            return std::monostate{};
        }

        const auto info = *m_Device.GetBindlessInfo();
        const uint64_t limit = kStride * SceneAbi::kTableGroupSize * m_MaxGroups;
        uint64_t chunk = m_Layout.sizeBytes;
        if (!m_Initialized && chunk > limit)
        {
            // Every subview starts at a multiple of both storage alignment and element stride.
            const auto alignment = info.storageOffsetAlignmentBytes;
            if (!alignment || alignment > limit)
            {
                return SceneError{SceneErrorKind::InvalidCapacity, "clear geometry",
                                  "storageOffsetAlignmentBytes"};
            }
            const auto step = std::lcm(kStride, alignment);
            chunk = limit - limit % step;
            if (!chunk)
            {
                return SceneError{SceneErrorKind::InvalidCapacity, "clear geometry",
                                  "maxDispatchGroupsX"};
            }
        }
        const uint64_t clears = m_Initialized ? 0 : (m_Layout.sizeBytes + chunk - 1) / chunk;
        // All draws and inspection reads share one raw view in this batch.
        if (otherDescriptors + 1 + clears > info.resourceCapacity)
        {
            return SceneError{SceneErrorKind::InvalidCapacity, "prepare geometry",
                              "resourceCapacity"};
        }
        if (!m_Buffer)
        {
            using enum rhi::BufferUsage;
            rhi::BufferDesc desc{m_Layout.sizeBytes, rhi::MemoryUsage::GpuOnly,
                                 ShaderRead | ShaderReadWrite | CopyDestination, "Scene geometry"};
            auto created = m_Device.CreateBuffer(desc);
            if (auto* error = std::get_if<rhi::RhiError>(&created))
            {
                return std::move(*error);
            }
            m_Buffer = std::make_unique<Buffer>(std::move(desc),
                                                std::get<rhi::OwnedBuffer>(std::move(created)));
        }
        auto version = m_Buffer->Import(graph, imports);
        if (!m_Initialized)
        {
            AddClear(transaction, graph, callbacks, version, chunk);
        }
        if (auto error = AddUpload(transaction, graph, imports, callbacks, version, instances))
        {
            return std::move(*error);
        }
        const rhi::BufferRange range{0, m_Layout.sizeBytes};
        transaction.m_Source.emplace(GeometrySource{version, range});
        graph.Export(version, {rg::Usage::ShaderResource, kReaders}, range);
        return std::monostate{};
    }

    void SceneGeometry::AddClear(Transaction& transaction, rg::Graph& graph,
                                 std::vector<rg::PassCallback>& callbacks,
                                 rg::BufferVersion& version, uint64_t chunkBytes)
    {
        const uint64_t size = m_Layout.sizeBytes;
        const auto pass = graph.AddPass("Clear geometry", rg::PassKind::Compute);
        const auto output =
            graph.Write(pass, version, {rg::Usage::StructuredUav, kCompute},
                        rhi::BufferRange{0, size}, rg::WriteCoverage::FullOverwrite);
        version = output.version;
        callbacks.push_back(
            {pass,
             rg::ComputeCallback{
                 [pipeline = m_Clear, token = output.token, chunkBytes,
                  size](rg::ComputeContext& context)
                 {
                     for (uint64_t base = 0; base < size; base += chunkBytes)
                     {
                         const rhi::BufferRange range{base, std::min(chunkBytes, size - base)};
                         const rg::ViewBinding view{token, rhi::DescriptorKind::StructuredBufferUav,
                                                    offsetof(SceneAbi::ClearIndices, table), range,
                                                    sizeof(SceneAbi::GeometryClearRecord)};
                         const auto count = static_cast<uint32_t>(range.sizeBytes / kStride);
                         const SceneAbi::ClearIndices push{.capacity = count};
                         if (context.Dispatch(
                                 pipeline, {PlanSceneDispatch(count).groupsX, 1, 1},
                                 {.push = core::Bytes(push), .views = std::span{&view, 1}},
                                 "Clear geometry"))
                         {
                             return;
                         }
                     }
                 }}});
        transaction.m_Stats.geometryClearBytes = size;
        transaction.m_Stats.geometryClearDispatches = (size + chunkBytes - 1) / chunkBytes;
    }

    std::optional<rhi::RhiError> SceneGeometry::AddUpload(Transaction& transaction,
                                                          rg::Graph& graph,
                                                          std::vector<rg::ImportBinding>& imports,
                                                          std::vector<rg::PassCallback>& callbacks,
                                                          rg::BufferVersion& version,
                                                          std::span<const RasterInstance> instances)
    {
        const auto uploads = m_Residency.GetUploads(*transaction.m_Reservation);
        if (uploads.empty())
        {
            return {};
        }
        std::map<uint32_t, const RasterInstance*> sources;
        for (const auto& instance : instances)
        {
            sources.try_emplace(instance.geometry.GetSlot(), &instance);
        }

        // Every new block has one directory entry. Their combined size fits the store.
        size_t stagingBytes = uploads.size() * sizeof(GeometryAddress);
        for (const auto& upload : uploads)
        {
            stagingBytes += upload.blockBytes;
        }
        std::vector<std::byte> bytes;
        bytes.reserve(stagingBytes);
        std::vector<rhi::BufferCopyRegion> regions;
        std::vector<rhi::BufferRange> ranges;
        regions.reserve(2 * uploads.size());
        ranges.reserve(2 * uploads.size());
        const auto append = [&](uint64_t offset, std::span<const std::byte> data)
        {
            regions.push_back({bytes.size(), offset, data.size()});
            ranges.push_back({offset, data.size()});
            bytes.insert(bytes.end(), data.begin(), data.end());
        };
        auto& stats = transaction.m_Stats;
        for (const auto& upload : uploads)
        {
            const auto slot = upload.geometry.GetSlot();
            const auto& instance = *sources.at(slot);
            const auto packed =
                PackGeometry(instance.record, instance.sections, m_Layout, upload.blockBaseBytes);
            if (!packed || packed->block.size() != upload.blockBytes)
            {
                return rhi::RhiError{"upload geometry",
                                     "invalid packed geometry",
                                     {},
                                     rhi::RhiErrorKind::InvalidUsage};
            }
            const auto& address = packed->address;
            append(uint64_t{slot} * sizeof(address), core::Bytes(address));
            append(upload.blockBaseBytes, packed->block);
            const uint64_t sections = instance.sections.size() * 2 * sizeof(uint32_t);
            ++stats.geometryUploads;
            stats.geometryUploadBytes += address.sectionOffsetBytes;
            stats.geometrySectionBytes += sections;
            stats.geometryPaddingBytes += upload.blockBytes - address.sectionOffsetBytes - sections;
            stats.geometryDirectoryBytes += sizeof(address);
        }
        rhi::BufferDesc desc{bytes.size(), rhi::MemoryUsage::Upload, rhi::BufferUsage::CopySource,
                             "Geometry upload"};
        auto created = m_Device.CreateBuffer(desc);
        if (auto* error = std::get_if<rhi::RhiError>(&created))
        {
            return std::move(*error);
        }
        transaction.m_Staging = std::make_unique<Buffer>(
            std::move(desc), std::get<rhi::OwnedBuffer>(std::move(created)));
        auto& staging = *transaction.m_Staging;
        if (auto error = staging.state.WriteBuffer(m_Device, 0, bytes))
        {
            return error;
        }
        const auto pass = graph.AddPass("Upload geometry", rg::PassKind::Copy);
        const auto input = graph.Read(pass, staging.Import(graph, imports), {rg::Usage::CopySource},
                                      rhi::BufferRange{0, bytes.size()});
        const auto output = graph.Write(pass, version, {rg::Usage::CopyDestination}, ranges,
                                        rg::WriteCoverage::FullOverwrite);
        version = output.version;
        callbacks.push_back(
            {pass, rg::CopyCallback{[input, token = output.token,
                                     regions = std::move(regions)](rg::CopyContext& context)
                                    {
                                        for (const auto& region : regions)
                                        {
                                            if (context.CopyBuffer(input, token, region))
                                            {
                                                return;
                                            }
                                        }
                                    }}});
        return {};
    }
}
