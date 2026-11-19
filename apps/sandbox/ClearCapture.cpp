#include "ClearCapture.h"

#include <format>
#include <iostream>
#include <string_view>

namespace origo::sandbox
{
    namespace
    {
        std::string JsonString(std::string_view value)
        {
            std::string result = "\"";
            for (char c : value)
            {
                if (c == '"' || c == '\\')
                {
                    result += '\\';
                }
                else if (static_cast<unsigned char>(c) < 0x20)
                {
                    result += std::format("\\u{:04x}", static_cast<unsigned char>(c));
                    continue;
                }
                result += c;
            }
            result += '"';
            return result;
        }

        void ReportDevice(const rhi::AdapterInfo& adapter)
        {
            std::string driver = "null";
            if (adapter.driver)
            {
                const auto& info = *adapter.driver;
                driver = std::format(R"({{"name":{},"info":{},"id":{},"conformanceVersion":{}}})",
                                     JsonString(info.name), JsonString(info.info), info.id,
                                     JsonString(info.conformanceVersion));
            }
            std::cout
                << std::format(
                       R"(ORIGO_CAPTURE {{"type":"device","build":{},"uuid":{},"name":{},"apiVersion":{},"driverVersionRaw":{},"driver":{},"graphicsQueueFamily":{},"queueIndex":0}})",
                       JsonString(ORIGO_BUILD_CONFIGURATION),
                       JsonString(FormatUuid(adapter.deviceUuid)), JsonString(adapter.name),
                       JsonString(FormatVersion(adapter.apiVersion)), adapter.driverVersion, driver,
                       *adapter.graphicsQueueFamilyIndex)
                << std::endl;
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

    void ReportCaptureError(const rhi::RhiError& error, std::optional<size_t> frameIndex)
    {
        std::cout
            << std::format(
                   R"(ORIGO_CAPTURE {{"type":"error","operation":{},"message":{},"backendCode":{},"frameIndex":{}}})",
                   JsonString(error.operation), JsonString(error.message),
                   error.backendCode ? std::to_string(*error.backendCode) : "null",
                   frameIndex ? std::to_string(*frameIndex) : "null")
            << std::endl;
    }

    int CaptureFrames(rhi::OffscreenDevice& device, const ClearPair& colors)
    {
        ReportDevice(device.GetAdapterInfo());
        for (size_t i = 0; i < colors.size(); ++i)
        {
            const auto result = device.ClearAndReadBack(colors[i]);
            if (const auto* error = std::get_if<rhi::RhiError>(&result))
            {
                ReportCaptureError(*error, i);
                return 1;
            }
            const auto& frame = std::get<rhi::OffscreenReadback>(result);
            std::string bytes;
            for (const auto& pixel : frame.pixels)
            {
                bytes +=
                    std::format("{:02x}{:02x}{:02x}{:02x}", pixel[0], pixel[1], pixel[2], pixel[3]);
            }
            // This RHI readback owns tightly packed RGBA8 rows (bufferRowLength = 0).
            std::cout
                << std::format(
                       R"(ORIGO_CAPTURE {{"type":"frame","index":{},"width":{},"height":{},"format":"RGBA8_UNORM","offsetBytes":0,"rowPitchBytes":{},"graphicsTimelineValue":{},"bytes":"{}"}})",
                       i, frame.kWidth, frame.kHeight, frame.kWidth * sizeof(frame.pixels.front()),
                       frame.graphicsTimelineValue, bytes)
                << std::endl;
        }
        return 0;
    }
}
