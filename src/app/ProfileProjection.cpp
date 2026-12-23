#include <origo/app/ProfileProjection.h>

#include <array>

namespace origo::app
{
    size_t ProfileProjection::Sync(const profiling::History& history) noexcept
    {
        namespace p = profiling;
        const auto head = history.Head();
        if (head.run != m_Index.Head().run)
        {
            return 1;
        }
        if (!m_Cursor.run)
        {
            m_Cursor = {head.run, head.generation, 0};
        }

        // Read only the immutable projection of a submitted operation. Actual Work,
        // timing and presentation changes already arrived via their owning adapters.
        const auto project = [&](const p::Sample& sample, uint64_t position, bool recovered)
        {
            const auto& graph = sample.sceneGraph.id;
            const capture::GraphId id{sample.key.run, sample.key.operation, graph.graph,
                                      graph.submission, graph.point};
            const auto* entry = m_Index.Tracked(id);
            if (!entry)
            {
                // Outside our window or never submitted. A conflicting primary at
                // the same operation is a broken link, not missing coverage.
                const auto range = m_Index.Head({id.operation, id.operation});
                return !m_Index.Browse({range}, {}).more;
            }
            const auto& row = *entry;
            const auto& output = sample.outputGraph.id;
            const auto publication =
                sample.scene ? std::optional{capture::Publication{sample.scene, sample.sequence,
                                                                  sample.revision}}
                             : std::nullopt;
            if (row.publication != publication || row.colorRevision != sample.color ||
                bool(output.point) != bool(row.output) ||
                (row.output &&
                 (row.output->id.graph != output.graph ||
                  row.output->id.submission != output.submission ||
                  row.output->id.point != output.point || sample.producerPoint != id.point ||
                  sample.producerColor != row.colorRevision)))
            {
                return false;
            }
            return m_Index.SetProfile(
                id, capture::ProfileSummary{head.generation, position, sample.step, sample.draws,
                                            sample.triangles, sample.valid, recovered});
        };

        const auto recover = [&]()
        {
            // One host boundary. Invalidate old links even if the new generation is empty.
            size_t rejected = 0;
            m_LastGap = {m_Cursor, head};
            m_Index.ProfileGap();
            for (size_t i = 0; i < history.Size(); ++i)
            {
                if (!project(*history.Find(history.At(i)), head.position, true))
                {
                    ++rejected;
                }
            }
            m_Index.ProfileThrough(head.generation, head.position);
            m_Cursor = head;
            return rejected;
        };
        std::array<p::Change, 16> batch{};
        while (m_Cursor != head)
        {
            const auto page = history.Read(m_Cursor, batch);
            if (page.gap || page.stale)
            {
                return recover();
            }
            for (const auto& change : std::span{batch}.first(page.written))
            {
                if (change.kind == p::ChangeKind::Missing)
                {
                    return recover();
                }
                if (change.kind == p::ChangeKind::Published)
                {
                    const auto* sample = history.Find(change.handle);
                    if (!sample || !project(*sample, change.position, false))
                    {
                        // Recycled slot or conflicting projection. Register the gap
                        // before advancing the source cursor.
                        return recover();
                    }
                }
                if (change.kind == p::ChangeKind::Evicted)
                {
                    const auto& source = change.origin;
                    const capture::GraphId id{head.run, change.handle.key.operation, source.graph,
                                              source.submission, source.point};
                    if (m_Index.Find(id) && !m_Index.SetProfile(id, {}))
                    {
                        return recover();
                    }
                }
                // Never advance to the page cutoff before projecting each individual change.
                m_Cursor.position = change.position;
            }
        }
        m_Index.ProfileThrough(head.generation, head.position);
        return 0;
    }
}
