#pragma once

#include <nlohmann/json.hpp>
#include <memory>
#include <string>

namespace origo::foundry
{
    // Local read-only transport for one explicit grant. Regrant creates a new endpoint.
    class StudyPipe
    {
    public:
        StudyPipe(std::string backend, uint64_t run, const nlohmann::json& grant, bool restricted);
        ~StudyPipe();
        std::string Endpoint() const;
        void Revoke();

    private:
        struct Service;
        std::unique_ptr<Service> m_Service;
    };
}
