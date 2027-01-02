#include <origo/profiling/Dictionary.h>

namespace
{
    using namespace origo::profiling;
    constexpr Definition<> kFrame{{"consumer", "frame", 1, Kind::Scope, "tick", "Frame time",
                                   "thread", "clock", Aggregation::Distribution, "always"}};
}

int main()
{
    using namespace origo::profiling;
    Dictionary dictionary(1);
    const auto id = dictionary.Register<kFrame>();
    return id.Status() == DefinitionStatus::Ready && dictionary.Entries().size() == 1 &&
                   dictionary.Entries().front().metadata == kFrame.metadata
               ? 0
               : 1;
}
