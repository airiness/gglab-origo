#include "Archive.h"

#include <algorithm>
#include <limits>
#include <numbers>

namespace origo::capture::detail
{
    namespace
    {
        constexpr char kSchema[] = "origo.viewer.detailed/1";
        // The fixed courtyard has nine instances and 25 material map entries.
        constexpr std::uint32_t kInstances = 9;
        constexpr std::uint32_t kMaps = 25;

        std::uint64_t Number(const Json& value)
        {
            Check(value.is_number_unsigned(), "Invalid unsigned Detailed field");
            return value.get<std::uint64_t>();
        }

        std::uint32_t Word(const Json& value)
        {
            const auto number = Number(value);
            Check(number <= std::numeric_limits<std::uint32_t>::max(),
                  "Detailed field exceeds uint32");
            return static_cast<std::uint32_t>(number);
        }

        void Vector(const Json& value, size_t size, bool position = false)
        {
            Check(value.is_array() && value.size() == size, "Invalid Detailed vector length");
            for (const auto& component : value)
            {
                if (position && component.is_object())
                {
                    constexpr auto kExponent = 0x7f800000u;
                    Check(component.size() == 1 &&
                              (Word(component.at("fp32Bits")) & kExponent) == kExponent,
                          "Invalid non-finite coordinate");
                }
                else
                {
                    Check(component.is_number(), "Invalid Detailed vector component");
                }
            }
        }

        void CheckReceipt(const Json& receipt, const Json& work)
        {
            Check(receipt.at("geometryWorkStatus") == "Submitted" &&
                      receipt.at("inspection") == "Detailed" && receipt.at("queue") == "graphics" &&
                      work.at("event") == "geometry-work" && receipt.at("frustumCulling") == true,
                  "Expected a submitted Detailed observation");
            for (const auto key : {"scene", "revision", "sequence", "point", "colorRevision",
                                   "outputSubmissionPoint"})
            {
                Check(Number(receipt.at(key)) && Number(receipt.at(key)) == Number(work.at(key)),
                      "Mismatched Detailed submission or output");
            }
            Check(Number(work.at("outputSubmissionPoint")) > Number(work.at("point")),
                  "Output does not follow the scene");
            for (const auto key : {"queue", "inspection", "frustumCulling", "worldToView", "extent",
                                   "verticalFovRadians", "nearPlaneMeters", "clearColor",
                                   "directionalLight", "light"})
            {
                Check(work.at(key).dump() == receipt.at(key).dump(),
                      "Mismatched Detailed view or request");
            }
            Vector(work.at("worldToView"), 16);
            Vector(work.at("worldToClip"), 16);
            Vector(work.at("clearColor"), 4);
            Vector(work.at("light").at("towardLight"), 3);
            const auto& extent = work.at("extent");
            const auto fov = work.at("verticalFovRadians").get<float>();
            Check(work.at("directionalLight") == true && extent.is_array() && extent.size() == 2 &&
                      Word(extent.at(0)) == 960 && Word(extent.at(1)) == 720 &&
                      work.at("verticalFovRadians").is_number() && fov > 0 &&
                      fov < std::numbers::pi_v<float> && work.at("nearPlaneMeters").is_number() &&
                      work.at("nearPlaneMeters").get<float>() > 0 &&
                      work.at("light").at("ambient").is_number() &&
                      work.at("light").at("intensity").is_number(),
                  "Invalid courtyard view");
            const auto& requested = receipt.at("requestedCapacity");
            const auto capacity = Word(work.at("capacity"));
            Check(Word(work.at("materialMapCapacity")) == kMaps && capacity <= kMaps &&
                      capacity == (requested.is_null() ? kMaps : Word(requested)),
                  "Mismatched Detailed capacity");
        }

        void CheckLayout(const Json& data, std::uint32_t capacity)
        {
            const auto tested = Word(data.at("testedInstances"));
            const auto passed = Word(data.at("passedInstances"));
            const auto requested = Word(data.at("requestedCount"));
            const auto effective = std::min(capacity, requested);
            Check(tested <= kInstances && Word(data.at("invalidInputs")) <= kInstances - tested &&
                      passed <= tested && Word(data.at("numericFallbacks")) <= passed &&
                      requested <= kMaps && passed <= requested && (passed || !requested) &&
                      Word(data.at("effectiveCount")) == effective &&
                      Word(data.at("droppedCount")) == requested - effective &&
                      Word(data.at("overflow")) == (requested > capacity ? 1u : 0u) &&
                      Word(data.at("invalidWorkItems")) <= effective,
                  "Invalid Detailed count structure");

            for (const auto key : {"fixed", "list", "checks"})
            {
                const auto& items = data.at(key);
                const bool checks = std::string_view(key) == "checks";
                const auto size = std::string_view(key) == "fixed" ? kMaps : capacity;
                Check(items.is_array() && items.size() == size, "Incomplete Detailed arrays");
                for (const auto& item : items)
                {
                    for (const auto name : {"instanceSlot", "instanceGeneration", "sectionIndex",
                                            "geometryGeneration"})
                    {
                        Word(item.at(name));
                    }
                    if (checks)
                    {
                        for (const auto name :
                             {"mapSlot", "geometrySlot", "materialSlot", "materialGeneration",
                              "firstTriangle", "triangleCount", "index0", "index1", "index2",
                              "status"})
                        {
                            Word(item.at(name));
                        }
                        Vector(item.at("localPosition"), 4, true);
                        Vector(item.at("worldPosition"), 4, true);
                    }
                }
            }
        }
    }

    std::vector<Artifact> LoadDetailed(const std::filesystem::path& source)
    {
        Check(source.extension() == ".json" && source.stem().extension() != ".partial",
              "Expected a published .json Detailed delivery");
        std::vector<Artifact> files;
        files.push_back(
            {"work", "detailed.json", kSchema, ReadFileBytes(source, FileRole::Metadata)});
        return files;
    }

    Json DescribeDetailed(Package& package)
    {
        const auto& bytes = package.artifacts.at(0).bytes;
        const auto document = Parse(bytes);
        const auto& device = document.at("device");
        const auto& backend = device.at("backend");
        const auto& shot = document.at("shot");
        Check(document.at("schema") == kSchema && device.at("event") == "device" &&
                  ((backend == "vulkan" && device.at("binding") == "VulkanMutableV1") ||
                   (backend == "d3d12" && device.at("binding") == "D3d12DirectV1")) &&
                  !device.at("adapter").at("name").get_ref<const std::string&>().empty() &&
                  (shot == "overview" || shot == "reverse" || shot == "reverse-edited"),
              "Invalid Viewer Detailed source");
        const auto& work = document.at("work");
        CheckReceipt(document.at("receipt"), work);
        const auto rejected = work.contains("error");
        Check(work.contains("evidence") == rejected && work.contains("failure") == rejected,
              "Invalid Detailed failure evidence");
        if (rejected)
        {
            const auto& failure = work.at("failure");
            // Only post-decode content failures can accompany a complete array payload.
            const auto& resource = failure.at("resource");
            const auto& field = failure.at("field").get_ref<const std::string&>();
            const bool indexed = failure.contains("itemIndex");
            Check(!work.at("error").get_ref<const std::string&>().empty() &&
                      ((indexed && resource == "checks" &&
                        (field == "status" || field == "unknownStatus" ||
                         field == "unwrittenTail" || field == "instanceSlot" ||
                         field == "instanceGeneration" || field == "geometryGeneration" ||
                         field == "sectionIndex" || field == "padding0" || field == "padding1" ||
                         field == "materialGeneration" || field == "geometrySlot" ||
                         field == "materialSlot" || field == "mapSlot")) ||
                       (indexed && resource == "list" && field == "unwrittenTail") ||
                       (!indexed && resource == "diagnostics" && field == "invalidWorkItems") ||
                       (!indexed && resource == "counts" && field == "invalidInputs")),
                  "Failure is not eligible for Detailed evidence");
            Number(failure.at("actual"));
            Number(failure.at("expected"));
            if (failure.contains("itemIndex"))
            {
                Check(Word(failure.at("itemIndex")) < Word(work.at("capacity")),
                      "Invalid failure item index");
            }
            for (const auto key :
                 {"fixed", "list", "checks", "observedSequence", "testedInstances",
                  "passedInstances", "requestedCount", "invalidInputs", "effectiveCount",
                  "droppedCount", "overflow", "numericFallbacks", "invalidWorkItems"})
            {
                Check(!work.contains(key), "Mixed successful and rejected Detailed results");
            }
        }
        const auto& data = rejected ? work.at("evidence") : work;
        const auto sequence = Number(work.at("sequence"));
        Check(Number(data.at("observedSequence")) == sequence, "Detailed sequence mismatch");
        const auto capacity = Word(work.at("capacity"));
        CheckLayout(data, capacity);
        const DetailedWork info{shot.get<std::string>(),
                                Number(work.at("scene")),
                                Number(work.at("revision")),
                                sequence,
                                Number(work.at("point")),
                                Number(work.at("outputSubmissionPoint")),
                                kMaps,
                                capacity,
                                Word(data.at("requestedCount")),
                                Word(data.at("effectiveCount")),
                                Word(data.at("droppedCount"))};
        package.run = {"import", Sha256(bytes)};
        package.cutoff = {"scene-sequence", sequence};
        package.evidence.push_back(
            {"detailed",
             "geometry.detailed/1",
             "work",
             {Execution::Complete, Acquisition::Available, Coverage::Complete,
              rejected ? Verification::ContentError : Verification::Unverified},
             info});
        const auto& item = package.evidence.back();
        Json entry{{"id", item.id},
                   {"target", item.target},
                   {"artifact", item.artifact},
                   {"shot", shot},
                   {"backend", backend},
                   {"scene", std::to_string(info.scene)},
                   {"revision", std::to_string(info.revision)},
                   {"sequence", std::to_string(sequence)},
                   {"queue", "graphics"},
                   {"point", std::to_string(info.point)},
                   {"outputSubmissionPoint", std::to_string(info.outputPoint)},
                   {"colorRevision", std::to_string(Number(work.at("colorRevision")))},
                   {"materialMapCapacity", kMaps},
                   {"capacity", capacity},
                   {"requestedCount", info.requestedCount},
                   {"effectiveCount", info.effectiveCount},
                   {"droppedCount", info.droppedCount},
                   {"producerRejected", rejected}};
        return {{"cutoffDomain", package.cutoff.domain}, {"evidence", Json::array({entry})}};
    }
}
