#include <origo/rendergraph/Graph.h>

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
            if (const auto* bytes = std::get_if<BufferRange>(&range))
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
            out << (std::holds_alternative<TextureSpec>(resource.spec) ? " texture" : " buffer");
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
}
