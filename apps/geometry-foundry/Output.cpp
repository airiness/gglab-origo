#include "Output.h"

#include <algorithm>
#include <fstream>
#include <thread>

namespace origo::foundry
{
    void Complete(rhi::Queue& queue, rhi::SyncPoint point)
    {
        constexpr auto kTimeoutNs =
            std::chrono::duration_cast<std::chrono::nanoseconds>(kTimeout).count();
        const auto waited = queue.Wait(point, kTimeoutNs);
        const auto queried = queue.Query(point);
        for (const auto* status : {&waited, &queried})
        {
            const auto* value = std::get_if<rhi::CompletionStatus>(status);
            if (!queue.Owns(point) || !value || *value != rhi::CompletionStatus::Completed)
            {
                StopPending("Unresolved graphics point");
            }
        }
    }

    namespace
    {
        void Cancel(rg::ExecutionBatch& batch)
        {
            const auto deadline = std::chrono::steady_clock::now() + kTimeout;
            while (auto error = batch.Cancel())
            {
                if (!batch.HasPendingList())
                {
                    throw std::runtime_error(rhi::FormatError(*error));
                }
                if (std::chrono::steady_clock::now() >= deadline)
                {
                    StopPending("Output cancellation pending");
                }
                std::this_thread::yield();
            }
        }
    }

    rhi::SyncPoint ReadOutput(rhi::Device& device, render::SceneSession& session,
                              render::SceneViewReceipt& frame,
                              rg::ExecutionObservation* observation, Json& output, Pixels& bytes)
    {
        output = {{"source", frame.publication.sequence},
                  {"producer", frame.publication.point.GetValue()},
                  {"color", frame.color.GetContentRevision()},
                  {"status", "preparing"},
                  {"file", "not-written"}};
        const rhi::TextureDesc desc{
            kExtent.width, kExtent.height, rhi::TextureFormat::Rgba8Unorm,
            rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::CopySource, "Foundry color"};
        auto color = Take(device.CreateTexture(desc));
        const auto footprint = Take(device.GetCopyFootprint(desc));
        auto buffer = Take(device.CreateReadbackBuffer(footprint.sizeBytes));
        rg::ImportedResource target(color.GetHandle()), host(buffer.GetHandle());
        rg::Graph graph;
        const auto image =
            graph.ImportTexture(desc.debugName, color.GetHandle(), desc, target.GetSnapshot());
        const auto pixels =
            graph.ImportBuffer("Pixels", buffer.GetHandle(),
                               Take(device.GetBufferDesc(buffer.GetHandle())), host.GetSnapshot());
        std::vector<rg::ImportBinding> imports{{image.GetResourceIndex(), target},
                                               {pixels.GetResourceIndex(), host}};
        std::vector<rg::PassCallback> callbacks;
        const auto [composite, source] = Take(session.AddCompositePass(
            graph, imports, callbacks, frame.color, {image, kExtent, desc.format}));
        const auto producer = source.state.get().GetLastUse();
        const auto pass = graph.AddPass("Read pixels", rg::PassKind::Copy);
        const auto read =
            graph.Read(pass, composite.version, {rg::Usage::CopySource}, rg::TextureRange{});
        constexpr size_t kRowBytes = 4 * kExtent.width;
        std::array<rhi::BufferRange, kExtent.height> rows;
        for (size_t y = 0; y < rows.size(); ++y)
        {
            rows[y] = {y * footprint.rowPitchBytes, kRowBytes};
        }
        const auto write = graph.Write(pass, pixels, {rg::Usage::CopyDestination}, rows,
                                       rg::WriteCoverage::FullOverwrite);
        callbacks.push_back(
            {pass, rg::CopyCallback{[&](rg::CopyContext& copy)
                                    {
                                        if (auto error = copy.CopyTextureToReadback(
                                                read, write.token, {0, footprint.rowPitchBytes}))
                                        {
                                            throw std::runtime_error(rhi::FormatError(*error));
                                        }
                                    }}});
        graph.Export(write.version, {rg::Usage::HostRead}, rows);
        const auto plan = Take(graph.Compile({.attachmentLoadStore = true}));
        const auto& ranges = plan.GetResources()[source.resource].initial.ranges;
        auto& queue = device.GetGraphicsQueue();
        Require(producer && queue.Owns(*producer) &&
                    producer->GetValue() == frame.publication.point.GetValue() &&
                    ranges.size() == 1 &&
                    ranges.front().contentRevision == frame.color.GetContentRevision(),
                "Output did not import the selected publication");
        output["status"] = "recording";
        auto batch =
            Take(rg::RecordOffscreen(plan, device, imports, callbacks, nullptr, {}, observation));
        if (const auto& error = batch.GetRecordingError())
        {
            Cancel(batch);
            output["status"] = "cancelled";
            throw std::runtime_error(rhi::FormatError(*error));
        }
        auto result = batch.Submit(observation);
        if (batch.HasPendingList())
        {
            Cancel(batch);
        }
        if (auto* rejected = std::get_if<rg::SubmitNotEnqueued>(&result))
        {
            output["status"] = "not-enqueued";
            throw std::runtime_error(rhi::FormatError(rejected->error));
        }
        if (auto* error = std::get_if<rhi::RhiError>(&result))
        {
            output["status"] = "failed";
            throw std::runtime_error(rhi::FormatError(*error));
        }
        const auto& submitted = std::get<rg::SubmittedGraph>(result);
        Complete(queue, submitted.point);
        output["point"] = submitted.point.GetValue();
        output["status"] = "complete";
        Require(submitted.readbacks.size() == 1 && host.GetLastUse() &&
                    host.GetLastUse()->GetValue() == submitted.point.GetValue() &&
                    producer->GetValue() < submitted.point.GetValue(),
                "Wrong output readback");
        auto mapping =
            Take(device.MapReadback(buffer.GetHandle(), submitted.readbacks.front().record));
        const auto pitch = mapping.GetLayout().rowPitchBytes;
        output["pitch"] = pitch;
        for (size_t y = 0; y < rows.size(); ++y)
        {
            const auto row = mapping.GetBytes().subspan(y * pitch, kRowBytes);
            std::copy(row.begin(), row.end(), bytes.data() + y * kRowBytes);
        }
        return submitted.point;
    }

    void SaveOutput(const fs::path& destination, const Pixels& bytes, Json& output)
    {
        output["file"] = "failed";
        std::ofstream file(destination / "color.rgba", std::ios::binary);
        file.exceptions(std::ios::failbit | std::ios::badbit);
        file.write(reinterpret_cast<const char*>(bytes.data()), bytes.size());
        file.close();
        output["file"] = "written";
    }
}
