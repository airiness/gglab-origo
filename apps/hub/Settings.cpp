#include "Settings.h"

#include <origo/core/Require.h>

#include <chrono>
#include <cmath>
#include <fstream>
#include <limits>
#include <utility>

#include <nlohmann/json.hpp>

namespace origo::hub
{
    namespace
    {
        using Json = nlohmann::json;
        using core::Require;
        constexpr auto kFile = "origo-hub.json";
        constexpr int kVersion = 1;
        constexpr size_t kMaxBytes = 1024 * 1024;

        constexpr std::pair<Choice, const char*> kChoices[] = {
            {Choice::Courtyard, "courtyard"},
            {Choice::Overview, "overview"},
            {Choice::Reverse, "reverse"},
            {Choice::ReverseEdited, "reverse-edited"},
            {Choice::Fixture, "raster-fixture"},
            {Choice::List, "console-list"},
            {Choice::Interactive, "console-interactive"},
            {Choice::Watch, "console-watch"}};

        std::string EncodeAdapter(const std::optional<rhi::AdapterRequest>& adapter)
        {
            return adapter ? rhi::FormatAdapterRequest(*adapter) : "auto";
        }

        std::optional<rhi::AdapterRequest> DecodeAdapter(const Json& value)
        {
            const auto id = value.get<std::string>();
            if (id == "auto")
            {
                return {};
            }
            auto request = rhi::ParseAdapterRequest(id);
            Require(request.has_value(), "Invalid adapter identity");
            return request;
        }

        Json Encode(const Request& request)
        {
            Json result{{"backend", BackendName(request.backend)},
                        {"adapter", EncodeAdapter(request.adapter)}};
            for (const auto& [choice, id] : kChoices)
            {
                if (choice == request.choice)
                {
                    result["mode"] = id;
                }
            }
            if (request.animationTime)
            {
                result["animationTime"] = *request.animationTime;
            }
            if (request.diagnostics)
            {
                result["diagnostics"] = true;
            }
            if (request.work != WorkMode::None)
            {
                result["geometryWork"] =
                    request.work == WorkMode::Detailed ? "detailed" : "statistics";
                if (request.workCapacity)
                {
                    result["workCapacity"] = *request.workCapacity;
                }
            }
            return result;
        }

        SavedRequest Decode(const Json& value)
        {
            const auto& mode = value.at("mode").get_ref<const std::string&>();
            const auto& backend = value.at("backend").get_ref<const std::string&>();
            Require(backend == "Vulkan" || backend == "D3D12", "Invalid backend");
            const auto kind =
                backend == "Vulkan" ? rhi::BackendKind::Vulkan : rhi::BackendKind::D3D12;
            const auto adapter = DecodeAdapter(value.at("adapter"));
            const bool diagnostics = value.value("diagnostics", false);
            if (mode == "clear" || mode == "triangle" || mode == "menu")
            {
                Require(!diagnostics && !value.contains("geometryWork") &&
                            !value.contains("workCapacity") && !value.contains("animationTime"),
                        "Invalid options for retired mode");
                return Retired{mode, kind, adapter};
            }
            std::optional<Choice> selected;
            for (const auto& [choice, id] : kChoices)
            {
                if (mode == id)
                {
                    selected = choice;
                    break;
                }
            }
            Require(selected.has_value(), "Unknown launch mode");
            Request request{*selected, kind, adapter};
            request.diagnostics = diagnostics;
            Require(!diagnostics || !IsConsole(*selected), "Invalid diagnostics option");
            if (value.contains("geometryWork"))
            {
                const auto& work = value.at("geometryWork");
                Require(!IsConsole(*selected) && (work == "statistics" || work == "detailed"),
                        "Invalid geometry work mode");
                request.work = work == "detailed" ? WorkMode::Detailed : WorkMode::Statistics;
            }
            if (value.contains("workCapacity"))
            {
                const auto& capacity = value.at("workCapacity");
                Require(request.work != WorkMode::None && capacity.is_number_unsigned() &&
                            capacity <= std::numeric_limits<uint32_t>::max(),
                        "Invalid geometry work capacity");
                request.workCapacity = capacity.get<uint32_t>();
            }
            if (value.contains("animationTime"))
            {
                Require(value.at("animationTime").is_number(), "Invalid animation time");
                const auto seconds = value.at("animationTime").get<double>();
                Require(request.choice == Choice::Courtyard && std::isfinite(seconds) &&
                            seconds >= 0,
                        "Invalid animation time");
                request.animationTime = seconds;
            }
            // A build can lose capabilities. Retain the request and validate at use time.
            return request;
        }
    }

    Preferences::Preferences(std::filesystem::path location) : directory(std::move(location))
    {
        try
        {
            const auto path = directory / kFile;
            if (!std::filesystem::exists(path))
            {
                return;
            }
            Require(std::filesystem::file_size(path) <= kMaxBytes, "Settings file too large");
            std::ifstream input(path, std::ios::binary);
            Require(input.good(), "Cannot open settings");
            const auto json = Json::parse(input);
            Require(json.at("version").is_number_integer() && json.at("version") == kVersion,
                    "Unsupported settings version");
            Settings loaded;
            loaded.last = Decode(json.at("last"));
            loaded.otherAdapter = DecodeAdapter(json.at("otherAdapter"));
            Require(json.at("favorites").is_array(), "Expected a favorites list");
            bool retired = std::holds_alternative<Retired>(loaded.last);
            for (const auto& value : json.at("favorites"))
            {
                loaded.favorites.push_back(Decode(value));
                retired |= std::holds_alternative<Retired>(loaded.favorites.back());
            }
            saved = std::move(loaded);
            if (retired)
            {
                writable = false;
                warning = "origo-hub.json contains retired modes. Changes are session only. "
                          "Move the file aside to save new settings.";
            }
        }
        catch (const std::exception& error)
        {
            // Leave a corrupt file or newer schema intact for inspection.
            writable = false;
            warning = std::string("Ignoring origo-hub.json (session only): ") + error.what();
        }
    }

    void Preferences::Save()
    {
        if (!writable)
        {
            return;
        }
        std::filesystem::path temporary;
        try
        {
            Json favorites = Json::array();
            for (const auto& request : saved.favorites)
            {
                favorites.push_back(Encode(std::get<Request>(request)));
            }
            const Json json{{"version", kVersion},
                            {"last", Encode(std::get<Request>(saved.last))},
                            {"otherAdapter", EncodeAdapter(saved.otherAdapter)},
                            {"favorites", std::move(favorites)}};
            const auto data = json.dump(2) + "\n";
            Require(data.size() <= kMaxBytes, "Settings file too large");
            const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
            temporary = directory / ("origo-hub." + std::to_string(stamp) + ".tmp");
            std::ofstream output(temporary, std::ios::binary);
            output << data;
            output.close();
            Require(output.good(), "Cannot write temporary file");
            std::filesystem::rename(temporary, directory / kFile);
            warning.clear();
        }
        catch (const std::exception& error)
        {
            std::error_code ignored;
            if (!temporary.empty())
            {
                std::filesystem::remove(temporary, ignored);
            }
            warning = std::string("Cannot save origo-hub.json (session only): ") + error.what();
        }
    }
}
