#pragma once

#include <iostream>

#include <nlohmann/json.hpp>

namespace origo::viewer
{
    inline void Emit(const nlohmann::json& record)
    {
        std::cout << "ORIGO_VIEWER " << record.dump() << std::endl;
    }

    template <typename Id> nlohmann::json ObjectId(Id id)
    {
        return {
            {"scene", id.GetSceneId()}, {"slot", id.GetSlot()}, {"generation", id.GetGeneration()}};
    }
}
