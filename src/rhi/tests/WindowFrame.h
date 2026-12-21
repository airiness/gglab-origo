#pragma once

#include <origo/rhi/Swapchain.h>

#include <array>
#include <optional>

namespace origo::rhi::tests
{
    // The window can stop drawing at any time. Keep all outstanding credentials here until
    // presentation or return succeeds, including when recording failed before a list existed.
    class WindowFrame
    {
    public:
        WindowFrame(Queue& queue, Swapchain& swapchain) : m_Queue(queue), m_Swapchain(swapchain) {}

        [[nodiscard]] bool Pending() const { return m_Acquired || m_Present; }
        [[nodiscard]] std::optional<PresentStatus>
        Render(bool cyan, const GraphicsPipelineHandle* triangle = nullptr);
        [[nodiscard]] std::optional<PresentStatus> Settle();

    private:
        Queue& m_Queue;
        Swapchain& m_Swapchain;
        std::optional<AcquiredImage> m_Acquired;
        std::optional<CommandList> m_List;
        std::optional<PresentableImage> m_Present;
        std::array<std::optional<SyncPoint>, 2> m_LastUse;
        size_t m_Slot = 0;
        const char* m_Batch = nullptr;
        uint64_t m_Value = 0;
        bool m_Suboptimal = false;
    };
}
