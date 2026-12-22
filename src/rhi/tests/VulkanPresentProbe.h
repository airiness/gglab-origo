#pragma once

namespace origo::rhi::tests
{
    // Start after adapter selection so enumeration of other devices cannot supply the evidence.
    void ObserveVulkanPresentation();
}
