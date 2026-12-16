#pragma once

#include "Dispatch.h"
#include "Settings.h"

#include <span>
#include <string>
#include <vector>

namespace origo::hub
{
    // Client coordinates of visible items in the latest diagnostics frame.
    struct HubControl
    {
        std::string name;
        int left;
        int top;
        int right;
        int bottom;
    };

    // Editing and enumeration are local to one Hub window. Only validated requests leave it.
    class HubUi
    {
    public:
        HubUi(Preferences& preferences, bool background);

        [[nodiscard]] std::optional<Request> Draw(const char* backend, const char* adapter,
                                                  const std::optional<LastRun>& last);

        [[nodiscard]] std::span<const HubControl> GetControls() const { return m_Controls; }

    private:
        void RecordControl(const char* name);
        void Select(const Request& request);
        void ChangeBackend(rhi::BackendKind backend);
        Request Current() const;
        bool Navigation(float width, float height);
        float DeviceFields(float x, float width);
        float ViewerFields(float x, float width, float top);
        std::string Validate(const Command& command);
        void ShowStatus(const std::optional<LastRun>& last, float width);

        Preferences& m_Preferences;
        bool m_Background;
        std::vector<HubControl> m_Controls;
        Request m_Draft;
        std::optional<rhi::AdapterRequest> m_OtherAdapter;
        Choice m_Shot = Choice::Overview;
        Choice m_Console = Choice::List;
        double m_Seconds = 2;
        bool m_Paused = false;
        std::optional<Adapters> m_Adapters;
        std::string m_Notice;
        double m_NoticeUntil = 0;
    };
}
