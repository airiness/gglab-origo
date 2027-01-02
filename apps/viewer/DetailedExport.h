#pragma once

#include <origo/viewer/CourtyardShot.h>
#include "ViewerWork.h"

#include <filesystem>
#include <nlohmann/json.hpp>

namespace origo::viewer
{
    // One fixed shot and its unchanged repeat. Never retain a queue or a readback mapping.
    class DetailedExport
    {
    public:
        explicit DetailedExport(const std::filesystem::path& directory);

        void Keep(const render::ScenePublishReceipt& receipt, const render::SceneViewDesc& view,
                  const render::GeometryWorkRequest& request, const WorkOutput& output,
                  nlohmann::json work);
        void Write(const nlohmann::json& device, CourtyardShot shot) const;

    private:
        struct Delivery
        {
            uint64_t scene;
            uint64_t revision;
            uint64_t sequence;
            uint64_t point;
            uint64_t colorRevision;
            uint64_t outputPoint;
            render::SceneViewDesc view;
            render::GeometryWorkRequest request;
            nlohmann::json work;
        };

        std::filesystem::path m_Directory;
        std::array<std::optional<Delivery>, 2> m_Deliveries;
        size_t m_Count = 0;
    };
}
