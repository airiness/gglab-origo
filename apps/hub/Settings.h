#pragma once

#include "Launch.h"

#include <variant>

namespace origo::hub
{
    // A historical selection retains its device but cannot be passed to MakeCommand or Dispatch.
    struct Retired
    {
        std::string mode;
        rhi::BackendKind backend;
        std::optional<rhi::AdapterRequest> adapter;

        bool operator==(const Retired&) const = default;
    };
    using SavedRequest = std::variant<Request, Retired>;

    struct Settings
    {
        SavedRequest last;
        // The other backend keeps its own selection even while it isn't displayed.
        std::optional<rhi::AdapterRequest> otherAdapter;
        std::vector<SavedRequest> favorites;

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
