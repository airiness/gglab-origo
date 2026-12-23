#include "Archive.h"

#include <bit>
#include <limits>
#include <sstream>

namespace origo::capture::detail
{
    namespace
    {
        constexpr std::array kSteps = {"red", "cyan"};
        constexpr std::size_t kWidth = 7;
        constexpr std::size_t kHeight = 5;
        constexpr std::size_t kRowBytes = kWidth * 4;
        constexpr std::size_t kPixels = kWidth * kHeight;
        constexpr std::size_t kFirstImage = 3; // Receipt, recipe and native log precede the images.
        constexpr std::size_t kPlacedOffsetAlignment = 512;
        constexpr std::size_t kPlacedPitchAlignment = 256;
        constexpr char kRecipeDigest[] =
            "7fcac506865a7daa64e445ae8dcd7c2ae48b7c75b971dcb2ed6997de0ad9fb2e";

        std::uint64_t Unsigned(const Json& number)
        {
            Check(number.is_number_unsigned(), "Expected unsigned integer");
            return number.get<std::uint64_t>();
        }

        std::string LogName(const Json& report)
        {
            const auto& backend = report.at("device").at("backendKind");
            Check(backend == "vulkan" || backend == "d3d12", "Unknown backend");
            return backend == "vulkan" ? "loader.log" : "d3d12.log";
        }

        // This profile accepts the exact NPY 1.0 layout emitted by the RHI recipe runner.
        std::string_view Pixels(std::string_view bytes)
        {
            using namespace std::string_view_literals;
            constexpr std::string_view prefix =
                "\x93NUMPY\x01\x00\x76\x00{'descr': '|u1', 'fortran_order': False, 'shape': (5, 7, 4)}"sv;
            constexpr std::size_t headerBytes = 128;
            Check(bytes.size() == headerBytes + kHeight * kRowBytes && bytes.starts_with(prefix) &&
                      bytes.find_first_not_of(' ', prefix.size()) == headerBytes - 1 &&
                      bytes[headerBytes - 1] == '\n',
                  "Invalid RGBA8 NPY layout");
            return bytes.substr(headerBytes);
        }

        std::vector<std::string> NativeFrames(const std::string& log, const Json& report)
        {
            std::istringstream stream(log);
            std::vector<std::string> frames;
            std::string line;
            const auto& device = report.at("device");
            const auto id = [&](const char* field) -> std::string
            { return device.at(field).is_null() ? "-" : device.at(field).get<std::string>(); };
            const auto backend = device.at("backendKind").get<std::string>();
            const auto adapter = report.at("requestedAdapter").get<std::string>();
            const auto& build = report.at("build");
            const auto digest = build.at("sha256").get<std::string>();
            Check(!build.at("executable").get<std::string>().empty() && digest.size() == 64 &&
                      digest.find_first_not_of("0123456789abcdef") == std::string::npos,
                  "Invalid build identity");
            const auto luid = id("luid");
            const auto uuid = id("uuid");
            Check(
                (luid == "-" || (luid.size() == 16 && luid.find_first_not_of("0123456789abcdef") ==
                                                          std::string::npos)) &&
                    (backend == "vulkan" ? uuid.size() == 36 : luid != "-") &&
                    (adapter == "auto" || (luid != "-" && adapter == "luid:" + luid) ||
                     (uuid != "-" && adapter == uuid)),
                "Adapter mismatch");
            const auto expected = "ORIGO_READBACK device " + backend + " " +
                                  report.at("build").at("configuration").get<std::string>() + " " +
                                  id("uuid") + " " + id("luid") + " " +
                                  device.at("name").get<std::string>();
            bool seen = false;
            Json details = {{"runtime", Json::object()},
                            {"detail", Json::object()},
                            {"driver", Json::object()}};
            while (std::getline(stream, line))
            {
                if (line.ends_with('\r'))
                {
                    line.pop_back();
                }
                if (line.starts_with("ORIGO_READBACK device "))
                {
                    Check(!seen && line == expected, "Native device mismatch");
                    seen = true;
                }
                else if (line.starts_with("ORIGO_READBACK frame "))
                {
                    Check(seen && frames.size() < kSteps.size(), "Unexpected native frame");
                    frames.push_back(line);
                }
                else if (line.starts_with("ORIGO_READBACK "))
                {
                    std::istringstream fields(line);
                    std::string prefix, group, key, value;
                    fields >> prefix >> group >> key;
                    std::getline(fields, value);
                    Check(seen && frames.empty() && details.contains(group) &&
                              !details.at(group).contains(key) && value.starts_with(' '),
                          "Unexpected device metadata");
                    details.at(group)[key] = value.substr(1);
                }
            }
            Check(details.at("runtime") == device.at("instanceBackend") &&
                      details.at("detail") == device.at("backend") &&
                      details.at("driver") == device.value("driver", Json::object()),
                  "Native device metadata mismatch");
            Check(frames.size() == kSteps.size(), "Missing native frame");
            return frames;
        }

        Json DescribeFrame(Package& package, const Json& report, const Json& step,
                           std::size_t index, const std::string& native)
        {
            const auto& frame = report.at("frames").at(index);
            const auto& completion = frame.at("completion");
            const auto& file = package.artifacts.at(index + kFirstImage);
            const auto point = Unsigned(completion.at("value"));
            Check(frame.at("id") == file.id && frame.at("artifact") == file.path &&
                      frame.at("clear").dump() == step.at("clear").dump() &&
                      completion.at("queue") == "graphics" && point > package.cutoff.value,
                  "Invalid clear step or completion");
            package.cutoff.value = point;
            const auto offset = Unsigned(frame.at("offsetBytes"));
            const auto pitch = Unsigned(frame.at("rowPitchBytes"));
            const auto alignment = Unsigned(report.at("rowAlignment"));
            const auto maxPitch = std::numeric_limits<std::uint32_t>::max();
            const bool vulkan = report.at("device").at("backendKind") == "vulkan";
            Check(std::has_single_bit(alignment) && alignment <= maxPitch && pitch >= kRowBytes &&
                      pitch <= maxPitch && pitch % alignment == 0 &&
                      (vulkan ? offset % 4 == 0 && pitch % 4 == 0
                              : offset != 0 && offset % kPlacedOffsetAlignment == 0 &&
                                    pitch % kPlacedPitchAlignment == 0),
                  "Invalid native footprint");
            const auto marker = "ORIGO_READBACK frame " + std::to_string(index) + " " +
                                std::to_string(point) + " 7 5 RGBA8_UNORM " +
                                std::to_string(offset) + " " + std::to_string(pitch) + " ";
            Check(native.starts_with(marker), "Native submission or layout mismatch");
            const auto hex = std::string_view(native).substr(marker.size());
            Check(hex.size() % 2 == 0 && offset <= hex.size() / 2 &&
                      (kHeight - 1) * pitch + kRowBytes <= hex.size() / 2 - offset,
                  "Native range overflow");
            const auto pixels = Pixels(file.bytes);
            constexpr std::string_view digits = "0123456789abcdef";
            std::size_t matched = 0;
            const auto& expected = step.at("expectRGBA8");
            Json comparison = {{"expectedRGBA8", expected}, {"total", kPixels}};
            for (std::size_t i = 0; i < kPixels; ++i)
            {
                const auto start = offset + (i / kWidth) * pitch + (i % kWidth) * 4;
                std::array<unsigned char, 4> rgba{};
                for (std::size_t c = 0; c < rgba.size(); ++c)
                {
                    const auto byte = static_cast<unsigned char>(pixels[i * 4 + c]);
                    Check(hex[2 * (start + c)] == digits[byte >> 4] &&
                              hex[2 * (start + c) + 1] == digits[byte & 15],
                          "NPY differs from native readback");
                    rgba[c] = byte;
                }
                if (expected == rgba)
                {
                    ++matched;
                }
                else if (!comparison.contains("firstMismatch"))
                {
                    comparison["firstMismatch"] = {
                        {"x", i % kWidth}, {"y", i / kWidth}, {"actualRGBA8", rgba}};
                }
            }
            comparison["matched"] = matched;
            Check(frame.at("comparison").dump() == comparison.dump(),
                  "Incorrect source comparison");
            const bool passed = matched == kPixels;
            const auto& item = package.evidence.emplace_back(
                Evidence{"readback-" + file.id,
                         "offscreen.color/1",
                         file.id,
                         {Execution::Complete, Acquisition::Available, Coverage::Complete,
                          passed ? Verification::Passed : Verification::ContentError},
                         ClearReadback{"graphics", point, offset, pitch}});
            return {{"id", item.id},
                    {"target", item.target},
                    {"step", file.id},
                    {"source", "gpu-readback"},
                    {"queue", completion.at("queue")},
                    {"point", std::to_string(point)},
                    {"artifact", item.artifact},
                    {"offsetBytes", std::to_string(offset)},
                    {"rowPitchBytes", std::to_string(pitch)},
                    {"execution", "complete"},
                    {"acquisition", "available"},
                    {"coverage", "complete"},
                    {"verification", passed ? "passed" : "content-error"}};
        }
    }

    std::vector<Artifact> LoadClear(const std::filesystem::path& source,
                                    const std::filesystem::path& recipe)
    {
        const bool imported = !recipe.empty();
        auto receipt = ReadFileBytes(source / (imported ? "manifest.json" : "receipt.json"),
                                     FileRole::Metadata);
        const auto log = imported ? LogName(Parse(receipt)) : "native.log";
        std::vector<Artifact> files;
        files.push_back({"receipt", "receipt.json", "rhi-readback/3", std::move(receipt)});
        files.push_back(
            {"recipe", "recipe.json", "clear-recipe/1",
             ReadFileBytes(imported ? recipe : source / "recipe.json", FileRole::Metadata)});
        files.push_back({"native", "native.log", "readback-log/1",
                         ReadFileBytes(source / log, FileRole::ClearData)});
        for (const auto* id : kSteps)
        {
            const auto name = std::string(id) + ".npy";
            files.push_back(
                {id, name, "npy/1.0", ReadFileBytes(source / name, FileRole::ClearData)});
        }
        return files;
    }

    Json DescribeClear(Package& package)
    {
        const auto& files = package.artifacts;
        const auto report = Parse(files[0].bytes);
        const auto recipe = Parse(files[1].bytes);
        const auto& device = report.at("device");
        Check(Sha256(files[1].bytes) == kRecipeDigest &&
                  report.at("recipe").at("sha256") == kRecipeDigest &&
                  report.at("recipe").at("fixture") == recipe.at("fixture") &&
                  Unsigned(report.at("recipe").at("version")) == 1 &&
                  report.at("setup").dump() == recipe.at("setup").dump(),
              "Unknown recipe");
        Check(Unsigned(report.at("schemaVersion")) == 3 &&
                  Unsigned(report.at("readbackExitCode")) == 0 &&
                  report.at("executionPath") == "manual" &&
                  device.at("executionPath") == "manual" &&
                  Unsigned(device.at("queueIndex")) == 0 &&
                  report.at("loader").at("log") == LogName(report) &&
                  report.at("frames").is_array() && report.at("frames").size() == kSteps.size(),
              "Expected two completed manual readbacks");
        const auto& validation = report.at("validation");
        const auto mode = device.at("backendKind") == "vulkan" ? "sync" : "debug-layer";
        Check((validation.at("mode") == mode && validation.at("status") == "passed") ||
                  (validation.at("mode") == "not-required" &&
                   validation.at("status") == "not-checked"),
              "Unsuccessful source validation");
        const auto frames = NativeFrames(files[2].bytes, report);
        package.run = {"import", Sha256(files[0].bytes)};
        package.cutoff = {"graphics-point", 0};
        Json records = Json::array();
        bool passed = true;
        for (std::size_t i = 0; i < frames.size(); ++i)
        {
            records.push_back(
                DescribeFrame(package, report, recipe.at("steps").at(i), i, frames[i]));
            passed &= package.evidence.back().state.verification == Verification::Passed;
        }
        Check(passed ? report.at("status") == "passed"
                     : report.at("status") == "failed" && report.at("stage") == "cyan: compare" &&
                           package.evidence.front().state.verification == Verification::Passed,
              "Source status does not match readbacks");
        return {{"receipt", "receipt"},
                {"recipe", "recipe"},
                {"native", "native"},
                {"device", device},
                {"build", report.at("build")},
                {"requestedAdapter", report.at("requestedAdapter")},
                {"validation", report.at("validation")},
                {"layout",
                 {{"format", "RGBA8_UNORM"},
                  {"type", "|u1"},
                  {"shape", {kHeight, kWidth, 4}},
                  {"order", "C"},
                  {"rowBytes", kRowBytes},
                  {"origin", "top-left"},
                  {"range", "full"},
                  {"colorSpace", "linear"}}},
                {"evidence", records}};
    }
}
