#include "DetailedExport.h"

#include "ViewerDiagnostics.h"

#include <origo/core/Require.h>

#include <bit>
#include <cmath>
#include <fstream>

namespace origo::viewer
{
    using Json = nlohmann::json;

    DetailedExport::DetailedExport(const std::filesystem::path& directory) : m_Directory(directory)
    {
        core::Require(std::filesystem::create_directory(directory),
                      "Detailed export requires a new directory");
    }

    void DetailedExport::Keep(const render::ScenePublishReceipt& receipt,
                              const render::SceneViewDesc& view,
                              const render::GeometryWorkRequest& request, const WorkOutput& output,
                              Json work)
    {
        core::Require(output.point && m_Count < m_Deliveries.size(),
                      "Unexpected offscreen Detailed delivery");
        m_Deliveries[m_Count++].emplace(receipt.sceneId, receipt.revision, receipt.sequence,
                                        receipt.point.GetValue(), output.colorRevision,
                                        output.point->GetValue(), view, request, std::move(work));
    }

    void DetailedExport::Write(const Json& device, CourtyardShot shot) const
    {
        for (size_t i = 0; i < m_Count; ++i)
        {
            const auto& entry = *m_Deliveries[i];
            auto receipt = DescribeView(entry.view);
            receipt.update(
                {{"scene", entry.scene},
                 {"revision", entry.revision},
                 {"sequence", entry.sequence},
                 {"queue", "graphics"},
                 {"point", entry.point},
                 {"colorRevision", entry.colorRevision},
                 {"outputSubmissionPoint", entry.outputPoint},
                 {"geometryWorkStatus", "Submitted"},
                 {"inspection", InspectionName(entry.request.inspection)},
                 {"frustumCulling", entry.request.frustumCulling},
                 {"requestedCapacity",
                  entry.request.capacity ? Json(*entry.request.capacity) : Json(nullptr)}});
            Json document{{"schema", "origo.viewer.detailed/1"},
                          {"device", device},
                          {"shot", GetShotName(shot)},
                          {"receipt", std::move(receipt)},
                          {"work", entry.work}};
            // JSON would silently convert non-finite consumer coordinates to null.
            auto& work = document.at("work");
            auto& data = work.contains("evidence") ? work.at("evidence") : work;
            for (auto& check : data.at("checks"))
            {
                for (const auto field : {"localPosition", "worldPosition"})
                {
                    for (auto& component : check.at(field))
                    {
                        const float value = component.get<float>();
                        if (!std::isfinite(value))
                        {
                            component = {{"fp32Bits", std::bit_cast<uint32_t>(value)}};
                        }
                    }
                }
            }
            const auto file = m_Directory / (std::to_string(entry.sequence) + ".json");
            auto temporary = file;
            temporary += ".partial";
            std::ofstream stream;
            stream.exceptions(std::ios::badbit | std::ios::failbit);
            core::Require(!std::filesystem::exists(file) && !std::filesystem::exists(temporary),
                          "Detailed delivery already exists");
            stream.open(temporary, std::ios::binary);
            stream << document.dump() << '\n';
            stream.close();
            std::filesystem::rename(temporary, file);
        }
    }
}
