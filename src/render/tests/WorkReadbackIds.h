#pragma once

#include <origo/core/Require.h>
#include <origo/render/test/FixedWorkFixture.h>

namespace origo::render::test
{
    // The fake device reports creation order, not mapping or delivery order. Take only the
    // current submission's IDs so a missing copy cannot silently borrow an earlier target.
    struct WorkReadbackIds
    {
        WorkReadbackIds(std::span<const uint64_t> created, size_t probes, bool compact,
                        const CompactOptions& options, bool statistics = false)
        {
            const bool copyList =
                !statistics && compact && (options.capacity != 0u || options.guard);
            const size_t metadata = compact ? 3 : 0;
            const bool checkItems = options.consume && options.capacity != 0u;
            const auto expected = probes + !statistics + copyList + metadata + options.record +
                                  checkItems + (checkItems && options.traceLoads);
            core::Require(created.size() == expected, "Unexpected number of readback targets");
            if (probes)
            {
                firstProbe = created.front();
            }
            size_t next = probes;
            if (!statistics)
            {
                fixed = created[next++];
            }
            if (copyList)
            {
                list = created[next++];
            }
            if (compact)
            {
                counts = created[next++];
                bucket = created[next++];
                diagnostics = created[next++];
            }
            if (options.record)
            {
                reservations = created[next++];
            }
            if (checkItems)
            {
                checks = created[next++];
                if (options.traceLoads)
                {
                    loads = created[next];
                }
            }
        }

        uint64_t firstProbe = 0;
        uint64_t fixed = 0;
        uint64_t list = 0;
        uint64_t counts = 0;
        uint64_t bucket = 0;
        uint64_t diagnostics = 0;
        uint64_t reservations = 0;
        uint64_t checks = 0;
        uint64_t loads = 0;
    };
}
