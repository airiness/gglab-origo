#include "Output.h"
#include "Squares.h"

#include <origo/rhi/Device.h>

#include <cstdlib>
#include <fstream>
#include <iostream>
#include <thread>
#include <vector>

namespace standalone
{
    namespace rg = origo::rendergraph;
    namespace rhi = origo::rhi;

    [[noreturn]] void StopPending(const char* reason)
    {
        // Do not unwind through borrowed resources with unconfirmed GPU completion.
        std::cerr << reason << '\n';
        std::_Exit(EXIT_FAILURE);
    }

    namespace
    {
        rg::SubmittedGraph Submit(rg::ExecutionBatch& batch)
        {
            const auto cancel = [&]
            {
                const auto deadline = std::chrono::steady_clock::now() + kTimeout;
                while (batch.HasPendingList())
                {
                    if (auto error = batch.Cancel(); error && !batch.HasPendingList())
                    {
                        throw std::runtime_error(rhi::FormatError(*error));
                    }
                    if (std::chrono::steady_clock::now() >= deadline && batch.HasPendingList())
                    {
                        StopPending("Output cancellation pending");
                    }
                    std::this_thread::yield();
                }
            };
            if (const auto& error = batch.GetRecordingError())
            {
                cancel();
                throw std::runtime_error(rhi::FormatError(*error));
            }
            auto result = batch.Submit();
            if (result.index())
            {
                cancel();
                if (const auto* rejected = std::get_if<rg::SubmitNotEnqueued>(&result))
                {
                    throw std::runtime_error(rhi::FormatError(rejected->error));
                }
                throw std::runtime_error(rhi::FormatError(std::get<rhi::RhiError>(result)));
            }
            return std::get<rg::SubmittedGraph>(std::move(result));
        }
    }

    void WriteOutput(rhi::Device& device, render::SceneSession& session,
                     render::SceneViewReceipt& frame, Composition composition)
    {
        const rhi::TextureDesc desc{
            composition.target.width, composition.target.height, rhi::TextureFormat::Rgba8Unorm,
            rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::CopySource, "Output"};
        auto target = Take(device.CreateTexture(desc));
        const auto layout = Take(device.GetCopyFootprint(desc));
        auto buffer = Take(device.CreateReadbackBuffer(layout.sizeBytes));
        rg::ImportedResource color(target.GetHandle());
        rg::ImportedResource host(buffer.GetHandle());
        rg::Graph graph;
        std::vector<rg::PassCallback> callbacks;
        const auto texture =
            graph.ImportTexture("Output", target.GetHandle(), desc, color.GetSnapshot());
        const auto destination =
            graph.ImportBuffer("Readback", buffer.GetHandle(),
                               Take(device.GetBufferDesc(buffer.GetHandle())), host.GetSnapshot());
        std::vector<rg::ImportBinding> imports{{texture.GetResourceIndex(), color},
                                               {destination.GetResourceIndex(), host}};
        const auto [output, source] = Take(session.AddCompositePass(
            graph, imports, callbacks, frame.color,
            {texture, composition.target, desc.format, composition.encoding, composition.source}));
        const auto producer = source.state.get().GetLastUse();
        const auto pass = graph.AddPass("Read output", rg::PassKind::Copy);
        const auto read =
            graph.Read(pass, output.version, {rg::Usage::CopySource}, rg::TextureRange{});
        const auto rowBytes = size_t{desc.width} * 4;
        std::vector<rhi::BufferRange> rows(desc.height);
        for (size_t y = 0; y < rows.size(); ++y)
        {
            rows[y] = {y * layout.rowPitchBytes, rowBytes};
        }
        const auto write = graph.Write(pass, destination, {rg::Usage::CopyDestination}, rows,
                                       rg::WriteCoverage::FullOverwrite);
        callbacks.push_back(
            {pass, rg::CopyCallback{[&](rg::CopyContext& copy)
                                    {
                                        if (auto error = copy.CopyTextureToReadback(
                                                read, write.token, {0, layout.rowPitchBytes}))
                                        {
                                            throw std::runtime_error(rhi::FormatError(*error));
                                        }
                                    }}});
        graph.Export(write.version, {rg::Usage::HostRead}, rows);
        const auto plan = Take(graph.Compile({.attachmentLoadStore = true}));
        const auto& input = std::get<rhi::TextureDesc>(plan.GetResources()[source.resource].spec);
        const auto sourceSize = rhi::GetMipExtent(input, 0);
        const auto& targetDesc =
            std::get<rhi::TextureDesc>(plan.GetResources()[texture.GetResourceIndex()].spec);
        Require(sourceSize == composition.source.value_or(composition.target) &&
                    input.format == rhi::TextureFormat::Rgba8Unorm &&
                    rhi::GetMipExtent(targetDesc, 0) == composition.target &&
                    targetDesc.format == desc.format,
                "Composition does not match the actual resources");
        const auto& initial = plan.GetResources()[source.resource].initial;
        const auto& ranges = initial.ranges;
        const rg::ResourceRange fullColor = rg::TextureRange{};
        auto& queue = device.GetGraphicsQueue();
        const auto& pub = frame.publication;
        Require(producer && queue.Owns(*producer) && queue.Owns(pub.point) &&
                    producer->GetValue() == pub.point.GetValue() && ranges.size() == 1 &&
                    ranges.front().contentRevision == frame.color.GetContentRevision() &&
                    initial.borrowedRange == fullColor && ranges.front().range == fullColor &&
                    ranges.front().layout == rhi::ImageLayout::ShaderReadOnly &&
                    initial == source.state.get().GetSnapshot(),
                "Composite imported the wrong scene color");
        auto batch = Take(rg::RecordOffscreen(plan, device, imports, callbacks));
        const auto submitted = Submit(batch);
        const auto point = submitted.point;
        constexpr auto kTimeoutNs =
            std::chrono::duration_cast<std::chrono::nanoseconds>(kTimeout).count();
        const auto complete = [](const auto& result)
        {
            const auto* status = std::get_if<rhi::CompletionStatus>(&result);
            return status && *status == rhi::CompletionStatus::Completed;
        };
        if (!queue.Owns(point) || !complete(queue.Wait(point, kTimeoutNs)) ||
            !complete(queue.Query(point)))
        {
            StopPending("Output completion unconfirmed");
        }
        const auto& run = batch.GetRunRecord();
        Require(point.GetValue() > pub.point.GetValue() &&
                    Take(queue.Query(pub.point)) == rhi::CompletionStatus::Completed &&
                    run.passes.size() == 2 && run.commands.size() == 1 &&
                    std::holds_alternative<rhi::DrawArguments>(run.commands.front().arguments) &&
                    submitted.readbacks.size() == 1 && host.GetLastUse() && color.GetLastUse() &&
                    host.GetLastUse()->GetValue() == point.GetValue() &&
                    color.GetLastUse()->GetValue() == point.GetValue(),
                "Incomplete composite or readback");
        // A declared import is insufficient. Follow the actual composite draw's attachment
        // and descriptor back to the plan, then check the sampled owner's last use.
        const auto& draw = run.commands.front();
        const auto& accesses = plan.GetPasses()[draw.pass].accesses;
        Require(draw.accesses.size() == 2, "Unexpected composite bindings");
        const auto& attachment = accesses.at(draw.accesses[0]);
        const auto& sampled = accesses.at(draw.accesses[1]);
        const auto lastUse = source.state.get().GetLastUse();
        Require(attachment.output && attachment.output->resource == texture.GetResourceIndex() &&
                    sampled.input.resource == source.resource &&
                    sampled.use.usage == rg::Usage::Sampled && sampled.sources.size() == 1 &&
                    sampled.sources[0].range == fullColor &&
                    sampled.sources[0].importedRevision == ranges.front().contentRevision &&
                    lastUse && queue.Owns(*lastUse) && lastUse->GetValue() == point.GetValue(),
                "Composite did not consume the imported version");
        auto mapping =
            Take(device.MapReadback(buffer.GetHandle(), submitted.readbacks.front().record));
        std::ofstream image(std::to_string(pub.sequence) + ".rgba", std::ios::binary);
        image.exceptions(std::ios::badbit | std::ios::failbit);
        for (const auto& row : rows)
        {
            const auto bytes = mapping.GetBytes().subspan(row.offsetBytes, rowBytes);
            image.write(reinterpret_cast<const char*>(bytes.data()), bytes.size());
        }
        image.close();
#if defined(SCENE_RESOLUTION)
        std::cout << "layout sequence=" << pub.sequence << " source=" << sourceSize.width << "x"
                  << sourceSize.height << " target=" << desc.width << "x" << desc.height
                  << " fit=" << composition.source.has_value()
                  << " srgb=" << (composition.encoding == render::SceneOutputEncoding::Srgb)
                  << " pitch=" << layout.rowPitchBytes << '\n';
#endif
        std::cout << "consume sequence=" << pub.sequence << " source=" << source.resource
                  << " sample=" << sampled.input.resource << "/" << sampled.input.version
                  << " state=" << initial.stateRevision
                  << " revision=" << *sampled.sources[0].importedRevision << " range=color:0+1:0+1"
                  << " lastUse=" << lastUse->GetValue() << '\n';
        std::cout << "frame sequence=" << pub.sequence << " scene=" << pub.sceneId
                  << " revision=" << pub.revision << " color=" << frame.color.GetContentRevision()
                  << " point=" << pub.point.GetValue() << " producer=" << producer->GetValue()
                  << " imported=" << *ranges.front().contentRevision
                  << " completed=" << point.GetValue();
    }
}
