#include <origo/capture/Submission.h>

namespace origo::capture
{
    bool Submission::BindOutput(SubmittedGraph graph, uint64_t producerPoint,
                                uint64_t importedColor, bool window) noexcept
    {
        const auto& source = primary.id;
        const auto& id = graph.id;
        if (output || skipped != AcquireSkip::None || !source.run || !source.operation ||
            !source.graph || !source.submission || !source.point || source.run != id.run ||
            source.operation != id.operation || !id.graph || !id.submission ||
            id.graph == source.graph || id.submission == source.submission ||
            id.point <= source.point || producerPoint != source.point ||
            importedColor != colorRevision)
        {
            return false;
        }
        output = graph;
        presentation = window ? Presentation::Pending : Presentation::Offscreen;
        return true;
    }

    bool Submission::Present(GraphId id, Presentation result) noexcept
    {
        if (!output || output->id != id || presentation != Presentation::Pending ||
            result == Presentation::None || result == Presentation::Offscreen ||
            result == Presentation::Pending)
        {
            return false;
        }
        presentation = result;
        return true;
    }

    bool Submission::DeliverWork(Publication origin, uint64_t point,
                                 std::optional<WorkCounts> value) noexcept
    {
        if (work != Delivery::Pending || publication != origin || primary.id.point != point)
        {
            return false;
        }
        counts = value;
        work = value ? Delivery::Available : Delivery::Failed;
        return true;
    }

    bool Submission::DeliverTiming(GraphId id, TimingSource source,
                                   std::optional<double> nanoseconds) noexcept
    {
        auto* graph = primary.id == id ? &primary : output && output->id == id ? &*output : nullptr;
        if (!graph || graph->timing != Delivery::Pending || graph->source != source)
        {
            return false;
        }
        graph->nanoseconds = nanoseconds;
        graph->timing = nanoseconds ? Delivery::Available : Delivery::Failed;
        return true;
    }

    bool Submission::Pending() const noexcept
    {
        return work == Delivery::Pending || presentation == Presentation::Pending ||
               primary.timing == Delivery::Pending ||
               (output && output->timing == Delivery::Pending);
    }
}
