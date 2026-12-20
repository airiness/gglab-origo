#include "SceneReadback.h"
#include "SceneDeviceError.h"

#include <origo/rhi/Device.h>

#include <algorithm>

namespace origo::render::detail
{
    namespace rg = rendergraph;

    std::variant<rhi::ReadbackBufferMapping, SceneSessionError>
    MapSceneObservation(rhi::Device& device, const SceneReadback& read, uint64_t expectedBytes,
                        std::string_view workResource)
    try
    {
        const auto invalid = [](std::string_view field)
        {
            return SceneSessionError{
                SceneSessionErrorKind::InvalidWork,
                SceneError{SceneErrorKind::InvalidScene, "read scene observation", field}};
        };
        if (!read.record)
        {
            return invalid("readbackRecord");
        }
        if (read.sizeBytes != expectedBytes)
        {
            return invalid("readbackSize");
        }
        auto mapped = device.MapReadback(read.buffer.GetHandle(), *read.record);
        if (auto* failure = std::get_if<rhi::RhiError>(&mapped))
        {
            // A nonterminal map failure is delivered once, not retried as a new submission.
            const auto kind = RequiresQuarantine(*failure) ? SceneSessionErrorKind::Terminal
                                                           : SceneSessionErrorKind::InvalidWork;
            return SceneSessionError{kind, std::move(*failure)};
        }
        auto& mapping = std::get<rhi::ReadbackBufferMapping>(mapped);
        if (mapping.GetBytes().size() != expectedBytes)
        {
            if (!workResource.empty())
            {
                return SceneSessionError{SceneSessionErrorKind::InvalidWork,
                                         GeometryWorkError{workResource, "mappedBytes",
                                                           mapping.GetBytes().size(),
                                                           expectedBytes}};
            }
            return invalid("readbackSize");
        }
        return std::move(mapping);
    }
    catch (const std::bad_alloc&)
    {
        // The owning diagnostic may itself need storage in a debug runtime.
        const auto fault = device.GetFaultKind();
        if (fault)
        {
            return SceneSessionError{
                SceneSessionErrorKind::Terminal,
                SceneError{SceneErrorKind::ExecutionUnknown, "read scene observation",
                           *fault == rhi::RhiErrorKind::DeviceLost ? "deviceLost"
                                                                   : "executionUnknown"}};
        }
        return SceneSessionError{
            SceneSessionErrorKind::InvalidWork,
            SceneError{SceneErrorKind::OutOfMemory, "read scene observation", "map"}};
    }

    std::optional<SceneError>
    SceneReadbacks::Route(std::span<const rg::RecordedReadback> records) noexcept
    {
        // Match the graph resource first. A duplicate or stale generation invalidates only
        // that destination. Keep even unmatched owners until the submitted point completes.
        const auto route = [&](SceneReadback& target)
        {
            target.record.reset();
            for (const auto& read : records)
            {
                if (read.resource != target.resource)
                {
                    continue;
                }
                if (target.record || read.buffer != target.buffer.GetHandle())
                {
                    target.record.reset();
                    return;
                }
                target.record = read.record;
            }
        };
        for (auto& probe : probes)
        {
            route(probe);
        }
        for (const auto& role : kWorkReadbacks)
        {
            if (auto& target = work.*role.target)
            {
                route(*target);
            }
        }
        for (const auto& read : records)
        {
            const auto matches = [&](const SceneReadback& target)
            { return target.resource == read.resource; };
            const auto claimed = [&](const WorkReadback& role)
            {
                const auto& target = work.*role.target;
                return target && matches(*target);
            };
            if (!std::ranges::any_of(kWorkReadbacks, claimed) &&
                !std::ranges::any_of(probes, matches))
            {
                return SceneError{SceneErrorKind::InvalidScene, "route scene observations",
                                  "unclaimedReadback"};
            }
        }
        return {};
    }

    std::variant<SceneReadback, rhi::RhiError>
    SceneReadbackCopies::Add(rg::Graph& graph, std::vector<rg::ImportBinding>& imports,
                             ScenePasses& passes, rhi::Device& device, rg::BufferVersion output,
                             uint64_t sizeBytes, const char* name, const char* copyName)
    {
        const rhi::BufferRange range{0, sizeBytes};
        auto created = device.CreateReadbackBuffer(sizeBytes);
        if (auto* error = std::get_if<rhi::RhiError>(&created))
        {
            return std::move(*error);
        }
        auto buffer = std::get<rhi::OwnedBuffer>(std::move(created));
        const auto handle = buffer.GetHandle();
        auto& owner = m_Imports.emplace_back(handle);
        const auto host = graph.ImportBuffer(
            name, handle,
            {sizeBytes, rhi::MemoryUsage::Readback, rhi::BufferUsage::CopyDestination},
            owner.GetSnapshot());
        rg::AddImportBinding(imports, {host.GetResourceIndex(), owner});
        const auto copy = graph.AddPass(copyName, rg::PassKind::Copy);
        const auto source = graph.Read(copy, output, {rg::Usage::CopySource}, range);
        const auto target = graph.Write(copy, host, {rg::Usage::CopyDestination}, range,
                                        rg::WriteCoverage::FullOverwrite);
        passes.Add(0, {copy, rg::CopyCallback{[source, destination = target.token,
                                               sizeBytes](rg::CopyContext& context)
                                              {
                                                  static_cast<void>(context.CopyBuffer(
                                                      source, destination, {0, 0, sizeBytes}));
                                              }}});
        graph.Export(target.version, {rg::Usage::HostRead}, range);
        return SceneReadback{host.GetResourceIndex(), std::move(buffer), sizeBytes, {}};
    }
}
