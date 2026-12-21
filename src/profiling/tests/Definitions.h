#pragma once

#include <origo/profiling/Definition.h>

namespace origo::profiling::test
{
    inline constexpr Definition<> kWork{{"test", "work", 1, Kind::Scope, "tick", "CPU work",
                                         "thread", "steady clock", Aggregation::Distribution,
                                         "CPU enabled"}};
    inline constexpr Definition<> kWait{{"test", "wait", 1, Kind::Scope, "tick", "Wait interval",
                                         "thread", "steady clock", Aggregation::Distribution,
                                         "CPU enabled"}};
    inline constexpr Definition<uint64_t> kBytes{{"test", "bytes", 1, Kind::Count, "B",
                                                  "Bytes written", "operation", "writer",
                                                  Aggregation::Sum, "counters enabled"}};
    inline constexpr Definition<int64_t> kBalance{{"test", "balance", 1, Kind::Gauge, "items",
                                                   "Item balance", "operation", "queue",
                                                   Aggregation::Last, "counters enabled"}};
    inline constexpr Definition<double> kRatio{{"test", "ratio", 1, Kind::Gauge, "ratio",
                                                "Observed ratio", "operation", "queue",
                                                Aggregation::Peak, "counters enabled"}};
    inline constexpr Definition<bool> kFull{{"test", "full", 1, Kind::Flag, "bool", "Queue full",
                                             "operation", "queue", Aggregation::Raw,
                                             "counters enabled"}};
}
