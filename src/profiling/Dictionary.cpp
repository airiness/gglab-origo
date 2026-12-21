#include <origo/profiling/Dictionary.h>

namespace origo::profiling
{
    namespace
    {
        bool Valid(const Entry& entry) noexcept
        {
            const auto& m = entry.metadata;
            if (m.producer.empty() || m.key.empty() || !m.version || m.unit.empty() ||
                m.meaning.empty() || m.domain.empty() || m.source.empty() || m.availability.empty())
            {
                return false;
            }
            switch (m.kind)
            {
            case Kind::Scope:
                return entry.type == ValueType::Ticks && m.aggregation == Aggregation::Distribution;
            case Kind::Count:
                return entry.type == ValueType::Unsigned && m.aggregation == Aggregation::Sum;
            case Kind::Gauge:
                return entry.type != ValueType::Ticks && entry.type != ValueType::Boolean &&
                       (m.aggregation == Aggregation::Last || m.aggregation == Aggregation::Peak ||
                        m.aggregation == Aggregation::Distribution);
            case Kind::Flag:
                return entry.type == ValueType::Boolean && m.aggregation == Aggregation::Raw;
            }
            return false;
        }
    }

    Dictionary::Dictionary(uint32_t capacity) : m_Capacity(capacity)
    {
        m_Entries.reserve(capacity);
    }

    Dictionary::Resolution Dictionary::Insert(const Entry& entry) noexcept
    {
        const auto reject = [this](DefinitionStatus status) noexcept
        {
            if (m_Rejected != UINT64_MAX)
            {
                ++m_Rejected;
            }
            return Resolution{0, status};
        };
        if (!Valid(entry))
        {
            return reject(DefinitionStatus::Invalid);
        }
        const auto& key = entry.metadata;
        for (uint32_t i = 0; i < m_Entries.size(); ++i)
        {
            const auto& existing = m_Entries[i];
            const auto& other = existing.metadata;
            if (other.producer == key.producer && other.key == key.key &&
                other.version == key.version)
            {
                if (other != key || existing.type != entry.type)
                {
                    return reject(DefinitionStatus::Conflict);
                }
                return {i, DefinitionStatus::Ready};
            }
        }
        const auto index = static_cast<uint32_t>(m_Entries.size());
        if (index == m_Capacity)
        {
            return reject(DefinitionStatus::Full);
        }
        m_Entries.push_back(entry);
        return {index, DefinitionStatus::Ready};
    }
}
