#pragma once

#include <iostream>
#include <nlohmann/json.hpp>

namespace origo::sandbox
{
    inline void Emit(const nlohmann::json& event)
    {
        std::cout << "ORIGO_SANDBOX " << event.dump() << std::endl;
    }
}
