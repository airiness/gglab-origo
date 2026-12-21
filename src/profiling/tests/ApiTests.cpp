#include <origo/profiling/Context.h>

#include <type_traits>

using namespace origo::profiling;

static_assert(std::is_trivially_copyable_v<Context>);
static_assert(!std::is_copy_constructible_v<Scope> && !std::is_move_constructible_v<Scope>);
static_assert(std::is_nothrow_destructible_v<Scope>);

int main()
{
    int contexts = 0;
    int ids = 0;
    int values = 0;
    [[maybe_unused]] const auto borrow = [&]() noexcept
    {
        ++contexts;
        return Context{};
    };
    ORIGO_PROFILE_SCOPE(borrow(), (++ids, ScopeId{}));
    ORIGO_PROFILE_COUNTER(borrow(), (++ids, CounterId<uint64_t>{}), (++values, uint64_t{42}));
    Context{}.Write(CounterId<bool>{},
                    [&]() noexcept
                    {
                        ++values;
                        return true;
                    });
#if defined(ORIGO_DISABLE_PROFILING)
    // The compiled-out producer does not even need the definitions of these symbols.
    ORIGO_PROFILE_SCOPE(AbsentContext(), absentScope);
    ORIGO_PROFILE_COUNTER(AbsentContext(), absentCounter, Expensive());
    constexpr int kExpectedContexts = 0;
#else
    constexpr int kExpectedContexts = 2;
#endif
    return contexts == kExpectedContexts && ids == 0 && values == 0 ? 0 : 1;
}
