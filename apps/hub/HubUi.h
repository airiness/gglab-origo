#pragma once

#include "Dispatch.h"
#include "Settings.h"

namespace origo::hub
{
    // Editing and enumeration are local to one Hub window. Only validated requests leave it.
    class HubUi
    {
    public:
        HubUi(Preferences& preferences, bool background);

        [[nodiscard]] std::optional<Request> Draw(const char* backend, const char* adapter,
                                                  const std::optional<LastRun>& last);

    private:
        void Select(const Request& request);
        void ChangeBackend(rhi::BackendKind backend);
        Request Current() const;
        bool Navigation(float width, float height);
        void DeviceFields(float x, float width);
        std::string Validate(const Command& command);
        void ShowStatus(const std::optional<LastRun>& last, float width);

        Preferences& m_Preferences;
        bool m_Background;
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
