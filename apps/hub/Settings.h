#pragma once

#include "Launch.h"

namespace origo::hub
{
    struct Settings
    {
        Request last;
        // The other backend keeps its own selection even while it isn't displayed.
        std::optional<rhi::AdapterRequest> otherAdapter;
        std::vector<Request> favorites;

        bool operator==(const Settings&) const = default;
    };

    // Stored beside this configuration's executable. Never persist an executable path or argv.
    struct Preferences
    {
        std::filesystem::path directory;
        Settings saved;
        std::string warning;
        bool writable = true;

        Preferences() = default;
        explicit Preferences(std::filesystem::path directory);
        void Save();
    };
}
