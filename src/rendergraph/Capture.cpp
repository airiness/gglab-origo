#include <origo/rendergraph/Capture.h>

#include "ResourceRange.h"

#include <origo/core/EnumFlags.h>

#include <algorithm>
#include <tuple>

namespace origo::rendergraph
{
    namespace detail
    {
        struct CapturePlanner
        {
            static const PlannedAccess* Find(const ExecutionPlan& plan, AccessToken token)
            {
                const auto passes = plan.GetPasses();
                if (token.m_Graph != plan.m_GraphId || token.m_Pass >= passes.size() ||
                    token.m_Access >= passes[token.m_Pass].accesses.size())
                {
                    return nullptr;
                }
                return &passes[token.m_Pass].accesses[token.m_Access];
            }

            static PassIndex Pass(AccessToken token) { return token.m_Pass; }
        };
    }

    namespace
    {
        bool IsCovered(const PlannedAccess& access, const ResourceRange& range)
        {
            std::vector<ResourceRange> missing{range};
            for (const auto& declared : access.ranges)
            {
                std::vector<ResourceRange> next;
                for (const auto& piece : missing)
                {
                    if (const auto overlap = detail::Intersect(piece, declared))
                    {
                        const auto rest = detail::Subtract(piece, *overlap);
                        next.insert(next.end(), rest.begin(), rest.end());
                    }
                    else
                    {
                        next.push_back(piece);
                    }
                }
                missing = std::move(next);
            }
            return missing.empty();
        }
    }

    std::variant<std::vector<PlannedCapture>, CaptureDiagnostic>
    PlanCaptures(const ExecutionPlan& plan, std::span<const CaptureRequest> requests)
    {
        std::vector<PlannedCapture> captures;
        for (size_t index = 0; index < requests.size(); ++index)
        {
            const auto& request = requests[index];
            const auto* access = detail::CapturePlanner::Find(plan, request.access);
            if (!access)
            {
                return CaptureDiagnostic{
                    CaptureErrorCode::InvalidAccess, index, {}, {}, request.range};
            }
            const bool before = request.position == CapturePosition::Before;
            const auto pass = detail::CapturePlanner::Pass(request.access);
            const auto version = before ? std::optional{access->input} : access->output;
            const auto error = [&](CaptureErrorCode code)
            { return CaptureDiagnostic{code, index, pass, version, request.range}; };
            if (!version || (before && access->mode == AccessMode::Write))
            {
                return error(CaptureErrorCode::InvalidAccess);
            }

            const auto& resource = plan.GetResources()[version->resource];
            if (!detail::Contains(detail::WholeRange(resource), request.range) ||
                !IsCovered(*access, request.range))
            {
                return error(CaptureErrorCode::InvalidRange);
            }
            if (!before && ((access->attachment &&
                             access->attachment->store == rhi::AttachmentStoreOp::Discard) ||
                            (access->mode != AccessMode::ReadWrite &&
                             access->coverage != WriteCoverage::FullOverwrite)))
            {
                return error(CaptureErrorCode::UndefinedContents);
            }
            if (resource.origin == ResourceOrigin::Acquired)
            {
                return error(CaptureErrorCode::UnsupportedTarget);
            }

            const auto* texture = std::get_if<rhi::TextureDesc>(&resource.spec);
            bool copySource;
            if (texture)
            {
                const auto& range = std::get<TextureRange>(request.range);
                if (texture->format != rhi::TextureFormat::Rgba8Unorm || range.mipCount != 1 ||
                    range.layerCount != 1)
                {
                    return error(CaptureErrorCode::UnsupportedTarget);
                }
                copySource = core::HasAnyFlags(texture->usage, rhi::TextureUsage::CopySource);
            }
            else
            {
                const auto& buffer = std::get<rhi::BufferDesc>(resource.spec);
                if (buffer.memoryUsage == rhi::MemoryUsage::Readback)
                {
                    return error(CaptureErrorCode::UnsupportedTarget);
                }
                copySource = core::HasAnyFlags(buffer.usage, rhi::BufferUsage::CopySource);
            }
            if (!copySource && resource.origin != ResourceOrigin::Transient)
            {
                return error(CaptureErrorCode::MissingCopySource);
            }

            const auto found = std::ranges::find_if(
                captures,
                [&](const PlannedCapture& capture)
                {
                    return capture.pass == pass && capture.position == request.position &&
                           capture.version == *version && capture.range == request.range;
                });
            if (found != captures.end())
            {
                found->requests.push_back(index);
                continue;
            }

            auto& capture = captures.emplace_back(
                PlannedCapture{pass, request.position, *version, request.range, {}, {index}});
            if (before)
            {
                for (auto source : access->sources)
                {
                    if (const auto overlap = detail::Intersect(source.range, request.range))
                    {
                        source.range = *overlap;
                        capture.contents.push_back(std::move(source));
                    }
                }
            }
            else
            {
                capture.contents.push_back({request.range, version->version, pass, {}});
            }
        }
        std::ranges::stable_sort(captures, {}, [](const PlannedCapture& capture)
                                 { return std::pair{capture.pass, capture.position}; });
        return captures;
    }
}
