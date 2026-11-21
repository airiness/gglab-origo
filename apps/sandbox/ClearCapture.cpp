#include "ClearCapture.h"

#include <nlohmann/json.hpp>

#include <format>
#include <iostream>

namespace origo::sandbox
{
    namespace
    {
        using Json = nlohmann::json;

        void PrintCaptureRecord(const Json& record)
        {
            std::cout << "ORIGO_CAPTURE "
                      << record.dump(-1, ' ', false, Json::error_handler_t::replace) << std::endl;
        }

        void ReportDevice(const rhi::AdapterInfo& adapter)
        {
            Json driver = nullptr;
            if (adapter.driver)
            {
                driver = {{"name", adapter.driver->name}, {"info", adapter.driver->info}};
            }
            Json backend = Json::object();
            for (const auto& detail : adapter.backendDetails)
            {
                backend[detail.key] = detail.value;
            }
            PrintCaptureRecord(
                {{"type", "device"},
                 {"build", ORIGO_BUILD_CONFIGURATION},
                 {"uuid", FormatUuid(adapter.deviceUuid)},
                 {"luid", adapter.deviceLuid ? Json(FormatLuid(*adapter.deviceLuid)) : Json()},
                 {"name", adapter.name},
                 {"apiVersion", FormatVersion(adapter.apiVersion)},
                 {"driver", driver},
                 {"backend", backend},
                 {"queueIndex", 0}});
        }
    }

    std::string FormatVersion(rhi::ApiVersion version)
    {
        return std::format("{}.{}.{}", version.major, version.minor, version.patch);
    }

    std::string FormatUuid(const rhi::AdapterUuid& uuid)
    {
        std::string text;
        for (size_t i = 0; i < uuid.size(); ++i)
        {
            if (i == 4 || i == 6 || i == 8 || i == 10)
            {
                text += '-';
            }
            text += std::format("{:02x}", uuid[i]);
        }
        return text;
    }

    std::string FormatLuid(const rhi::AdapterLuid& luid)
    {
        std::string text;
        for (const uint8_t byte : luid)
        {
            text += std::format("{:02x}", byte);
        }
        return text;
    }

    void ReportCaptureError(const rhi::RhiError& error, std::optional<size_t> frameIndex)
    {
        PrintCaptureRecord({{"type", "error"},
                            {"operation", error.operation},
                            {"message", error.message},
                            {"backendCode", error.backendCode},
                            {"frameIndex", frameIndex}});
    }

    ExitCode CaptureFrames(rhi::OffscreenDevice& device, const ClearPair& colors)
    {
        ReportDevice(device.GetAdapterInfo());
        for (size_t i = 0; i < colors.size(); ++i)
        {
            const auto result = device.ClearAndReadBack(colors[i]);
            if (const auto* error = std::get_if<rhi::RhiError>(&result))
            {
                ReportCaptureError(*error, i);
                return ExitCode::Failure;
            }
            const auto& frame = std::get<rhi::OffscreenReadback>(result);
            std::string bytes;
            for (const auto& pixel : frame.pixels)
            {
                bytes +=
                    std::format("{:02x}{:02x}{:02x}{:02x}", pixel[0], pixel[1], pixel[2], pixel[3]);
            }
            // This RHI readback owns tightly packed RGBA8 rows (bufferRowLength = 0).
            PrintCaptureRecord({{"type", "frame"},
                                {"index", i},
                                {"width", frame.kWidth},
                                {"height", frame.kHeight},
                                {"format", "RGBA8_UNORM"},
                                {"offsetBytes", 0},
                                {"rowPitchBytes", frame.kWidth * sizeof(frame.pixels.front())},
                                {"graphicsTimelineValue", frame.graphicsTimelineValue},
                                {"bytes", bytes}});
        }
        return ExitCode::Success;
    }
}
