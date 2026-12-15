#pragma once

#include "GeometryWork.h"

#include <origo/render/test/FixedWorkFixture.h>
#include <origo/rhi/Pipeline.h>

namespace origo::render::test
{
    // Own the test pipelines and pair each consumer with its matching initialization and layout.
    class WorkPrograms
    {
    public:
        WorkPrograms(rhi::Device& device, const std::filesystem::path& directory);
        [[nodiscard]] detail::FixedGeometryWork Fixed(FixedWorkMode mode) const;
        void ConfigureAppend(detail::CompactGeometryWork& programs,
                             const CompactOptions& options) const;
        [[nodiscard]] std::optional<detail::WorkConsumer>
        Consumer(FixedWorkMode mode, const CompactOptions& options) const;

    private:
        struct ConsumerVariant
        {
            rhi::OwnedComputePipeline clear;
            rhi::OwnedComputePipeline consume;
            uint32_t itemStrideBytes = 0;
        };

        rhi::OwnedComputePipeline m_Clear;
        rhi::OwnedComputePipeline m_Build;
        rhi::OwnedComputePipeline m_Fallbacks;
        rhi::OwnedComputePipeline m_TopFirst;
        rhi::OwnedComputePipeline m_ClearCompact;
        rhi::OwnedComputePipeline m_ClearRecorded;
        rhi::OwnedComputePipeline m_Preserve;
        rhi::OwnedComputePipeline m_Record;
        ConsumerVariant m_Ordinary;
        ConsumerVariant m_Traced;
    };
}
