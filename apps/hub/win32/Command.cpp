#include "../Launch.h"

namespace origo::hub
{
    namespace
    {
        std::string Quote(const std::string& text)
        {
            std::string result = "'";
            for (const char ch : text)
            {
                result += ch;
                if (ch == '\'')
                {
                    result += ch;
                }
            }
            return result + "'";
        }
    }

    const char* Command::ExecutableName(Choice choice)
    {
        return IsConsole(choice)  ? "origo-hub.exe"
               : IsViewer(choice) ? "origo-viewer.exe"
                                  : "origo-sandbox.exe";
    }

    std::string Command::CopyText(const std::filesystem::path& directory) const
    {
        const auto path = (directory / arguments.front()).generic_u8string();
        std::string result = "& " + Quote(std::string(path.begin(), path.end()));
        for (size_t i = 1; i < arguments.size(); ++i)
        {
            result += " " + Quote(arguments[i]);
        }
        return result;
    }
}
