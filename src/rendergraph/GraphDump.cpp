#include <origo/rendergraph/Synchronization.h>

#include <array>
#include <locale>
#include <ostream>
#include <sstream>
#include <string_view>

namespace origo::rendergraph
{
    namespace
    {
        void WriteName(std::ostream& out, std::string_view name)
        {
            out << '"';
            for (const char character : name)
            {
                switch (character)
                {
                case '"':
                    out << "\\\"";
                    break;
                case '\\':
                    out << "\\\\";
                    break;
                case '\n':
                    out << "\\n";
                    break;
                case '\r':
                    out << "\\r";
                    break;
                case '\t':
                    out << "\\t";
                    break;
                default:
                    out << character;
                    break;
                }
            }
            out << '"';
        }

        void WriteVersion(std::ostream& out, VersionId id)
        {
            out << 'r' << id.resource << ".v" << id.version;
        }

        void WriteRange(std::ostream& out, const ResourceRange& range)
        {
            if (const auto* bytes = std::get_if<rhi::BufferRange>(&range))
            {
                out << "bytes[" << bytes->offsetBytes << ','
                    << bytes->offsetBytes + bytes->sizeBytes << ')';
            }
            else
            {
                const auto& texture = std::get<TextureRange>(range);
                out << (texture.aspect == TextureAspect::Color ? "color" : "depth") << " mip["
                    << texture.firstMip << ',' << texture.firstMip + texture.mipCount << ") layer["
                    << texture.firstLayer << ',' << texture.firstLayer + texture.layerCount << ')';
            }
        }

        std::string_view UsageName(Usage usage)
        {
            switch (usage)
            {
            case Usage::ColorAttachment:
                return "color-attachment";
            case Usage::DepthAttachment:
                return "depth-attachment";
            case Usage::Sampled:
                return "sampled";
            case Usage::ShaderResource:
                return "shader-resource";
            case Usage::ConstantBuffer:
                return "constant-buffer";
            case Usage::StructuredUav:
                return "structured-uav";
            case Usage::CopySource:
                return "copy-source";
            case Usage::CopyDestination:
                return "copy-destination";
            case Usage::IndirectArgument:
                return "indirect-argument";
            case Usage::HostRead:
                return "host-read";
            case Usage::Present:
                return "present";
            }
            return "unknown";
        }

        std::string_view KindName(PassKind kind)
        {
            switch (kind)
            {
            case PassKind::Graphics:
                return "graphics";
            case PassKind::Compute:
                return "compute";
            case PassKind::Copy:
                return "copy";
            }
            return "unknown";
        }

        std::string_view HazardName(HazardKind kind)
        {
            switch (kind)
            {
            case HazardKind::ReadAfterWrite:
                return "RAW";
            case HazardKind::WriteAfterRead:
                return "WAR";
            case HazardKind::WriteAfterWrite:
                return "WAW";
            case HazardKind::LayoutTransition:
                return "layout";
            case HazardKind::Visibility:
                return "visibility";
            }
            return "unknown";
        }

        std::string_view BoundaryName(Boundary boundary)
        {
            switch (boundary)
            {
            case Boundary::Import:
                return "import";
            case Boundary::Pass:
                return "pass";
            case Boundary::Export:
                return "export";
            case Boundary::Observation:
                return "observation";
            case Boundary::ObservationRestore:
                return "observation restore";
            }
            return "unknown";
        }

        std::string_view LayoutName(rhi::ImageLayout layout)
        {
            switch (layout)
            {
            case rhi::ImageLayout::Undefined:
                return "Undefined";
            case rhi::ImageLayout::ColorAttachment:
                return "ColorAttachment";
            case rhi::ImageLayout::CopySource:
                return "CopySource";
            case rhi::ImageLayout::Present:
                return "Present";
            case rhi::ImageLayout::CopyDestination:
                return "CopyDestination";
            case rhi::ImageLayout::ShaderReadOnly:
                return "ShaderReadOnly";
            case rhi::ImageLayout::DepthAttachment:
                return "DepthAttachment";
            }
            return "unknown";
        }

        std::string_view AccessName(rhi::Access access)
        {
            switch (access)
            {
            case rhi::Access::IndirectArgumentRead:
                return "IndirectArgumentRead";
            case rhi::Access::None:
                return "None";
            case rhi::Access::ColorAttachmentWrite:
                return "ColorAttachmentWrite";
            case rhi::Access::CopyRead:
                return "CopyRead";
            case rhi::Access::CopyWrite:
                return "CopyWrite";
            case rhi::Access::HostRead:
                return "HostRead";
            case rhi::Access::ShaderRead:
                return "ShaderRead";
            case rhi::Access::ShaderReadWrite:
                return "ShaderReadWrite";
            case rhi::Access::ConstantRead:
                return "ConstantRead";
            case rhi::Access::DepthAttachmentReadWrite:
                return "DepthAttachmentReadWrite";
            case rhi::Access::ColorAttachmentReadWrite:
                return "ColorAttachmentReadWrite";
            }
            return "unknown";
        }

        void WriteAccess(std::ostream& out, const PlannedAccess& access)
        {
            out << UsageName(access.use.usage) << ' ';
            WriteVersion(out, access.input);
            if (access.output)
            {
                out << " -> ";
                WriteVersion(out, *access.output);
            }
            for (const auto& range : access.ranges)
            {
                out << ' ';
                WriteRange(out, range);
            }
            if (access.published)
            {
                out << " set=" << access.published->setRevision
                    << " view=" << access.published->view.viewId;
            }
            out << '\n';
            for (const auto& source : access.sources)
            {
                out << "    ";
                WriteRange(out, source.range);
                out << " <- ";
                WriteVersion(out, {access.input.resource, source.version});
                if (source.producer)
                {
                    out << " p" << *source.producer;
                }
                if (source.importedRevision)
                {
                    out << " import revision=" << *source.importedRevision;
                }
                out << '\n';
            }
        }
    }

    std::string DumpGraph(const ExecutionPlan& plan)
    {
        std::ostringstream out;
        out.imbue(std::locale::classic());
        const auto resources = plan.GetResources();
        for (ResourceIndex index = 0; index < resources.size(); ++index)
        {
            const auto& resource = resources[index];
            out << 'r' << index << ' ';
            WriteName(out, resource.name);
            out << (std::holds_alternative<rhi::TextureDesc>(resource.spec) ? " texture"
                                                                            : " buffer");
            switch (resource.origin)
            {
            case ResourceOrigin::Transient:
                out << " transient";
                break;
            case ResourceOrigin::Imported:
                out << " imported";
                break;
            case ResourceOrigin::Acquired:
                out << " acquired";
                break;
            }
            out << '\n';
        }

        const auto passes = plan.GetPasses();
        for (PassIndex index = 0; index < passes.size(); ++index)
        {
            const auto& pass = passes[index];
            out << 'p' << index << ' ';
            WriteName(out, pass.name);
            out << ' ' << KindName(pass.kind) << '\n';
            for (const auto& set : pass.publishedSets)
            {
                out << "  set=" << set.revision << " table=";
                WriteVersion(out, set.table);
                out << '\n';
            }
            for (const auto& access : pass.accesses)
            {
                switch (access.mode)
                {
                case AccessMode::Read:
                    out << "  read ";
                    break;
                case AccessMode::Write:
                    out << "  write ";
                    break;
                case AccessMode::ReadWrite:
                    out << "  read-write ";
                    break;
                }
                WriteAccess(out, access);
            }
        }
        for (const auto& access : plan.GetExports())
        {
            out << "export ";
            WriteAccess(out, access);
        }
        return std::move(out).str();
    }

    std::string DumpSynchronization(const SynchronizationPlan& plan)
    {
        std::ostringstream out;
        out.imbue(std::locale::classic());
        const auto location = [&](AccessLocation site)
        {
            out << BoundaryName(site.boundary) << ' ' << site.index;
            if (site.boundary == Boundary::Pass)
            {
                out << '.' << site.access;
            }
        };
        const auto scope = [&](rhi::AccessScope value)
        {
            using Stage = rhi::PipelineStage;
            constexpr std::array stages{
                std::pair{Stage::ColorAttachmentOutput, "ColorAttachmentOutput"},
                std::pair{Stage::Copy, "Copy"},
                std::pair{Stage::Host, "Host"},
                std::pair{Stage::VertexShader, "Vertex"},
                std::pair{Stage::FragmentShader, "Fragment"},
                std::pair{Stage::ComputeShader, "Compute"},
                std::pair{Stage::MeshShader, "Mesh"},
                std::pair{Stage::DrawIndirect, "DrawIndirect"},
                std::pair{Stage::DepthTests, "DepthTests"}};
            out << AccessName(value.access) << '@';
            if (value.stage == Stage::None)
            {
                out << "None";
            }
            bool wroteStage = false;
            for (const auto& [flag, name] : stages)
            {
                if ((value.stage & flag) != Stage::None)
                {
                    out << (wroteStage ? "|" : "") << name;
                    wroteStage = true;
                }
            }
        };
        for (size_t index = 0; index < plan.hazards.size(); ++index)
        {
            const auto& hazard = plan.hazards[index];
            out << 'h' << index << ' ' << HazardName(hazard.kind) << " r" << hazard.resource << ' ';
            WriteRange(out, hazard.physicalRange);
            out << ' ';
            location(hazard.earlier);
            out << " -> ";
            location(hazard.later);
            out << '\n';
        }
        const auto writeBarrier =
            [&](const PlannedBarrier& barrier, std::optional<size_t> observation, bool afterCopy)
        {
            out << "barrier r" << barrier.resource << ' ';
            WriteRange(out, barrier.physicalRange);
            if (observation)
            {
                out << (afterCopy ? " after observation " : " before observation ") << *observation;
            }
            else if (barrier.beforePass)
            {
                out << " before p" << *barrier.beforePass;
            }
            else
            {
                out << " at export";
            }
            if (barrier.texture)
            {
                out << ' ' << LayoutName(barrier.texture->before) << " -> "
                    << LayoutName(barrier.texture->after);
            }
            out << ' ';
            scope(barrier.source);
            out << " -> ";
            scope(barrier.destination);
            for (const auto hazard : barrier.hazards)
            {
                out << " h" << hazard;
            }
            out << '\n';
        };
        for (const auto& barrier : plan.barriers)
        {
            writeBarrier(barrier, {}, false);
        }
        for (size_t index = 0; index < plan.observations.size(); ++index)
        {
            for (const auto& barrier : plan.observations[index].beforeCopy)
            {
                writeBarrier(barrier, index, false);
            }
            for (const auto& barrier : plan.observations[index].afterCopy)
            {
                writeBarrier(barrier, index, true);
            }
        }
        return std::move(out).str();
    }
}
