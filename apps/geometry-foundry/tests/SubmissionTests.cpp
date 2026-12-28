#include "Submission.h"

#include <origo/core/Require.h>

#include <iostream>

namespace
{
    using namespace origo;
    using namespace render;
    using core::Require;
    using enum SceneSessionErrorKind;

    // Exercise retry policy independently of any successful scene receipt.
    void Check(SceneSessionErrorKind refusal, bool settle, std::string expected)
    {
        std::string steps;
        auto submit = [&]() -> std::variant<std::monostate, SceneSessionError>
        {
            steps += 'S';
            if (steps.size() == 1)
            {
                return SceneSessionError{refusal,
                                         SceneError{SceneErrorKind::InUse, "script", "attempt"}};
            }
            return std::monostate{};
        };
        auto recover = [&](const SceneSessionError& error)
        {
            steps += error.kind == CancellationPending ? 'C' : 'R';
            if (!settle)
            {
                throw std::runtime_error("Settlement failed");
            }
        };
        try
        {
            static_cast<void>(foundry::SubmitTarget(submit, recover));
            steps += 'Y';
        }
        catch (const std::runtime_error&)
        {
            steps += 'N';
        }
        Require(steps == expected, "Wrong submit, recover or stop order");
    }
}

int main()
try
{
    Check(Retry, true, "SRSY");
    Check(CancellationPending, true, "SCSY");
    Check(CancellationPending, false, "SCN");
    Check(Terminal, true, "SN");
    Check(InvalidWork, true, "SN");
    Require(std::string_view(foundry::ExecutionName(rendergraph::ExecutionStatus::NotEnqueued)) ==
                "not-enqueued",
            "Wrong queue rejection status");

    // A final cancellation still owns its list. Settle it before giving up.
    for (bool succeed : {true, false})
    {
        unsigned calls = 0, drains = 0;
        auto pending = [&]() -> std::variant<std::monostate, SceneSessionError>
        {
            Require(calls == drains, "Retried before cancellation settled");
            if (++calls == 4 && succeed)
            {
                return std::monostate{};
            }
            return SceneSessionError{CancellationPending,
                                     SceneError{SceneErrorKind::InUse, "script", "cancel"}};
        };
        bool completed = false;
        try
        {
            static_cast<void>(foundry::SubmitTarget(pending, [&](const auto&) { ++drains; }));
            completed = true;
        }
        catch (const std::runtime_error&)
        {
        }
        Require(completed == succeed && calls == 4 && drains == (succeed ? 3u : 4u),
                "Incorrect final cancellation or retry");
    }

    unsigned attempts = 0;
    const auto reject = [&]() -> std::variant<std::monostate, SceneSessionError>
    {
        ++attempts;
        return SceneSessionError{Retry, SceneError{SceneErrorKind::InUse, "script", "busy"}};
    };
    try
    {
        static_cast<void>(foundry::SubmitTarget(reject, [](const auto&) {}));
        return 1;
    }
    catch (const std::runtime_error&)
    {
        Require(attempts == 4, "Wrong retry bound");
    }
    return 0;
}
catch (const std::exception& error)
{
    std::cerr << error.what() << '\n';
    return 1;
}
