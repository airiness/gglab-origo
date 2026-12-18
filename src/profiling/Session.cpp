#include <origo/profiling/Session.h>

#include <stdexcept>

namespace origo::profiling
{
    Session::Session(uint64_t run, uint64_t generation, uint32_t definitions, uint32_t scopes,
                     uint32_t counters, Clock clock)
        : m_Run(run), m_Generation(generation), m_Definitions(definitions),
          m_Writer(m_Definitions, scopes, counters, clock)
    {
        if (!run || !generation)
        {
            throw std::invalid_argument("Profiling run and dictionary generation must be nonzero");
        }
    }

    const Entry* Session::Resolve(OperationKey key, uint32_t index) const noexcept
    {
        const auto entries = m_Definitions.Entries();
        return key.run == m_Run && key.dictionary == m_Generation && key.operation &&
                       index < entries.size()
                   ? &entries[index]
                   : nullptr;
    }

    Context Session::Begin(uint64_t operation) noexcept
    {
        return operation ? m_Writer.Begin(operation, m_Next) : Context{};
    }

    std::optional<OperationBlock> Session::Finish() noexcept
    {
        if (auto block = m_Writer.Finish())
        {
            return OperationBlock{{m_Run, m_Generation, block->operation}, *block};
        }
        return std::nullopt;
    }
}
