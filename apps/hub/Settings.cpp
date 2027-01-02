#include "Settings.h"

#include <origo/core/Require.h>

#include <algorithm>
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
        constexpr int kLegacy = 1;
        constexpr int kWithProducer = 2;
        constexpr size_t kMaxBytes = 1024 * 1024;

        constexpr std::pair<Choice, const char*> kChoices[] = {
            {Choice::Courtyard, "courtyard"},
            {Choice::Storm, "geometry-storm"},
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

        Json Encode(const Request& request, bool withProducer)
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
            Require(!request.mesh || UsesCourtyard(request.choice), "Invalid Mesh launch mode");
            if (withProducer && UsesCourtyard(request.choice))
            {
                result["sceneProducer"] = request.mesh ? "mesh" : "direct";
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

        Request Decode(const Json& value, bool withProducer)
        {
            const auto& mode = value.at("mode").get_ref<const std::string&>();
            const auto& backend = value.at("backend").get_ref<const std::string&>();
            Require(backend == "Vulkan" || backend == "D3D12", "Invalid backend");
            const auto kind =
                backend == "Vulkan" ? rhi::BackendKind::Vulkan : rhi::BackendKind::D3D12;
            const auto adapter = DecodeAdapter(value.at("adapter"));
            const bool diagnostics = value.value("diagnostics", false);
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
            Require(value.contains("sceneProducer") == (withProducer && UsesCourtyard(*selected)),
                    "Unexpected or missing scene producer");
            if (value.contains("sceneProducer"))
            {
                const auto& producer = value.at("sceneProducer");
                Require(producer == "direct" || producer == "mesh", "Invalid scene producer");
                request.mesh = producer == "mesh";
            }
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
            const auto& version = json.at("version");
            Require(version.is_number_integer() && (version == kLegacy || version == kWithProducer),
                    "Unsupported settings version");
            const bool withProducer = version == kWithProducer;
            Settings loaded;
            loaded.last = Decode(json.at("last"), withProducer);
            loaded.otherAdapter = DecodeAdapter(json.at("otherAdapter"));
            Require(json.at("favorites").is_array(), "Expected a favorites list");
            for (const auto& value : json.at("favorites"))
            {
                loaded.favorites.push_back(Decode(value, withProducer));
            }
            saved = std::move(loaded);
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
            // An older Hub must reject a Mesh setup instead of launching it as Direct.
            const bool withProducer =
                saved.last.mesh || std::ranges::any_of(saved.favorites, &Request::mesh);
            for (const auto& request : saved.favorites)
            {
                favorites.push_back(Encode(request, withProducer));
            }
            const Json json{{"version", withProducer ? kWithProducer : kLegacy},
                            {"last", Encode(saved.last, withProducer)},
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
